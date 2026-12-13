#pragma once
#include "ViewportFlann.h"
#include "PackedViewportIndex.h"
#include <opencv2/features2d.hpp>
#include <opencv2/flann.hpp>
#include <cmath>
#include <memory>
#include <atomic>
#include <functional>

// One immutable, continuous candidate matrix. The Mat reference owns its bytes
// until AFTER the index is destroyed. Candidate builders must never modify it.
// Same KD-tree/L2/checks parameters and DMatch conversion as OpenCV's matcher,
// without DescriptorCollection's merge copy or miniflann's features_clone.
class OwnedFlannMatcher {
public:
    static constexpr int TreeCount = 2;
    explicit OwnedFlannMatcher(const cv::Mat& descriptors, std::function<void()> checkpoint = {},
                               std::vector<ViewportFlann::PackedIndex::Encoding> encoding = {})
        : data_(descriptors), buildCheckpoint_(std::move(checkpoint)) {
        CV_Assert(!data_.empty() && data_.type()==(encoding.empty() ? CV_32FC1 : CV_8UC1) && data_.isContinuous());
        const auto rng = cv::theRNG().state;
        heldDescriptorBytes_=data_.total()*data_.elemSize();
        liveDescriptorBytes_.fetch_add(heldDescriptorBytes_,std::memory_order_relaxed);
        try {
            if (!encoding.empty()) {
                static_assert(TreeCount == ViewportFlann::PackedIndex::Trees);
                packed_ = std::make_unique<ViewportFlann::PackedIndex>(data_, std::move(encoding), buildCheckpoint_);
                heldIndexBytes_ = packed_->Bytes();
            } else {
                const cvflann::Matrix<float> view(data_.ptr<float>(),data_.rows,data_.cols);
                ViewportFlann::Distance distance;
#if defined(_M_X64) || defined(__SSE2__)
                if (buildCheckpoint_) distance.buildCheckpoint = &buildCheckpoint_;
#endif
                index_=std::make_unique<ViewportFlann::Index>(view,cvflann::KDTreeIndexParams(TreeCount),distance);
                index_->buildIndex();
                heldIndexBytes_=static_cast<size_t>(index_->usedMemory());
            }
            buildCheckpoint_ = {};
            liveIndexBytes_.fetch_add(heldIndexBytes_,std::memory_order_relaxed);
        } catch (...) {
            // An incomplete tree must not make the next request's random
            // splits depend on how far the cancelled worker happened to get.
            cv::theRNG().state = rng;
            index_.reset();
            liveDescriptorBytes_.fetch_sub(heldDescriptorBytes_,std::memory_order_relaxed);
            throw;
        }
    }
    ~OwnedFlannMatcher() {
        // Counters are decremented only after releasing the actual index and Mat.
        packed_.reset(); index_.reset(); data_.release();
        liveIndexBytes_.fetch_sub(heldIndexBytes_,std::memory_order_relaxed);
        liveDescriptorBytes_.fetch_sub(heldDescriptorBytes_,std::memory_order_relaxed);
    }
    static size_t LiveDescriptorBytes() { return liveDescriptorBytes_.load(std::memory_order_relaxed); }
    static size_t LiveIndexBytes() { return liveIndexBytes_.load(std::memory_order_relaxed); }
    void knnMatch(const cv::Mat& query, std::vector<std::vector<cv::DMatch>>& pairs, int k,
                  ViewportWorkerPool* workers = nullptr, const std::function<void()>& checkpoint = {}) {
        pairs.clear();
        if(query.empty()) return;
        CV_Assert(query.type()==CV_32FC1 && query.cols==data_.cols && k>0 && k<=data_.rows);
        cv::Mat continuous=query.isContinuous()?query:query.clone();
        cv::Mat indices(query.rows,k,CV_32S), distances(query.rows,k,CV_32F);
        constexpr int checks = 32;
        const cvflann::SearchParams params(checks);
        // Tree traversal is read-only. Each call owns its result set and
        // writes disjoint rows. Preserve FLANN's ordering of tied distances.
        const auto search = [&](int first, int count) {
            if (checkpoint) checkpoint();
            if (packed_) {
                packed_->Search(continuous,indices,distances,first,count,k,checks);
                return;
            }
            const cvflann::Matrix<float> queries(continuous.ptr<float>(first),count,query.cols);
            cvflann::Matrix<int> nearest(indices.ptr<int>(first),count,k);
            cvflann::Matrix<float> squared(distances.ptr<float>(first),count,k);
            index_->knnSearch(queries,nearest,squared,k,params);
        };
        // FLANN reserves one branch heap per thread, sized by training rows.
        // Keep very large indices on the caller to bound helper scratch space.
        static const unsigned cores = std::thread::hardware_concurrency();
        if (workers && cores >= 4 && query.rows >= 512 && data_.rows >= 512 &&
            data_.rows <= 65536 && cv::getNumThreads() >= 2) {
            const unsigned participants = cores >= 8 && query.rows >= 2048 && cv::getNumThreads() >= 3 ? 3 : 2;
            workers->RunBatches(participants, query.rows, 64, search);
        } else if (checkpoint) {
            for (int first = 0; first < query.rows; first += 128)
                search(first, (std::min)(query.rows - first, 128));
        } else {
            search(0, query.rows);
        }
        if (checkpoint) checkpoint();
        pairs.resize(query.rows);
        for(int row=0;row<query.rows;++row) {
            pairs[row].reserve(k);
            for(int neighbor=0;neighbor<k;++neighbor) {
                const int id=indices.at<int>(row,neighbor);
                if(id>=0) pairs[row].emplace_back(row,id,0,std::sqrt(distances.at<float>(row,neighbor)));
            }
        }
    }
    size_t DescriptorBytes() const { return heldDescriptorBytes_; }
    size_t IndexBytes() const { return heldIndexBytes_; }
private:
    inline static std::atomic_size_t liveDescriptorBytes_{0}, liveIndexBytes_{0};
    size_t heldDescriptorBytes_=0, heldIndexBytes_=0;
    cv::Mat data_;
    std::function<void()> buildCheckpoint_;
    std::unique_ptr<ViewportFlann::Index> index_;
    std::unique_ptr<ViewportFlann::PackedIndex> packed_;
};
