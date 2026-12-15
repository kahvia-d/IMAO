#include "Feature/Match/StreamingSurf.h"
#include "Feature/Match/ExactDescriptorMatcher.h"
#include "Feature/Match/ViewportQueryImage.h"
#include <future>
#include <opencv2/opencv.hpp>
#include <opencv2/xfeatures2d.hpp>
#include <iostream>
#include <mutex>
#include <unordered_map>
#include <cstring>
#include <condition_variable>
#include <thread>
#include <set>
struct ImageFeatureData { std::vector<cv::KeyPoint> imgKeypoints; cv::Mat imgDescriptors; };
class Allocator final:public cv::MatAllocator {
 cv::MatAllocator* base_=cv::Mat::getDefaultAllocator();
 mutable std::mutex mutex_;mutable std::unordered_map<cv::UMatData*,size_t> sizes_;
 mutable size_t live_=0,peak_=0,integrals_=0;
public:
 cv::MatAllocator* Base()const{return base_;}
 void Reset(){std::scoped_lock lock(mutex_);peak_=live_;integrals_=0;}
 size_t Integrals()const{std::scoped_lock lock(mutex_);return integrals_;}
 size_t Live()const{std::scoped_lock lock(mutex_);return live_;}
 size_t Peak()const{std::scoped_lock lock(mutex_);return peak_;}
 cv::UMatData* allocate(int dims,const int* sizes,int type,void* data,size_t* step,cv::AccessFlag flags,cv::UMatUsageFlags usage)const override {
  auto*u=base_->allocate(dims,sizes,type,data,step,flags,usage);
  if(!data){std::scoped_lock lock(mutex_);if(type==CV_32SC1 && dims==2 && sizes[0]>256 && sizes[1]>256)++integrals_;sizes_[u]=u->size;live_+=u->size;peak_=std::max(peak_,live_);u->currAllocator=this;}
  return u;
 }
 bool allocate(cv::UMatData*u,cv::AccessFlag f,cv::UMatUsageFlags v)const override{return base_->allocate(u,f,v);}
 void deallocate(cv::UMatData*u)const override{
  {std::scoped_lock lock(mutex_);auto i=sizes_.find(u);if(i!=sizes_.end()){live_-=i->second;sizes_.erase(i);}}
  base_->deallocate(u);
 }
};
static bool Equal(const ImageFeatureData&a,const ImageFeatureData&b){
 if(a.imgKeypoints.size()!=b.imgKeypoints.size()||a.imgDescriptors.size()!=b.imgDescriptors.size())return false;
 for(size_t i=0;i<a.imgKeypoints.size();++i){const auto&x=a.imgKeypoints[i];const auto&y=b.imgKeypoints[i];if(x.pt!=y.pt||x.size!=y.size||x.angle!=y.angle||x.response!=y.response||x.octave!=y.octave||x.class_id!=y.class_id)return false;}
 return a.imgDescriptors.empty()||std::memcmp(a.imgDescriptors.data,b.imgDescriptors.data,a.imgDescriptors.total()*a.imgDescriptors.elemSize())==0;
}
// A fresh pool may legally let the caller drain every chunk. For the two
// tests that require a descriptor helper, make the first claimant wait for a
// second claim. The other extractions keep their ordinary scheduling.
struct DescriptorParticipants {
    std::promise<void> secondClaim;
    ViewportWorkerPool pool;

    explicit DescriptorParticipants(const ViewportSurfStatistics& phase) {
        pool.onChunkClaim = [this, &phase](int chunk) {
            if (!phase.descriptorWorkers) return;
            if (chunk == 1) secondClaim.set_value();
            if (chunk == 0 && secondClaim.get_future().wait_for(std::chrono::seconds(10)) != std::future_status::ready)
                throw std::logic_error("second descriptor participant did not claim work");
        };
    }
};

int main(int argc,char**) {
    Allocator allocator; cv::Mat::setDefaultAllocator(&allocator);
    int failures=0;
    const auto check=[&](bool passed,const char* message) {if(!passed){std::cerr<<"FAIL "<<message<<'\n';++failures;}};
    try {
        {
            ViewportWorkerPool workers;
            check(!workers.HasHelpers(), "unused viewport has no helper threads");
            std::promise<void> entered;
            auto signal = entered.get_future();
            bool thrown = false;
            try {
                workers.Run(2, [&](unsigned worker) {
                    if (worker) {
                        entered.set_value();
                        throw std::runtime_error("worker test");
                    }
                    check(signal.wait_for(std::chrono::seconds(10)) == std::future_status::ready,
                        "helper participates in submitted batch");
                });
            } catch (const std::runtime_error& e) { thrown = std::string(e.what()) == "worker test"; }
            check(thrown && workers.HasHelpers(), "worker exception returned after all participants leave");
            for (unsigned pass = 0; pass < 128; ++pass) {
                std::atomic<int> next{0}, count{0};
                workers.Run(1 + pass % 4, [&](unsigned) {
                    while (next.fetch_add(1) < 37) ++count;
                });
                check(count == 37, "pool drains all work when changing participant count");
            }
            workers.Trim();
            check(!workers.HasHelpers(), "idle trim joins viewport helpers");
#if defined(_M_X64) || defined(__SSE2__)
            cv::RNG pixels(727);
            for (int channels : {3, 4}) {
                for (auto size : {cv::Size(17,33), cv::Size(39,98), cv::Size(561,517),
                                  cv::Size(560,560), cv::Size(1021,779), cv::Size(2048,1008)}) {
                    cv::Mat owner(size.height+6, size.width+8, CV_MAKETYPE(CV_8U, channels));
                    pixels.fill(owner, cv::RNG::UNIFORM, 0, 256);
                    auto crop = owner(cv::Rect(3, 2, size.width, size.height));
                    for (double factor : {0.75, 1.0, 1.5, 2.0}) {
                        cv::Mat expected, actual, color = crop;
                        if (factor != 1) cv::resize(crop, color, {}, factor, factor,
                            factor > 1 ? cv::INTER_CUBIC : cv::INTER_AREA);
                        cv::cvtColor(color, expected, channels == 3 ? cv::COLOR_BGR2GRAY : cv::COLOR_BGRA2GRAY);
                        const auto live = allocator.Live();
                        allocator.Reset();
                        check(ViewportQueryImage::TryGray(crop, factor, workers, actual),
                            "native viewport scale uses tiled conversion");
                        check(actual.size() == expected.size() && actual.type() == expected.type() &&
                            actual.isContinuous() && !std::memcmp(actual.data, expected.data, expected.total()),
                            "tiled query pixels equal full color resize then grayscale");
                        if (size.width == 2048 && factor == 2) {
                            check(allocator.Peak() - live <= expected.total() + 2 * 1024 * 1024,
                                "2x transform holds grayscale plus at most 2 MiB of temporary matrices");
                        }
                    }
                    cv::Mat untouched;
                    check(!ViewportQueryImage::TryGray(crop, 1.25, workers, untouched) && untouched.empty(),
                        "non-native scales fall back without partial output");
                }
            }
            check(workers.HasHelpers() || std::thread::hardware_concurrency() <= 1,
                "tiled work restarts helpers after idle trim");
#endif
        }
        auto reference=cv::xfeatures2d::SURF::create(100,4,3,true,true);
        for(const auto size:{cv::Size(31,19),cv::Size(183,257),cv::Size(560,560),cv::Size(1024,768),cv::Size(4096,2016)}) {
            cv::Mat backing(size.height+4,size.width+16,CV_8UC1);
            cv::RNG(71).fill(backing,cv::RNG::UNIFORM,0,256);
            cv::Mat gray=backing(cv::Rect(3,2,size.width,size.height));
            for(int kind=0;kind<3;++kind) {
                if(kind==1)gray.setTo(0);
                if(kind==2) {
                    for(int y=0;y<gray.rows;y+=32)for(int x=0;x<gray.cols;x+=32)
                        cv::rectangle(gray,cv::Rect(x,y,std::min(16,gray.cols-x),std::min(16,gray.rows-y)),255,cv::FILLED);
                }
                ImageFeatureData before,after;
                reference->detectAndCompute(gray,cv::noArray(),before.imgKeypoints,before.imgDescriptors);
                const auto live=allocator.Live();allocator.Reset();
                ViewportSurfStatistics measured;
                if(argc>1)reference->detectAndCompute(gray,cv::noArray(),after.imgKeypoints,after.imgDescriptors);
                else ExtractViewportSurf(gray,after.imgKeypoints,after.imgDescriptors,{},&measured);
                check(Equal(before,after),"keypoint fields/order and descriptor bytes equal stock SURF");
                if (size == cv::Size(4096,2016)) {
                    // The 2x viewport used to keep a 31.5 MiB integral alive with
                    // the Hessian bands, then with the output descriptors.
                    const size_t limit = 22u * 1024 * 1024;
                    check(measured.detectorScratchBytes <= limit, "2x viewport detector fits in 22 MiB");
                    check(allocator.Peak()-live <= std::max(limit, after.imgDescriptors.total() *
                        after.imgDescriptors.elemSize() + 65536), "large integral and descriptors never overlap");
                }
                check(allocator.Peak()-live<=gray.total()*36+after.imgDescriptors.total()*after.imgDescriptors.elemSize(),
                    "detector scratch stays below full-pyramid allocation");
                const size_t compactScratch = gray.total()*15 + size_t(gray.rows+1)*(gray.cols+1)*sizeof(int);
                check(measured.detectorScratchBytes<=compactScratch,
                    "trace signs bound logical detector scratch without dropping scales");
                check(allocator.Peak()-live<=compactScratch+after.imgDescriptors.total()*after.imgDescriptors.elemSize(),
                    "trace signs reduce actual live matrix allocations, not just diagnostic totals");
                if (size.height >= 560) {
                    const size_t bandLimit = size_t(gray.rows+1)*(gray.cols+1)*sizeof(int) +
                        size_t(gray.cols)*160*15;
                    check(measured.detectorScratchBytes<=bandLimit,
                        "tall image detector uses bounded row bands");
                    check(allocator.Peak()-live<=bandLimit+after.imgDescriptors.total()*after.imgDescriptors.elemSize(),
                        "actual temporary matrices stay within the band budget");
                    check(measured.detectorWorkers >= 1 && measured.detectorWorkers <= 4,
                        "detector dispatch has a bounded worker count independent of OpenCV threads");
                    check(allocator.Integrals() == 1, "each query computes one integral image");
                }
                std::cout<<"size="<<gray.cols<<'x'<<gray.rows<<" kind="<<kind<<" points="<<after.imgKeypoints.size()
                    <<" peakAdditionalMatBytes="<<allocator.Peak()-live<<" detectMs="<<measured.detectMilliseconds<<" describeMs="<<measured.describeMilliseconds<<" detectorScratchBytes="<<measured.detectorScratchBytes<<'\n';
            }
        }
        // Non-contiguous odd widths, textured across the band boundaries.
        for (const cv::Size size : {cv::Size(567, 519), cv::Size(1043, 811)}) {
            cv::Mat owner(size.height + 6, size.width + 14, CV_8UC1);
            cv::RNG(159).fill(owner, cv::RNG::UNIFORM, 0, 256);
            const auto roi = owner(cv::Rect(5, 3, size.width, size.height));
            ImageFeatureData expected, actual;
            reference->detectAndCompute(roi, cv::noArray(), expected.imgKeypoints, expected.imgDescriptors);
            ExtractViewportSurf(roi, actual.imgKeypoints, actual.imgDescriptors);
            check(Equal(expected, actual), "odd strides, row seams and SIMD tail match stock SURF");
        }
        // A non-contiguous crop with both fine and coarse features. Include
        // windows clipped by each edge and windows with a fractional scale.
        {
            cv::Mat backing(801, 1049, CV_8UC1, cv::Scalar(231));
            auto image = backing(cv::Rect(7, 5, 1021, 779));
            cv::RNG rng(345);
            rng.fill(image, cv::RNG::UNIFORM, 35, 115);
            for (int y = 10; y < image.rows + 30; y += 109)
                for (int x = 8; x < image.cols + 30; x += 113)
                    cv::circle(image, {x, y}, rng.uniform(5, 54), cv::Scalar(245), cv::FILLED);
            cv::GaussianBlur(image, image, {7, 7}, 1.3);
            ImageFeatureData expected, actual;
            reference->detectAndCompute(image, cv::noArray(), expected.imgKeypoints, expected.imgDescriptors);
            ExtractViewportSurf(image, actual.imgKeypoints, actual.imgDescriptors);
            std::set<int> widths;
            int clipped = 0;
            for (const auto& p : expected.imgKeypoints) {
                const int width = int(21 * (p.size * 1.2f / 9.0f));
                const int x = cvRound(p.pt.x - (width - 1) * 0.5f);
                const int y = cvRound(p.pt.y + (width - 1) * 0.5f);
                if (x < 0 || x + width > image.cols || y < width - 1 || y >= image.rows) ++clipped;
                else if (width > 21 && width % 21) widths.insert(width);
            }
            check(clipped > 0 && widths.size() >= 10, "exercise clipped and varied interior windows");
            check(Equal(expected, actual), "upright area sampling and gradient bins match stock SURF");
        }
        cv::Mat input(560,560,CV_8UC1);cv::RNG(17).fill(input,cv::RNG::UNIFORM,0,256);
        for (const int height : {801, 1025, 1537, 2161}) {
            cv::Mat backing(height + 4, 639, CV_8U);
            cv::RNG(71 + height).fill(backing, cv::RNG::UNIFORM, 0, 256);
            const auto gray = backing(cv::Rect(3, 1, 631, height));
            ImageFeatureData expected, actual;
            reference->detectAndCompute(gray, cv::noArray(), expected.imgKeypoints, expected.imgDescriptors);
            ExtractViewportSurf(gray, actual.imgKeypoints, actual.imgDescriptors);
            check(Equal(expected,actual), "tall odd-stride images preserve features across integral boundaries");
        }
        for(int cancelAt:{1,4,13,28,35}) {
            const auto live=allocator.Live();
            std::vector<cv::KeyPoint> points;cv::Mat descriptors;int calls=0;bool cancelled=false;
            try {ExtractViewportSurf(input,points,descriptors,[&]{return ++calls==cancelAt;});}
            catch(const SearchInterrupted&){cancelled=true;}
            check(cancelled,"cancellation reaches requested detector/descriptor checkpoint");
            check(points.empty()&&descriptors.empty(),"cancelled extraction exposes no partial features");
            check(allocator.Live()==live,"cancellation releases actual allocated matrices");
        }
        // Probe an actual descriptor thread independently of the number of detector bands.
        if (std::thread::hardware_concurrency() > 1) {
            for (const bool fail : {false, true}) {
                const auto live = allocator.Live();
                const auto caller = std::this_thread::get_id();
                std::vector<cv::KeyPoint> points;
                cv::Mat descriptors;
                bool propagated = false;
                ViewportSurfStatistics measured;
                DescriptorParticipants participants(measured);
                try {
                    ExtractViewportSurf(input, points, descriptors, [&] {
                        if (!measured.descriptorWorkers || std::this_thread::get_id() == caller) return false;
                        if (fail) throw std::runtime_error("descriptor worker failed");
                        return true;
                    }, &measured, 0, &participants.pool);
                } catch (const SearchInterrupted&) {
                    propagated = !fail;
                } catch (const std::runtime_error& e) {
                    propagated = fail && std::string(e.what()) == "descriptor worker failed";
                }
                check(propagated && points.empty() && descriptors.empty(), "descriptor worker stops without partial output");
                check(allocator.Live() == live, "descriptor worker stop releases all matrices");
            }
        }
        // A different OpenCV caller holds the process-wide parallel guard.
        // This must not turn description into one indivisible serial call.
        {
            std::mutex mutex; std::condition_variable condition;
            bool entered=false, release=false;
            std::jthread competing([&] {
                cv::parallel_for_(cv::Range(0,2),[&](const cv::Range&) {
                    std::unique_lock lock(mutex); entered=true; condition.notify_all();
                    condition.wait(lock,[&]{return release;});
                });
            });
            {std::unique_lock lock(mutex); condition.wait(lock,[&]{return entered;});}
            const auto live=allocator.Live();
            std::vector<cv::KeyPoint> points; cv::Mat descriptors;
            int calls=0; bool cancelled=false;
            try {ExtractViewportSurf(input,points,descriptors,[&]{return ++calls==40;});}
            catch(const SearchInterrupted&) {cancelled=true;}
            catch(...) {
                {std::scoped_lock lock(mutex);release=true;}condition.notify_all();
                throw;
            }
            {std::scoped_lock lock(mutex);release=true;}condition.notify_all();competing.join();
            check(cancelled,"description remains cancellable inside competing OpenCV parallel region");
            check(points.empty()&&descriptors.empty(),"interrupted description exposes no partial features");
            // Clear successful old implementation output before checking owners.
            points.clear();descriptors.release();
            check(allocator.Live()==live,"interrupted description joins workers and releases all matrices");
        }
        {
            std::mutex mutex;std::condition_variable condition;
            bool entered=false,release=false;
            std::jthread competing([&] {
                cv::parallel_for_(cv::Range(0,2),[&](const cv::Range&) {
                    std::unique_lock lock(mutex);entered=true;condition.notify_all();
                    condition.wait(lock,[&]{return release;});
                });
            });
            {std::unique_lock lock(mutex);condition.wait(lock,[&]{return entered;});}
            ImageFeatureData actual,expected;ViewportSurfStatistics measured;
            int calls=0;std::set<std::thread::id> describingThreads;
            DescriptorParticipants participants(measured);
            try {
                ExtractViewportSurf(input,actual.imgKeypoints,actual.imgDescriptors,[&] {
                    if (++calls>34) describingThreads.insert(std::this_thread::get_id());
                    return false;
                },&measured,0,&participants.pool);
            } catch(...) {
                {std::scoped_lock lock(mutex);release=true;}condition.notify_all();throw;
            }
            {std::scoped_lock lock(mutex);release=true;}condition.notify_all();competing.join();
            reference->detectAndCompute(input,cv::noArray(),expected.imgKeypoints,expected.imgDescriptors);
            check(Equal(actual,expected),"competing region preserves every feature and descriptor byte");
            check(measured.descriptorWorkers>=1&&measured.descriptorWorkers<=4,"descriptor dispatch has a bounded worker count");
            if(std::thread::hardware_concurrency()>1)
                check(describingThreads.size()>1,"descriptor chunks use independent workers under OpenCV parallel contention");
            check(measured.descriptorMaxWindow>0&&measured.descriptorWindowPixels>0,"descriptor work geometry is observable");
        }
        {
            const auto live=allocator.Live();
            std::vector<cv::KeyPoint> points;cv::Mat descriptors;int calls=0;bool caught=false;
            try {ExtractViewportSurf(input,points,descriptors,[&]() -> bool {
                if(++calls==40)throw std::runtime_error("descriptor cancellation probe failure");
                return false;
            });} catch(const std::runtime_error&e){caught=std::string(e.what())=="descriptor cancellation probe failure";}
            check(caught,"worker callback exception propagates to caller");
            check(points.empty()&&descriptors.empty(),"callback exception exposes no partial output");
            check(allocator.Live()==live,"callback exception joins workers and releases matrices");
        }
    } catch(const std::exception&e){std::cerr<<e.what()<<'\n';++failures;}
    check(allocator.Live()==0,"all SURF test matrix owners are released");
    cv::Mat::setDefaultAllocator(allocator.Base());
    if(!failures)std::cout<<"All streaming SURF tests passed.\n";
    return failures?1:0;
}
