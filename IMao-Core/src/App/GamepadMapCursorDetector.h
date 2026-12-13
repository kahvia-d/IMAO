#pragma once
#include "MapUiVisualDetector.h"
#include <memory>

struct GamepadMapCursorDetection {
    bool visible = false;
    cv::Point2d center{};
    double radius = 0.0;
    double confidence = 0.0; // Geometric/brightness support score, not calibrated probability.
};

class GamepadMapCursorDetector {
public:
    // Full BGR/BGRA game-client capture; RECT supplies its physical dimensions.
    // Result is relative to the capture origin, never the OS cursor or an
    // assumed screen center. Ambiguous, obscured, and non-controller UI fail.
    static GamepadMapCursorDetection Detect(const cv::Mat& snapshot, const RECT& clientRect);
};

// ReadCursorTargets serializes requests. Cache the verdict only for the
// very same immutable capture, even if a pool slot or frame ID is reused.
template<class Frame>
class GamepadMapCursorCache {
public:
    GamepadMapCursorDetection Read(const std::shared_ptr<const Frame>& capture) {
        if (!capture) return {};
        if (detectedCapture_.lock() != capture) {
            detection_ = GamepadMapCursorDetector::Detect(capture->image.Full(), capture->clientRect);
            detectedCapture_ = capture;
        }
        return detection_;
    }

private:
    std::weak_ptr<const Frame> detectedCapture_;
    GamepadMapCursorDetection detection_;
};
