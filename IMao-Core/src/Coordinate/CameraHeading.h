#pragma once
#include <opencv2/core.hpp>
#include <optional>
#include <array>

namespace DirectionHud {
    struct FanReadings {
        struct Peak { double angle{}, score{}; };
        std::array<Peak, 3> peaks{};
        bool unique = false;
    };
    FanReadings CameraFan(const cv::Mat& minimap);

    // Clockwise degrees from north, on the unannotated, north-up gameplay minimap.
    std::optional<double> CameraHeading(const cv::Mat& minimap);
}
