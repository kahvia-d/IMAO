#include "IdentifyWorldCoordinates.h"

#include "../../Diagnostics/Diagnostics.h"
#include "../../Diagnostics/ReproCapture.h"
#include "../../Runtime/ThreadPriority.h"
#include "../../Runtime/RuntimeStatus.h"
#include "../../Runtime/OcrBackendOperation.h"
#include "../../Runtime/ReadoutWorkSchedule.h"
#include "CtcCoordinateRecognizer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

std::atomic_bool IdentifyWorldCoordinates::isLoaded = false;

namespace {
constexpr auto kMinimumSubmissionInterval = ReadoutWorkSchedule::SubmissionInterval();

OcrBackendInfo ReadOcrBackend(const CtcCoordinateRecognizer& recognizer) {
    const auto info = recognizer.RuntimeInfo();
    return {info.value("requested", ""), info.value("backend", "waiting"),
        info.value("adapter", 0), info.value("fallback", "")};
}

double MillisecondsSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

class CoordinateRecognizerRuntime {
public:
    ~CoordinateRecognizerRuntime() { Shutdown(); }

    void Begin(const std::string& modelDirectory, const std::string& dictionaryPath) {
        std::scoped_lock lock(mutex_);
        if (started_) return;
        started_ = true;
        initializationComplete_ = false;
        error_.clear();
        RuntimeStatus::SetOcrBackend("", "waiting", 0, "");
        initThread_ = std::jthread([this, modelDirectory, dictionaryPath](std::stop_token stopToken) {
            Initialize(stopToken, modelDirectory, dictionaryPath);
        });
        workerThread_ = std::jthread([this](std::stop_token stopToken) { Worker(stopToken); });
        // OCR and the coordinate search are the tool's heaviest CPU consumers; they must yield to the
        // game instead of sharing the scheduler evenly with it.
        ThreadPriority::MakeBackground(initThread_);
        ThreadPriority::MakeBackground(workerThread_);
    }

    bool Await(std::string& error) {
        std::unique_lock lock(mutex_);
        condition_.wait(lock, [this] { return initializationComplete_; });
        error = error_;
        return ctc_ != nullptr;
    }

    bool Submit(CoordinateRecognitionRequest request, const CapturePixels& source) {
        std::scoped_lock lock(mutex_);
        const auto now = std::chrono::steady_clock::now();
        if (!started_ || !initializationComplete_ || ctc_ == nullptr ||
            (lastSubmittedAt_ != std::chrono::steady_clock::time_point{} &&
                now - lastSubmittedAt_ < (request.deadlineScheduled ? std::chrono::milliseconds(50) : kMinimumSubmissionInterval))) return false;
        const size_t sourceBytes = source.Storage().total() * source.Storage().elemSize();
        const cv::Size sourceSize = source.size();
        const auto region = CtcCoordinateRecognizer::Region(sourceSize);
        request.snapshot = source.OwnedCrop(region);
        if (inputStorageTraces_++ < 16)
            Diagnostics::Record("ocr-input-storage", "sourceBytes=" + std::to_string(sourceBytes) +
                " ownedBytes=" + std::to_string(request.snapshot.total() * request.snapshot.elemSize()) +
                " cropped=" + std::to_string(!sourceSize.empty()));
        request.submittedAt = now;
        pendingRequest_ = QueuedRequest{ std::move(request), sourceSize };
        lastSubmittedAt_ = now;
        condition_.notify_all();
        return true;
    }

    bool HasResult() { std::scoped_lock lock(mutex_); return latestResult_.has_value(); }

    bool TakeResult(CoordinateRecognitionResult& result) {
        const auto takeStartedAt = std::chrono::steady_clock::now();
        std::scoped_lock lock(mutex_);
        const auto takeLockAcquiredAt = std::chrono::steady_clock::now();
        if (!latestResult_.has_value()) return false;
        result = std::move(*latestResult_);
        latestResult_.reset();
        result.dequeuedAt = std::chrono::steady_clock::now();
        result.takeStartedAt = takeStartedAt;
        result.takeLockAcquiredAt = takeLockAcquiredAt;
        result.takeLockWaitMilliseconds = std::chrono::duration<double, std::milli>(
            takeLockAcquiredAt - takeStartedAt).count();
        return true;
    }

    CoordinateRecognitionResult Recognize(const CoordinateRecognitionRequest& request,
        cv::Size sourceFrameSize = {}) {
        ReproCapture::Scope reproRequest({{"captureRun", request.sessionId}, {"frameId", request.frameId},
            {"requestId", request.requestId}, {"stage", "ocr-recognize"}});
        CoordinateRecognitionResult result;
        result.sessionId = request.sessionId;
        result.uiGeneration = request.uiGeneration;
        result.frameId = request.frameId;
        result.requestId = request.requestId;
        result.capturedAt = request.capturedAt;

        if (!ctc_) {
            result.status = CoordinateRecognitionStatus::ModelUnavailable;
            return result;
        }
        const bool cropped = !sourceFrameSize.empty();
        const auto originalSize = cropped ? sourceFrameSize : request.snapshot.size();
        const auto region = CtcCoordinateRecognizer::Region(originalSize);
        if (request.snapshot.empty() || region.empty() || (cropped && request.snapshot.size() != region.size())) {
            result.status = CoordinateRecognitionStatus::UnsupportedResolution;
            return result;
        }
        const auto started = std::chrono::steady_clock::now();
        const bool calibrated = originalSize == cv::Size(2560, 1440) &&
            region == cv::Rect(32, 1405, 608, 33);
        ReproCapture::Image("ocr-crop", cropped ? request.snapshot : request.snapshot(region),
            {{"sourceSize", {originalSize.width, originalSize.height}},
            {"crop", {region.x, region.y, region.width, region.height}}, {"calibrated", calibrated},
            {"capturedSteadyMs", std::chrono::duration_cast<std::chrono::milliseconds>(request.capturedAt.time_since_epoch()).count()}});
        const auto lockStart = std::chrono::steady_clock::now();
        std::scoped_lock inferenceLock(inferenceMutex_);
        const double lockMs = MillisecondsSince(lockStart);
        CtcCoordinateRecognizer::Timing timing;
        const auto selected = RunOcrInferenceReporting(
            [&] { return ctc_->Recognize(cropped ? request.snapshot : request.snapshot(region), calibrated, &timing); },
            [&] { return ReadOcrBackend(*ctc_); });
        result.inferenceMilliseconds = MillisecondsSince(started);
        if (!selected.is_null()) {
            CoordinateCandidate candidate;
            candidate.x = selected["xy"][0]; candidate.y = selected["xy"][1];
            candidate.z = selected["z"].is_null() ? 0 : selected["z"].get<int>();
            candidate.modelScore = selected["xyScore"];
            candidate.rawText = selected["textXY"];
            result.candidates.push_back(std::move(candidate));
        }
        result.status = result.candidates.empty() ? CoordinateRecognitionStatus::NoCandidate : CoordinateRecognitionStatus::Ready;
        if (result.inferenceMilliseconds >= 100) {
            Diagnostics::Record("ocr-slow-stages","request=" + std::to_string(request.requestId) +
                " lockMs=" + std::to_string(lockMs) + " firstPassMs=" + std::to_string(timing.firstPassMs) +
                " enhancementMs=" + std::to_string(timing.enhancementMs) + " retryMs=" + std::to_string(timing.retryMs) +
                " memorySampleMs=" + std::to_string(timing.memorySampleMs) +
                " totalMs=" + std::to_string(result.inferenceMilliseconds));
        }
        Diagnostics::Record("coordinate-recognition", "model=ctc candidates=" +
            std::to_string(result.candidates.size()) + " inferenceMs=" + std::to_string(result.inferenceMilliseconds) +
            " runtime=" + ctc_->RuntimeInfo().dump());
        return result;
    }

    bool RecognizePrepared(const cv::Mat& image, Coordinate& output) {
        if (image.empty()) return false;
        std::scoped_lock inferenceLock(inferenceMutex_);
        if (!ctc_) return false;
        const auto selected = ctc_->Recognize(image, false);
        if (selected.is_null()) return false;
        CoordinateCandidate candidate;
        candidate.x = selected["xy"][0];
        candidate.y = selected["xy"][1];
        candidate.z = selected["z"].is_null() ? 0 : selected["z"].get<int>();
        output = candidate.Position();
        return true;
    }

    CoordinateRecognitionResult RecognizeCrop(const cv::Mat& coordinateCrop,
        std::optional<Coordinate> previousTrusted, bool useTopHatRoute) {
        (void)previousTrusted;
        (void)useTopHatRoute;
        CoordinateRecognitionResult result;
        if (coordinateCrop.empty()) return result;
        std::scoped_lock inferenceLock(inferenceMutex_);
        if (!ctc_) {
            result.status = CoordinateRecognitionStatus::ModelUnavailable;
            return result;
        }
        const auto started = std::chrono::steady_clock::now();
        const auto selected = ctc_->Recognize(coordinateCrop, false);
        result.inferenceMilliseconds = MillisecondsSince(started);
        if (!selected.is_null()) {
            CoordinateCandidate candidate;
            candidate.x = selected["xy"][0]; candidate.y = selected["xy"][1];
            candidate.z = selected["z"].is_null() ? 0 : selected["z"].get<int>();
            candidate.modelScore = selected["xyScore"];
            candidate.rawText = selected["textXY"];
            result.candidates.push_back(std::move(candidate));
        }
        result.status = result.candidates.empty() ? CoordinateRecognitionStatus::NoCandidate : CoordinateRecognitionStatus::Ready;
        return result;
    }

    void Shutdown() {
        std::jthread init;
        std::jthread worker;
        {
            std::scoped_lock lock(mutex_);
            if (initThread_.joinable()) initThread_.request_stop();
            if (workerThread_.joinable()) workerThread_.request_stop();
            init = std::move(initThread_);
            worker = std::move(workerThread_);
            condition_.notify_all();
        }
        if (init.joinable()) init.join();
        if (worker.joinable()) worker.join();
        {
            std::scoped_lock inferenceLock(inferenceMutex_);
            ctc_.reset();
        }
        {
            std::scoped_lock lock(mutex_);
            started_ = false;
            initializationComplete_ = false;
            error_.clear();
            pendingRequest_.reset();
            latestResult_.reset();
            lastSubmittedAt_ = {};
            inputStorageTraces_ = 0;
        }
        IdentifyWorldCoordinates::isLoaded.store(false);
    }

private:
    void Initialize(std::stop_token stopToken, const std::string& modelDirectory,
        const std::string& requestedDictionaryPath) {
        (void)requestedDictionaryPath;
        const auto start = std::chrono::steady_clock::now();
        Diagnostics::RecordMemory("ocr-init-before");
        std::unique_ptr<CtcCoordinateRecognizer> ctc;
        std::string failure;
        try {
            ctc = std::make_unique<CtcCoordinateRecognizer>(std::filesystem::path(modelDirectory));
            Diagnostics::RecordMemory("ocr-ctc-model-warmup-ready");
            Diagnostics::Record("ocr-backend", ctc->RuntimeInfo().dump());
            if (stopToken.stop_requested()) throw std::runtime_error("CTC initialization cancelled");
        }
        catch (const std::exception& exception) {
            failure = exception.what();
            ctc.reset();
        }

        bool ready = false;
        {
            std::scoped_lock inferenceLock(inferenceMutex_);
            ctc_ = std::move(ctc);
            ready = ctc_ != nullptr;
            if (ctc_) ReadOcrBackend(*ctc_).Publish();
            else RuntimeStatus::SetOcrBackend("", "failed", 0, failure);
        }
        {
            std::scoped_lock lock(mutex_);
            error_ = std::move(failure);
            initializationComplete_ = true;
        }
        IdentifyWorldCoordinates::isLoaded.store(ready);
        Diagnostics::Record("ocr-initialize", "durationMs=" + std::to_string(MillisecondsSince(start)) +
            " ready=" + std::to_string(ready) + " error=" + error_);
        // Measured here, on the initialization thread, rather than in Await(): no caller in the host ever
        // awaits, so Await is dead code and the linker drops it - the first version of this probe was dropped
        // with it and the log simply had no OCR line at all (2026-10-02).
        Diagnostics::RecordMemory(ready ? "ocr-ready" : "ocr-failed");
        condition_.notify_all();
    }

    void Worker(std::stop_token stopToken) {
        const auto start = std::chrono::steady_clock::now();
        try {
            CtcCoordinateRecognizer::WarmupColorConversion();
            Diagnostics::Record("ocr-color-warmup","durationMs=" + std::to_string(MillisecondsSince(start)));
        } catch (...) {
            Diagnostics::Record("ocr-color-warmup","failed, retry on actual enhanced input");
        }
        while (!stopToken.stop_requested()) {
            QueuedRequest queued;
            auto& request = queued.request;
            {
                std::unique_lock lock(mutex_);
                condition_.wait(lock, [&] {
                    return stopToken.stop_requested() ||
                        (initializationComplete_ && pendingRequest_.has_value());
                });
                if (stopToken.stop_requested()) return;
                queued = std::move(*pendingRequest_);
                pendingRequest_.reset();
            }

            // OCR runs in its own jthread.  Treat an inference/preprocessing
            // failure as a no-candidate result instead of terminating the host
            // process because an exception escaped the thread entry point.
            ReproCapture::Scope reproWorker({{"captureRun", request.sessionId}, {"frameId", request.frameId},
                {"requestId", request.requestId}, {"stage", "ocr-worker"}});
            CoordinateRecognitionResult result;
            result.sessionId = request.sessionId;
            result.uiGeneration = request.uiGeneration;
            result.frameId = request.frameId;
            result.requestId = request.requestId;
            result.capturedAt = request.capturedAt;
            result.status = CoordinateRecognitionStatus::NoCandidate;
            try {
                result = Recognize(request, queued.sourceFrameSize);
            }
            catch (const cv::Exception& exception) {
                Diagnostics::Record("ocr-worker", std::string("OpenCV exception: ") + exception.what());
            }
            catch (const std::exception& exception) {
                Diagnostics::Record("ocr-worker", std::string("exception: ") + exception.what());
            }
            catch (...) {
                Diagnostics::Record("ocr-worker", "unknown exception");
            }
            result.processingFinishedAt = std::chrono::steady_clock::now();
            const auto publishLockStartedAt = std::chrono::steady_clock::now();
            {
                std::scoped_lock lock(mutex_);
                const auto publishLockAcquiredAt = std::chrono::steady_clock::now();
                result.workerPublishLockWaitMilliseconds = std::chrono::duration<double, std::milli>(
                    publishLockAcquiredAt - publishLockStartedAt).count();
                result.submittedAt = request.submittedAt;
                result.completedAt = std::chrono::steady_clock::now();
                latestResult_ = std::move(result);
            }
            if (auto signal = request.completionSignal.lock()) signal->NotifyResult();
        }
    }

    std::mutex mutex_;
    std::condition_variable condition_;
    std::mutex inferenceMutex_;
    std::jthread initThread_;
    std::jthread workerThread_;
    std::unique_ptr<CtcCoordinateRecognizer> ctc_;
    bool started_ = false;
    bool initializationComplete_ = false;
    std::string error_;
    struct QueuedRequest {
        CoordinateRecognitionRequest request;
        cv::Size sourceFrameSize;
    };
    std::optional<QueuedRequest> pendingRequest_;
    size_t inputStorageTraces_ = 0;
    std::optional<CoordinateRecognitionResult> latestResult_;
    std::chrono::steady_clock::time_point lastSubmittedAt_{};
};

CoordinateRecognizerRuntime& Runtime() {
    static CoordinateRecognizerRuntime runtime;
    return runtime;
}
}

void IdentifyWorldCoordinates::BeginPreload(const std::string& recognitionModelDirectory,
    const std::string& characterDictionaryPath) {
    Runtime().Begin(recognitionModelDirectory, characterDictionaryPath);
}

bool IdentifyWorldCoordinates::AwaitReady(std::string& error) {
    return Runtime().Await(error);
}

bool IdentifyWorldCoordinates::Submit(CoordinateRecognitionRequest request) {
    const CapturePixels source(std::move(request.snapshot));
    return Submit(std::move(request), source);
}

bool IdentifyWorldCoordinates::Submit(CoordinateRecognitionRequest request, const CapturePixels& source) {
    return Runtime().Submit(std::move(request), source);
}

bool IdentifyWorldCoordinates::TryTakeLatestResult(CoordinateRecognitionResult& result) {
    return Runtime().TakeResult(result);
}

CoordinateRecognitionResult IdentifyWorldCoordinates::RecognizeCropForDiagnostics(
    const cv::Mat& coordinateCrop, std::optional<Coordinate> previousTrusted, bool useTopHatRoute) {
    std::string error;
    if (!AwaitReady(error)) {
        CoordinateRecognitionResult result;
        result.status = CoordinateRecognitionStatus::ModelUnavailable;
        return result;
    }
    return Runtime().RecognizeCrop(coordinateCrop, previousTrusted, useTopHatRoute);
}

CoordinateRecognitionResult IdentifyWorldCoordinates::RecognizeSnapshotForDiagnostics(
    const cv::Mat& snapshot, std::optional<Coordinate> previousTrusted, bool useTopHatRoute) {
    std::string error;
    if (!AwaitReady(error)) {
        CoordinateRecognitionResult result;
        result.status = CoordinateRecognitionStatus::ModelUnavailable;
        return result;
    }
    CoordinateRecognitionRequest request;
    request.snapshot = snapshot;
    request.clientRect = RECT{ 0, 0, snapshot.cols, snapshot.rows };
    request.previousTrusted = previousTrusted;
    request.useTopHatRoute = useTopHatRoute;
    return Runtime().Recognize(request);
}

void IdentifyWorldCoordinates::Shutdown() {
    Runtime().Shutdown();
}

void IdentifyWorldCoordinates::Init(std::string, std::string recModelDirectory,
    std::string recCharacterDictionaryPath, std::string) {
    BeginPreload(recModelDirectory, recCharacterDictionaryPath);
    std::string ignored;
    AwaitReady(ignored);
}

bool IdentifyWorldCoordinates::IdentifyCoordinate(const cv::Mat& image, Coordinate& output) {
    std::string error;
    if (!AwaitReady(error)) return false;
    return Runtime().RecognizePrepared(image, output);
}

bool IdentifyWorldCoordinates::IdentifyCoordinateFromSnapshot(const cv::Mat& snapshot, Coordinate& output, RECT rect) {
    std::string error;
    if (!AwaitReady(error)) return false;
    CoordinateRecognitionRequest request;
    request.snapshot = snapshot;
    request.clientRect = rect;
    const auto result = Runtime().Recognize(request);
    if (result.candidates.empty()) return false;
    output = result.candidates.front().Position();
    return true;
}

bool IdentifyWorldCoordinates::IdentifyCoordinateFromSnapshot(const cv::Mat& snapshot, Coordinate& output, HWND hwnd) {
    RECT rect{};
    if (!GetClientRect(hwnd, &rect)) return false;
    return IdentifyCoordinateFromSnapshot(snapshot, output, rect);
}

bool IdentifyWorldCoordinates::HasLatestResult() { return Runtime().HasResult(); }
