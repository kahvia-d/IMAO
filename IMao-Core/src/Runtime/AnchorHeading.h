#pragma once
#include "../Coordinate/CameraHeading.h"
#include "AnchorAlignment.h"
#include "VisualPitch.h"
#include <algorithm>

namespace DirectionHud::Vision {
inline FanReadings ReadFan(const cv::Mat& ring) {
    auto fan = CameraFan(ring);
    for (auto& peak : fan.peaks)
        if (peak.score > 0)
            peak.angle = RefineHeading(ring, peak.angle);
    return fan;
}

// Lives on the scene worker. Only a real two-edge measurement can become
// a solver key. Predictions are for display and candidate association only.
class HeadingTracker {
    using Time = AnchorHeading::Time;
    Time last{}, absolute{}, pending{}, rejectedAt{};
    double alternative{}, uncertainty{};
    int consistent{};
    AnchorHeading state{};

    AnchorHeading unavailable(Time at) const {
        // A raw reading rejected at one exposure must not be resurrected
        // by the renderer's cache on the next blank capture.
        AnchorHeading result;
        result.conflict = rejectedAt != Time{} && at - rejectedAt <= std::chrono::milliseconds(180);
        return result;
    }

  public:
    AnchorHeading Update(const FanReadings& fan, Time at, double turn, int support, double spread) {
        using namespace std::chrono_literals;
        if (at <= last) return {};
        const auto dt = at - last;
        last = at;
        const bool tracked = state.at != Time{} && dt <= 110ms && support >= 20 &&
                             spread >= 290 && std::abs(turn) <= 12;
        const double expected = std::fmod(state.angle + (tracked ? turn : 0.) + 360., 360.);
        const auto& first = fan.peaks.front();
        const bool clear = fan.unique && first.score >= 18;
        const double error = std::abs(std::remainder(first.angle - expected, 360.));
        // A straight wall can remain the strongest pair of edges over many
        // frames. Once motion and compass agree, a repeated but incompatible
        // fan is not sufficient evidence of a real turn. Keep a short
        // association history even after the display forecast has expired.
        const bool locked = consistent >= 2 && at - state.observed < 800ms;
        if (clear && locked && !tracked && at - state.observed < 210ms && error > 18) {
            rejectedAt = at;
            state.at = {};
            return unavailable(at);
        }
        if (clear && locked && tracked && error > 6 + .4 * std::abs(turn)) {
            pending = {};
            state.at = at;
            state.angle = expected;
            state.conflict = true;
            rejectedAt = at;
            uncertainty += .2 + .12 * std::abs(turn);
            if (at - state.observed <= 200ms && uncertainty < 1.5) return state;
            return unavailable(at);
        }
        if (clear) {
            // With no coherent flow, allow a fresh pair after a cut.
            if (state.observed != Time{} && at - state.observed < 420ms && error > 14 &&
                !(pending != Time{} && at - pending <= 115ms &&
                  std::abs(std::remainder(first.angle - alternative, 360.)) < 6)) {
                pending = at;
                alternative = first.angle;
                state.at = {};
                consistent = 0;
                rejectedAt = at;
                return unavailable(at);
            }
            consistent = tracked && error <= 6 ? std::min(consistent + 1, 3) : 1;
            pending = {};
            rejectedAt = {};
            absolute = at;
            uncertainty = 0;
            return state = {at, at, first.angle, false};
        }
        pending = {};
        if (!tracked || at - state.observed > 240ms || at - absolute > 1550ms) {
            state.at = {};
            return unavailable(at);
        }
        uncertainty += .13 + .09 * std::abs(turn) + (support < 45 ? .18 : 0.);
        if (uncertainty > 1.8) {
            state.at = {};
            return unavailable(at);
        }
        const FanReadings::Peak* match = nullptr;
        for (const auto& candidate : fan.peaks) {
            if (candidate.score < 18 || candidate.score < first.score * .65 ||
                std::abs(std::remainder(candidate.angle - expected, 360.)) > 2.8 + uncertainty)
                continue;
            if (match) {
                match = nullptr;
                break;
            }
            match = &candidate;
        }
        if (match) {
            consistent = std::min(consistent + 1, 3);
            rejectedAt = {};
            uncertainty = .25;
            return state = {at, at, match->angle, true};
        }
        state.at = at;
        state.angle = expected;
        return state;
    }
};
} // namespace DirectionHud::Vision
