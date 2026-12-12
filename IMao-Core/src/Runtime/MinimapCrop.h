#pragma once
#include "CapturePixels.h"
#include <opencv2/imgproc.hpp>

// One localization pass owns its output. Only the geometry mask is shared
// across passes on the localization thread, never handed to a worker.
class MinimapCrop {
public:
    MinimapCrop(const CapturePixels& frame, cv::Rect region, cv::Mat& mask)
        : source_(frame(region)), mask_(mask) {}

    float Radius() const { return source_.rows / 2.0f; }
    bool Prepared() const { return !pixels_.empty(); }

    const cv::Mat& Pixels() {
        if (Prepared() || source_.empty()) return pixels_;
        if (mask_.size() != source_.size() || mask_.type() != CV_8UC1) {
            mask_ = cv::Mat::zeros(source_.size(), CV_8UC1);
            const cv::Point center(source_.cols / 2, source_.rows / 2);
            cv::circle(mask_, center, (std::min)(source_.cols, source_.rows) / 2 - 3, 255, -1);
        }
        // A newly allocated masked copy initializes the outside to zero.
        source_.copyTo(pixels_, mask_);
        return pixels_;
    }

private:
    cv::Mat source_, pixels_;
    cv::Mat& mask_;
};
