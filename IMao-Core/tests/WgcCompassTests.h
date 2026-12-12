#pragma once
#include "App/MapUiVisualDetector.h"
#include "Coordinate/HudLayout.h"
#include "WindowsCapture/WindowsGraphicsCapture/WgcFrameDelivery.h"
#include <filesystem>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

inline void TestWgcCompass(void (*check)(bool, const std::string&)) {
    const auto file = std::filesystem::path(IMAO_SOURCE_DIR) / "Tests/MapUi/black-shores-map-1920x1200.png";
    const auto image = cv::imread(file.string());
    check(!image.empty(), "load the 16:10 Black Shores compass fixture");
    if (image.empty()) return;
    cv::Mat full;
    cv::cvtColor(image, full, cv::COLOR_BGR2BGRA);
    const RECT client{0, 0, full.cols, full.rows};
    const auto compass = hud::MapBox(full.size(), hud::kBigMapCompass);
    const auto minimap = hud::MapBox(full.size(), hud::kMinimap);
    // The minimap is staged first but starts farther right. Clearing the gap
    // to its left used to erase the overlapping compass's left edge.
    WgcRoiLayout layout{full.size(), {}};
    cv::Mat staging(minimap.height + compass.height, minimap.width, CV_8UC4);
    unsigned offset = 0;
    for (const auto& crop : {minimap, compass}) {
        full(crop).copyTo(staging(cv::Rect(0, offset, crop.width, crop.height)));
        layout.slots.push_back({static_cast<unsigned>(crop.x), static_cast<unsigned>(crop.y),
            static_cast<unsigned>(crop.width), static_cast<unsigned>(crop.height), offset});
        offset += crop.height;
    }
    cv::Mat packed;
    layout.Pack(staging.data, staging.step, packed);
    WgcFrameDelivery delivery;
    const auto partial = delivery.Read(packed, 1, layout);
    check(cv::norm(partial(compass), full(compass), cv::NORM_INF) == 0,
        "overlapping HUD regions preserve the complete compass pixel for pixel");
    const auto original = MapUiVisualDetector::DetectBigMapCompass(full, client);
    const auto detected = MapUiVisualDetector::DetectBigMapCompass(partial, client);
    check(original.templateVerified && detected.templateVerified && detected.goldPixels == original.goldPixels,
        "16:10 Black Shores compass is recognized in the partial frame just as in the full frame");
}
