#pragma once
#include "../../Runtime/FrameState.h"
#include "../../Runtime/DirectionCue.h"

namespace DirectionHud {
class Indicator {
public:
    void Draw(const OverlayFrame& frame, const CapturedFrame& capture, const OverlayScreenTransform& motion);
private:
    using Clock = std::chrono::steady_clock;
    std::string target;
    std::uint64_t generation = 0, geometry = 0, cameraFrame = 0;
    Clock::time_point cameraAt{}, drawnAt{};
    std::optional<double> heading;
    Cue previous{};
};
}
