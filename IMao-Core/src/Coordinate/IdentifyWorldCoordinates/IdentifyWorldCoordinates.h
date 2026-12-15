#pragma once
#include "../../Runtime/CapturePixels.h"

#include "CoordinateCandidate.h"
#include "../../Runtime/LocalizationSignal.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <opencv2/core.hpp>
#include <string>

struct CoordinateRecognitionRequest {
    std::uint64_t sessionId = 0;
    std::uint64_t uiGeneration = 0;
    std::uint64_t frameId = 0;
    std::uint64_t requestId = 0;
    std::chrono::steady_clock::time_point capturedAt{};
    cv::Mat snapshot;

    std::chrono::steady_clock::time_point submittedAt{};
    std::weak_ptr<LocalizationSignal> completionSignal;
    bool deadlineScheduled = false;
};

class IdentifyWorldCoordinates {
public:
    static void BeginPreload(const std::string& recognitionModelDirectory);
    static bool AwaitReady(std::string& error);
    static bool Submit(CoordinateRecognitionRequest request);
    static bool Submit(CoordinateRecognitionRequest request, const CapturePixels& source);
    static bool TryTakeLatestResult(CoordinateRecognitionResult& result);
    static bool HasLatestResult();
    static CoordinateRecognitionResult RecognizeCropForDiagnostics(const cv::Mat& coordinateCrop);
    // Test support for a complete supported-resolution game capture.  Runtime
    // requests use the same recognition path and coordinate crop.
    static CoordinateRecognitionResult RecognizeSnapshotForDiagnostics(const cv::Mat& snapshot);
    static void Shutdown();

    static std::atomic_bool isLoaded;
};
