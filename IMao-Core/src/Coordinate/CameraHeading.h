#pragma once
#include <opencv2/core.hpp>
#include <optional>

namespace DirectionHud {
    // Clockwise degrees from north, on the unannotated, north-up gameplay minimap.
    std::optional<double> CameraHeading(const cv::Mat& minimap);
}
