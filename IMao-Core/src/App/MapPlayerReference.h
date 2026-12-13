#pragma once

#include "../Coordinate/HudLayout.h"
#include "../Coordinate/VisualLocalization/MinimapTerrainEvidence.h"

// The viewport centre can be panned independently of the player. Project
// only a unique arrow, using the actual HUD layout, including taller canvases.
inline bool MapPlayerReference(const cv::Mat& snapshot, const std::vector<cv::Point2f>& corners,
                               double scale, cv::Point2f& player, cv::Mat& reference) {
    reference.release();
    if (snapshot.empty() || corners.size() != 4) return false;
    const auto layout = hud::NormalizedCanvas(hud::Layout::For(snapshot.cols, snapshot.rows));
    cv::Mat canvas;
    cv::resize(snapshot, canvas, cv::Size(cvRound(layout.width), cvRound(layout.height)), 0, 0, cv::INTER_AREA);
    const auto area = hud::MapBox(layout, hud::kMapCenterArea);
    const cv::Rect probe(area.x, area.y - 35, area.width, area.height + 90);
    cv::Point2f arrow;
    if (!MinimapTerrainEvidence::PlayerArrow(canvas(probe), arrow)) return false;
    player = corners[0] + (corners[1] - corners[0]) * (arrow.x / area.width) +
        (corners[3] - corners[0]) * ((arrow.y - 35.f) / area.height);
    reference = MinimapTerrainEvidence::ViewportReference(canvas,
        arrow + cv::Point2f(static_cast<float>(probe.x), static_cast<float>(probe.y)),
        cv::norm(corners[1] - corners[0]) / area.width, scale);
    return true;
}
