#include "Coordinate/HudLayout.h"
#include "Coordinate/IdentifyWorldCoordinates/IdentifyWorldCoordinates.h"
#include "Coordinate/IdentifyWorldCoordinates/CtcCoordinateRecognizer.h"
#include "Coordinate/IdentifyWorldCoordinates/CtcLineDecoder.h"
#include "Coordinate/IdentifyWorldCoordinates/CtcPrefixCheck.h"
#include "Runtime/CapturePixels.h"
#include "Runtime/RuntimeStatus.h"
#ifdef IMAO_SPATIAL_PREVIEW
#include "Runtime/AnchorReadout.h"
#endif
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <chrono>
#include <thread>
#include <filesystem>
#include <iostream>
#include <stdexcept>
using namespace std::chrono_literals;
// Observe allocations on the submitting thread only; inference remains concurrent.
class SubmitAllocator final : public cv::MatAllocator {
public:
    cv::MatAllocator* base = cv::Mat::getDefaultAllocator();
    const std::thread::id owner = std::this_thread::get_id();
    mutable size_t maximumBytes = 0;
    cv::UMatData* allocate(int dims, const int* sizes, int type, void* data, size_t* step,
        cv::AccessFlag flags, cv::UMatUsageFlags usage) const override {
        if (!data && std::this_thread::get_id() == owner) {
            size_t bytes = CV_ELEM_SIZE(type);
            for (int i = 0; i < dims; ++i) bytes *= sizes[i];
            maximumBytes = (std::max)(maximumBytes, bytes);
        }
        return base->allocate(dims, sizes, type, data, step, flags, usage);
    }
    bool allocate(cv::UMatData* data, cv::AccessFlag flags, cv::UMatUsageFlags usage) const override {
        return base->allocate(data, flags, usage);
    }
    void deallocate(cv::UMatData* data) const override { base->deallocate(data); }
};
// Partial HUD frames must preserve the whole 10:1 CTC input, including Z.
static void CheckPackedCoordinatePixels() {
    for (const auto size : {cv::Size(1280, 720), cv::Size(1600, 900), cv::Size(1920, 1080),
                            cv::Size(2560, 1440), cv::Size(2560, 1600), cv::Size(3440, 1440),
                            cv::Size(3840, 2160)}) {
        const auto region = CtcCoordinateRecognizer::Region(size);
        const auto box = hud::CaptureRegions(hud::Layout::For(size)).back();
        cv::Mat pixels(1, box.area(), CV_8UC4, cv::Scalar::all(255));
        const auto crop = CapturePixels::Packed(pixels, size, {box}).OwnedCrop(region);
        const int width = region.height * 10;
        if (crop.empty() || width > crop.cols ||
            cv::countNonZero(crop.colRange(0, width).reshape(1)) != 4 * width * region.height) {
            std::cerr << "client=" << size << " captured=" << box << " CTC width=" << width << '\n';
            throw std::runtime_error("packed HUD frame lost coordinate pixels");
        }
    }
}

#ifdef IMAO_SPATIAL_PREVIEW
static void CheckAnchorWorker(const cv::Mat& crop,const CoordinateCandidate& expected) {
    using namespace DirectionHud;
    using Clock=NavigationHeight::Clock;
    const auto check=[](bool pass,const char* why) { if(!pass) throw std::runtime_error(why); };
    cv::Mat frame(1440,2560,CV_8UC3,cv::Scalar::all(0));
    crop.copyTo(frame(CtcCoordinateRecognizer::Region(frame.size())));
    const CapturePixels pixels(frame);
    auto signal=std::make_shared<LocalizationSignal>();
    auto seen=signal->Snapshot();
    std::this_thread::sleep_for(110ms);
    CoordinateRecognitionRequest r;
    r.sessionId=22; r.uiGeneration=12; r.frameId=201; r.requestId=101;
    r.completionSignal=signal;
    r.capturedAt=Clock::now()-500ms;
    check(!SubmitAnchorOcr(r,pixels),"stale anchor submission");
    r.capturedAt=Clock::now();
    auto ticket=SubmitAnchorOcr(r,pixels);
    check(bool(ticket),"fresh anchor submission");
    const auto deadline=Clock::now()+5s;
    while (!ticket->ready.load() && Clock::now()<deadline) std::this_thread::sleep_for(1ms);
    check(ticket->ready.load() && ticket->result.status==CoordinateRecognitionStatus::Ready &&
          ticket->result.candidates.front().z==expected.z,"actual preview OCR");
    check(!IdentifyWorldCoordinates::HasLatestResult() && signal->Snapshot().result==seen.result,
          "anchor inference woke localization or occupied its result slot");
    std::this_thread::sleep_for(55ms);
    check(!SubmitAnchorOcr(r,pixels),"duplicate capture inference");
    ++r.requestId;
    check(IdentifyWorldCoordinates::Submit(r,pixels),"preview blocked priority OCR");
    check(signal->WaitUntil(seen,Clock::now()+5s,false),"regular inference missing");
    CoordinateRecognitionResult regular;
    check(IdentifyWorldCoordinates::TryTakeLatestResult(regular) && regular.requestId==r.requestId &&
          regular.status==CoordinateRecognitionStatus::Ready && regular.candidates.front().x==expected.x &&
          regular.inferenceMilliseconds==0,"same capture must reuse raw OCR under normal request identity");
    ++r.frameId; r.capturedAt=Clock::now();
    check(!SubmitAnchorOcr(r,pixels),"yield to recent regular OCR");
    std::this_thread::sleep_for(110ms);
    ++r.requestId; r.capturedAt=Clock::now();
    seen=signal->Snapshot();
    ticket=SubmitAnchorOcr(r,pixels);
    check(bool(ticket),"priority contention setup");
    ++r.frameId; ++r.requestId; r.capturedAt=Clock::now();
    check(IdentifyWorldCoordinates::Submit(r,pixels) && signal->WaitUntil(seen,Clock::now()+5s,false) &&
        IdentifyWorldCoordinates::TryTakeLatestResult(regular) && regular.frameId==r.frameId &&
        regular.inferenceMilliseconds>0 && ticket->ready.load(),"normal worker owns priority result");
    std::this_thread::sleep_for(110ms);
    seen=signal->Snapshot();
    AnchorReadout reader;
    const AnchorContext key{22,12,3,8,"p","r","chest"};
    const Coordinate visual(expected.x,expected.y);
    const auto start=Clock::now();
    auto capture=start;
    int used=0;
    for (int i=0;i<120;++i) {
        std::this_thread::sleep_until(start+std::chrono::microseconds(1000000LL*i/60));
        const auto now=Clock::now();
        if (i%2==0) capture=now;
        auto fix=reader.Update(key,visual,300+i/2,capture,now,{},[&](CoordinateRecognitionRequest q) {
            return SubmitAnchorOcr(std::move(q),pixels);
        });
        if (fix) {
            check(fix->x==expected.x && fix->y==expected.y && fix->z==expected.z,"preview XYZ mismatch");
            ++used;
        }
    }
    const auto& stats=reader.Stats();
    check(stats.submitted>1 && stats.done>1 && stats.published>0 && used>0 &&
          !IdentifyWorldCoordinates::HasLatestResult() && signal->Snapshot().result==seen.result,
          "independent sampling produced no usable XYZ or leaked into normal path");
    std::cout<<"PASS real CTC preview in 2s, submitted="<<stats.submitted<<" done="<<stats.done
             <<" published="<<stats.published<<" consumedTicks="<<used<<" localizationWakes=0\n";
}
#endif

// Regression traces from both recognizers. No screenshots, dates or
// world-coordinate priors are needed to separate two groups of labels.
static void CheckCtcSpacing() {
    const auto read = [](std::string_view text, std::initializer_list<int> columns) {
        if (text.size() != columns.size()) throw std::runtime_error("bad CTC test data");
        CoordinateCtc::LineDecoder decoder(80);
        int step = 0;
        for (int t : columns) {
            while (step < t) decoder.Push(0,step++,1.);
            decoder.Push(text.front(),step++,t >= 64 ? .35 : .98);
            text.remove_prefix(1);
        }
        return decoder.Finish();
    };
    const auto shortLine = read("-25,500,7212",{5,10,14,17,20,24,28,31,34,39,67,71});
    if (shortLine.text != "-25,500,72" || !shortLine.spacingValid ||
        !shortLine.separateSuffix || shortLine.minProb != .98)
        throw std::runtime_error("date was included in XYZ or its confidence");
    const auto legal = read("3011,1359,29",{7,11,15,19,22,25,30,34,38,41,44,77});
    if (legal.text != "3011,1359,2") throw std::runtime_error("plausible but wrong height");
    const auto longLine = read("-7445,-229,-360",{6,9,14,18,22,25,27,31,35,39,42,44,48,53,57});
    if (longLine.text != "-7445,-229,-360" || !longLine.spacingValid || longLine.separateSuffix)
        throw std::runtime_error("long/repeated/signed coordinates were clipped");
    if (read("25,500,72",{10,14,17,20,24,28,31,34,39}).spacingValid ||
        read("-1488,220,167",{6,9,14,18,22,25,28,37,41,43,47,51,55}).spacingValid ||
        read("25,500,72",{7,11,14,17,21,25,28,32,40}).spacingValid)
        throw std::runtime_error("suspected missing sign or digit should force a retry");
    if (read("1,2,12",{7,10,14,17,46,50}).text != "1,2,")
        throw std::runtime_error("date supplied the missing height");
    if (!read("-464,-109,17",{6,10,14,18,21,23,25,33,37,39,41,45}).spacingValid)
        throw std::runtime_error("peak jitter with intact line width was treated as a deletion");
    CoordinateCtc::LineDecoder runs(80);
    runs.Push('1',5,.4);
    runs.Push('1',6,.98);
    runs.Push('1',7,.88);
    runs.Push(0,8,.99);
    runs.Push('1',11,.95);
    const auto repeated = runs.Finish();
    if (repeated.text != "11" || repeated.minProb != .95 || !repeated.spacingValid)
        throw std::runtime_error("greedy CTC run collapse or peak position changed");

    const auto player = read("-1254,1816,227",{5,9,14,18,22,24,27,32,36,40,43,47,64,67});
    if (player.spacingValid || player.text.substr(0,player.prefix.length) != "-1254,1816,2" ||
        player.prefix.gap != 17 || player.prefix.threshold != 13 || player.prefix.minProb != .98)
        throw std::runtime_error("date fragments tainted the coordinate prefix");
    const auto video = read("2987,1241,202701",{7,11,16,19,22,25,30,34,38,40,44,58,62,65,73,76});
    if (video.text.substr(0,video.prefix.length) != "2987,1241,2" || video.prefix.threshold != 12)
        throw std::runtime_error("digit pitch must be measured within X and Y");
    if (!read("2987,1241,27",{7,11,16,19,22,25,30,34,38,40,44,56}).prefix.length ||
        read("-1254,1816,27",{5,9,14,18,22,24,27,32,36,40,43,47,59}).prefix.length ||
        read("12,34,57",{7,11,14,17,21,24,28,44}).prefix.length ||
        read("2987,1241,27",{9,11,16,19,22,25,30,34,38,40,44,58}).prefix.length ||
        read("2987,1241,27",{7,11,17,19,22,25,30,34,38,40,44,58}).prefix.length ||
        read("2987,1241,27",{7,11,16,19,22,25,30,34,38,40,42,56}).prefix.length ||
        read("2987,1241,7",{7,11,16,19,22,25,30,34,38,40,55}).prefix.length ||
        shortLine.prefix.length)
        throw std::runtime_error("unsafe or redundant adaptive split");
}

static void CheckRecoveredPrefix() {
    CoordinateCtc::PrefixCheck check;
    const std::string text = "2987,1241,2";
    cv::Mat strip(33,330,CV_8UC3,cv::Scalar::all(127));
    const auto putDigit = [&](int center) {
        cv::Mat digit;
        CoordinateCtc::DigitTemplates()[8].convertTo(digit,CV_8U,40.,127.);
        cv::Mat bgr;
        cv::cvtColor(digit,bgr,cv::COLOR_GRAY2BGR);
        bgr.copyTo(strip(cv::Rect(center-8,3,16,23)));
    };
    if (check.Verify(strip,text,.98).heightTrusted)
        throw std::runtime_error("blank pixels confirmed a recovered height");
    putDigit(220); // date starts here for this line, regardless of its first digit
    if (!check.Verify(strip,text,.98).heightTrusted || check.Verify(strip,text,.89).heightTrusted ||
        check.Verify(strip.colRange(0,220),text,.98).heightTrusted)
        throw std::runtime_error("date evidence, confidence or image extent was ignored");
    putDigit(200); // another coordinate digit would make this height incomplete
    const auto truncated = check.Verify(strip,text,.98);
    if (truncated.heightTrusted || truncated.signConflict)
        throw std::runtime_error("a truncated height was accepted");
    // A minus in place of the X/Y separator can fool the cloud recognizer
    // into returning a plausible position in the opposite hemisphere.
    cv::rectangle(strip,cv::Rect(90,16,10,2),cv::Scalar::all(230),cv::FILLED);
    if (!check.Verify(strip,text,.98).signConflict || !check.Verify(strip,text,.78).signConflict)
        throw std::runtime_error("minus at the first comma allowed a recovered position");
    strip.setTo(cv::Scalar::all(127));
    cv::rectangle(strip,cv::Rect(99,16,10,2),cv::Scalar::all(230),cv::FILLED);
    if (check.Verify(strip,"2987,-1241,2",.98).signConflict)
        throw std::runtime_error("a sign after the comma blocked a negative Y");
}

int main(int argc,char**argv) {
    auto require=[](bool b){if(!b)throw std::runtime_error("coordinate runtime invariant failed");};
    try {
        CheckCtcSpacing();
        CheckRecoveredPrefix();
        CheckPackedCoordinatePixels();
        const bool fullFrame = argc == 4 && std::string_view(argv[3]) == "--snapshot";
        if(argc!=3 && !fullFrame)throw std::runtime_error("Usage: model-directory image.png [--snapshot]");
        const auto model=std::filesystem::absolute(argv[1]);
        IdentifyWorldCoordinates::BeginPreload(model.string());std::string error;
        require(IdentifyWorldCoordinates::AwaitReady(error));
        auto crop=cv::imread(argv[2]);
        if (fullFrame) {
            const auto region = CtcCoordinateRecognizer::Region(crop.size());
            require(!region.empty());
            cv::Mat resized;
            cv::resize(crop(region), resized, cv::Size(608,33));
            crop = std::move(resized);
        }
        require(crop.size()==cv::Size(608,33));
        cv::Mat frame(1440,2560,CV_8UC3,cv::Scalar::all(0));crop.copyTo(frame(CtcCoordinateRecognizer::Region(frame.size())));
        CoordinateRecognitionRequest request;
        request.sessionId=13;request.uiGeneration=7;request.frameId=42;request.requestId=99;
        request.capturedAt=std::chrono::steady_clock::now();const auto captured=request.capturedAt;
        auto signal=std::make_shared<LocalizationSignal>();
        const auto observed=signal->Snapshot();
        request.completionSignal=signal;
        request.snapshot=frame;
        SubmitAllocator allocations;
        cv::Mat::setDefaultAllocator(&allocations);
        bool submitted = false;
        try { submitted = IdentifyWorldCoordinates::Submit(std::move(request)); }
        catch (...) { cv::Mat::setDefaultAllocator(allocations.base); throw; }
        cv::Mat::setDefaultAllocator(allocations.base);
        require(submitted);
        const size_t cropBytes = crop.total() * crop.elemSize();
        std::cout << "OCR submit maxAllocationBytes=" << allocations.maximumBytes
            << " cropBytes=" << cropBytes << " frameBytes=" << frame.total()*frame.elemSize() << '\n';
        if (allocations.maximumBytes > cropBytes)
            throw std::runtime_error("OCR submission must own only coordinate pixels, not a full frame");
        // Submit owns pixels even if the capture buffer is immediately reused.
        frame.setTo(cv::Scalar::all(0));
        require(signal->WaitUntil(observed,std::chrono::steady_clock::now()+5s,false));
        require(IdentifyWorldCoordinates::HasLatestResult());
        CoordinateRecognitionResult result;bool arrived=false;
        for(int i=0;i<1000&&!arrived;++i){arrived=IdentifyWorldCoordinates::TryTakeLatestResult(result);if(!arrived)std::this_thread::sleep_for(5ms);}
        require(arrived&&result.sessionId==13&&result.uiGeneration==7&&result.frameId==42&&result.requestId==99&&result.capturedAt==captured);
        require(!IdentifyWorldCoordinates::HasLatestResult());
        CtcCoordinateRecognizer direct(model);const auto selected=direct.Recognize(crop,true);
        require(!selected.is_null()&&result.status==CoordinateRecognitionStatus::Ready&&result.candidates.size()==1);
        require(result.candidates[0].x==selected["xy"][0]&&result.candidates[0].y==selected["xy"][1]);
        require(result.candidates[0].hasHeight && result.candidates[0].z==selected.at("z"));
        std::cout << "OCR height=" << result.candidates[0].z << " score=" << result.candidates[0].modelScore << '\n';
        // Exercise original-size calibration, BGRA capture, non-contiguous frames,
        // unsupported resolutions and empty input against the synchronous path.
        int caseId = 100;
        for (const auto size : {cv::Size(1920,1080), cv::Size(2560,1440), cv::Size(2560,1600), cv::Size(3840,2160),
                cv::Size(20,20), cv::Size()}) {
            for (const int type : {CV_8UC3, CV_8UC4}) {
                cv::Mat backing, source;
                if (!size.empty()) {
                    backing = cv::Mat(size.height, size.width + 16, type, cv::Scalar::all(0));
                    source = backing(cv::Rect({}, size));
                    const auto region = CtcCoordinateRecognizer::Region(size);
                    if (!region.empty()) {
                        cv::Mat pixels; cv::resize(crop, pixels, region.size());
                        if (type == CV_8UC4) cv::cvtColor(pixels, pixels, cv::COLOR_BGR2BGRA);
                        pixels.copyTo(source(region));
                    }
                }
                const auto expected = IdentifyWorldCoordinates::RecognizeSnapshotForDiagnostics(source);
                std::this_thread::sleep_for(60ms);
                CoordinateRecognitionRequest next;
                next.sessionId = 13; next.uiGeneration = 7;
                next.frameId = next.requestId = ++caseId;
                next.capturedAt = std::chrono::steady_clock::now();
                const auto nextCaptured = next.capturedAt;
                next.deadlineScheduled = true; next.snapshot = source;
                const auto pending = signal->Snapshot(); next.completionSignal = signal;
                SubmitAllocator measured;
                cv::Mat::setDefaultAllocator(&measured);
                bool accepted = false;
                try { accepted = IdentifyWorldCoordinates::Submit(std::move(next)); }
                catch (...) { cv::Mat::setDefaultAllocator(measured.base); throw; }
                cv::Mat::setDefaultAllocator(measured.base);
                require(accepted);
                const auto region = CtcCoordinateRecognizer::Region(size);
                const size_t ownedBytes = region.area() * CV_ELEM_SIZE(type);
                require(measured.maximumBytes == ownedBytes);
                source.setTo(cv::Scalar::all(0));
                require(signal->WaitUntil(pending,std::chrono::steady_clock::now()+5s,false));
                CoordinateRecognitionResult actual;
                require(IdentifyWorldCoordinates::TryTakeLatestResult(actual));
                require(actual.sessionId==13 && actual.uiGeneration==7 && actual.frameId==caseId &&
                    actual.requestId==caseId && actual.capturedAt==nextCaptured);
                require(actual.status==expected.status && actual.candidates.size()==expected.candidates.size());
                for (size_t i=0;i<actual.candidates.size();++i) {
                    const auto& a=actual.candidates[i]; const auto& b=expected.candidates[i];
                    require(a.x==b.x && a.y==b.y && a.z==b.z && a.modelScore==b.modelScore && a.rawText==b.rawText);
                }
                std::cout << "OCR queue case=" << caseId << " size=" << size.width << 'x' << size.height
                    << " channels=" << CV_MAT_CN(type) << " ownedBytes=" << ownedBytes << '\n';
            }
        }
        // A real worker exception is converted to NoCandidate, but must also
        // replace stale successful backend status; a later good frame recovers.
        const auto healthyBackend = RuntimeStatus::Snapshot();
        for (const bool malformed : {true, false}) {
            std::this_thread::sleep_for(60ms);
            CoordinateRecognitionRequest next;
            next.sessionId = 13; next.uiGeneration = 7;
            next.frameId = next.requestId = ++caseId;
            next.capturedAt = std::chrono::steady_clock::now();
            next.deadlineScheduled = true;
            next.snapshot = cv::Mat(1440, 2560, malformed ? CV_8UC2 : CV_8UC3, cv::Scalar::all(0));
            if (!malformed) crop.copyTo(next.snapshot(CtcCoordinateRecognizer::Region(next.snapshot.size())));
            const auto pending = signal->Snapshot(); next.completionSignal = signal;
            require(IdentifyWorldCoordinates::Submit(std::move(next)));
            require(signal->WaitUntil(pending, std::chrono::steady_clock::now()+5s, false));
            CoordinateRecognitionResult actual;
            require(IdentifyWorldCoordinates::TryTakeLatestResult(actual));
            const auto backend = RuntimeStatus::Snapshot();
            require(backend.ocrRequested == healthyBackend.ocrRequested && backend.ocrAdapter == healthyBackend.ocrAdapter);
            if (malformed) {
                require(actual.status == CoordinateRecognitionStatus::NoCandidate);
                if (backend.ocrBackend != "failed") throw std::runtime_error("worker swallowed inference failure without publishing failed backend");
                require(backend.ocrFallback.find("unsupported coordinate crop pixels") != std::string::npos);
                require(backend.ocrFallback.find(healthyBackend.ocrFallback) != std::string::npos);
            } else {
                require(actual.status == CoordinateRecognitionStatus::Ready);
                require(backend.ocrBackend == healthyBackend.ocrBackend && backend.ocrFallback == healthyBackend.ocrFallback);
            }
        }
        std::cout << "PASS real worker failure publishes failed backend and later successful recognition recovers\n";
#ifdef IMAO_SPATIAL_PREVIEW
        CheckAnchorWorker(crop,result.candidates.front());
#endif
        IdentifyWorldCoordinates::Shutdown();require(!IdentifyWorldCoordinates::isLoaded.load());
        IdentifyWorldCoordinates::BeginPreload((model/"missing"/"coordinate-ctc").string());
        require(!IdentifyWorldCoordinates::AwaitReady(error)&&!error.empty());
        IdentifyWorldCoordinates::Shutdown();
        std::cout<<"Coordinate async runtime tests passed\n";
    }catch(const std::exception&e){IdentifyWorldCoordinates::Shutdown();std::cerr<<e.what()<<'\n';return 1;}
}
