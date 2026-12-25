#pragma once
#include "CapturePixels.h"
#include "VisualPitch.h"
#include "../Coordinate/HudLayout.h"
#include <opencv2/imgproc.hpp>
#include <cstdint>

namespace DirectionHud::Vision {
inline bool CanTrackViewport(cv::Size client, std::uint64_t frameRevision, std::uint64_t currentRevision) {
    // Both capture paths supply game coordinates. A browser crop can move
    // without changing size, so dimensions alone cannot validate the frame.
    return frameRevision == currentRevision && !SceneRegion(client).empty();
}

// WGC packs each rectangle independently. A 16:9 scene covers every HUD
// box. On a wider or taller client keep only the extra boxes it misses.
inline auto TrackingRegions(const hud::Layout& layout, bool tracking) {
    const auto hudBoxes = hud::CaptureRegions(layout);
    std::array<cv::Rect, hudBoxes.size()+1> boxes{};
    auto& scene = boxes.back();
    if (tracking) scene = SceneRegion({cvRound(layout.width),cvRound(layout.height)});
    for (size_t i=0; i<hudBoxes.size(); ++i)
        if ((hudBoxes[i] & scene) != hudBoxes[i]) boxes[i] = hudBoxes[i];
    return boxes;
}

inline bool PrepareScene(const CapturePixels& image, cv::Mat& panel, cv::Mat& wide) {
    const auto scene = SceneRegion(image.size());
    const auto pixels = image.DirectView(scene);
    if (pixels.empty()) return false;
    cv::Mat gray;
    cv::cvtColor(pixels,gray,cv::COLOR_BGR2GRAY);
    const auto box = WindowRegion(image.size()) - scene.tl();
    cv::resize(gray(box),panel,{890,384},0,0,cv::INTER_AREA);
    cv::resize(gray,wide,{960,540},0,0,cv::INTER_AREA);
    return true;
}
}
