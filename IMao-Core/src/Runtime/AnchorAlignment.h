#pragma once
#include <chrono>
#include <cmath>
#include <optional>

namespace DirectionHud {
// Geometry belongs to the camera model, not to the lifetime of a velocity
// estimate. A plain surveyed projection has no HUD quantization correction.
enum class AnchorPivot { Surveyed, Orbit, Powered };

// A single exposure, its last real fan reading and the angle at the
// exposure. Optical propagation never advances the observation clock.
struct AnchorHeading {
    using Time = std::chrono::steady_clock::time_point;
    Time at{}, observed{};
    double angle{};
    bool resolved{}, conflict{};
    // Secondary motion signal for post-projection lead only. Neither a new
    // direction reading nor a substitute for a missing fan.
    std::optional<double> opticalRate{};
    std::optional<double> pitchRate{};
    void ObserveTilt(Time previous, double tilt, int support, double spread) {
        pitchRate.reset();
        const auto dt = std::chrono::duration<double>(at - previous).count();
        if (at == observed && !conflict && previous != Time{} && dt > .008 && dt <= .065 && support >= 12 &&
            spread >= 370 && std::abs(tilt / dt) < 215)
            pitchRate = tilt / dt;
    }
    // Secondary display observation with independent temporal support.
    // This signal cannot make a bearing or a projection eligible.
    std::optional<double> sweepRate{};
    static double Motion(Time previous, Time next, double turn, int support, double spread) {
        const auto dt = std::chrono::duration<double>(next - previous).count();
        if (previous != Time{} && dt > .008 && dt <= .085 && support >= 18 && spread >= 410 &&
            std::abs(turn / dt) <= 255 && std::abs(turn) <= 11)
            return turn / dt;
        return 0.;
    }
    void ObserveSweep(Time previous, double turn, int support, double spread, double prior) {
        sweepRate.reset();
        const double rate = Motion(previous, at, turn, support, spread);
        if (at == observed && !conflict && support >= 35 && spread >= 460 && rate * prior > 0 &&
            std::abs(prior) > 28 && std::abs(rate - prior) < 110)
            sweepRate = rate;
    }
    void ObserveFlow(Time previous, double turn, int support, double spread) {
        opticalRate.reset();
        const auto dt = std::chrono::duration<double>(at - previous).count();
        if (at == observed && !conflict && previous != Time{} && dt > .008 && dt <= .085 && support >= 35 &&
            spread >= 340 && std::abs(turn / dt) < 155)
            opticalRate = turn / dt;
    }
    bool Fresh(Time now) const {
        using namespace std::chrono_literals;
        return observed != Time{} && observed <= at && at <= now &&
               now - at <= 100ms && now - observed <= 270ms;
    }
};
// Give the renderer the newest compatible exposure. At a fork in
// the fan detector, the scene worker can still supply an associated
// bearing. Do not extrapolate past a newer conflicting observation.
inline AnchorHeading ProjectionHeading(AnchorHeading worker, AnchorHeading direct,
                                       AnchorHeading::Time now) {
    const bool live = worker.Fresh(now);
    if (worker.conflict) return live ? worker : AnchorHeading{};
    if (direct.Fresh(now) && direct.at >= worker.at) {
        if (live && std::abs(std::remainder(direct.angle - worker.angle, 360.)) > 14)
            return {};
        return direct;
    }
    if (live) return worker;
    return {};
}

struct AnchorOffset {
    double east{}, south{}, up{}, yaw{};
};

// Only used for rendering. All offsets are relative to a specific OCR fix.
// Never change that fix's coordinates, timestamp, or eligibility.
struct AnchorAlignment {
    using Time = std::chrono::steady_clock::time_point;
    Time sample{}, camera{};
    double east{}, south{}, up{}, yaw{};
    // Integrated optical yaw is relative to one specific compass reading.
    // The overlay can already have a newer compass than the pose worker.
    Time compass{};
    double sinceCompass{};
    AnchorAlignment ForHeading(Time observed) const {
        auto value = *this;
        if (observed == compass && compass != Time{} && compass < camera)
            value.yaw += sinceCompass;
        value.compass = {};
        value.sinceCompass = 0;
        return value;
    }
    bool Applies(Time measured, Time now) const {
        using namespace std::chrono_literals;
        return sample != Time{} && sample == measured && sample <= camera && camera - sample <= 200ms &&
               now >= camera && now - camera < 120ms && std::hypot(east, south) < 9 && std::abs(up) < 6 &&
               std::abs(yaw) < 5;
    }
    AnchorOffset Resolve(AnchorPivot pivot, double x, double y, Time measured, Time now) const {
        AnchorOffset offset{};
        if (pivot != AnchorPivot::Surveyed) {
            // Evaluate the cell centre from the selected OCR sample on every
            // draw. Never inherit the sign from an earlier camera request.
            auto cell = [](double v) {
                return v != 0 && std::trunc(v) == v ? std::copysign(.45, v) : 0.;
            };
            offset = {cell(x), cell(y), pivot == AnchorPivot::Orbit ? -.4 : 0., 0.};
        }
        if (Applies(measured, now) && std::hypot(offset.east + east, offset.south + south) < 9 &&
            std::abs(offset.up + up) < 6)
            return {offset.east + east, offset.south + south, offset.up + up, yaw};
        return offset;
    }
};
} // namespace DirectionHud
