#pragma once
#include "../../Runtime/FrameState.h"
#include "../../Runtime/SpatialAnchor.h"
#include "../../Runtime/AnchorMotion.h"

namespace DirectionHud {
struct AnchorDrawTrace;
class Indicator {
public:
    bool Draw(const OverlayFrame& frame, const CapturedFrame& capture, const OverlayScreenTransform& motion,
              std::optional<CameraView> camera, const std::optional<NavigationHeight::Fix>& player,
              AnchorDrawTrace* trace);
private:
    using Clock = std::chrono::steady_clock;
    std::string target;
    std::uint64_t generation = 0, geometry = 0, cameraFrame = 0;
    Clock::time_point cameraAt{}, drawnAt{};
    std::optional<double> heading;
    Cue previous{};
    std::optional<cv::Point2d> lastAnchor;
    AnchorPositionGuard guard;
    AnchorMotion movement;
    AnchorLead lead;
    AnchorStabilizer horizontal;
    int sceneId=0;
};
}
