#pragma once
#include <chrono>
#include <cmath>

namespace DirectionHud {
// Only used for rendering. All offsets are relative to a specific OCR fix.
// Never change that fix's coordinates, timestamp, or eligibility.
struct AnchorAlignment {
    using Time = std::chrono::steady_clock::time_point;
    Time sample{}, camera{};
    double east{}, south{}, up{}, yaw{};
    bool Applies(Time measured, Time now) const {
        using namespace std::chrono_literals;
        return sample != Time{} && sample == measured && sample <= camera && camera - sample <= 200ms &&
               now >= camera && now - camera < 120ms && std::hypot(east, south) < 9 && std::abs(up) < 6 &&
               std::abs(yaw) < 5;
    }
};
} // namespace DirectionHud
