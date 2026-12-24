#pragma once
#include "../Domain/MapData.h"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

namespace DirectionHud {
constexpr double rad = std::numbers::pi / 180.;
struct Cue {
    double yaw = 0, pitch = 0; // radians relative to the camera and the horizontal plane
    int vertical = 0;          // +1 up, -1 down
    int meters = 0;            // only for a close, well-matched point
    bool verticalOnly = false;
};

inline std::optional<Cue> Resolve(double east, double south, std::optional<double> cameraDegrees,
                                  MarkerElevation target, std::optional<int> playerZ) {
    const double range = std::hypot(east, south);
    if (!std::isfinite(range)) return {};
    Cue cue;
    if (target.Usable() && playerZ) {
        const double dz = target.centimeters / 100. - *playerZ;
        const bool precise = target.match == MarkerElevation::Match::Near;
        // XY association error, item origin, and integer OCR should not look like a floor change.
        if (std::abs(dz) >= (precise ? 5 : 12)) {
            cue.pitch = std::atan2(dz, range);
            if (range <= 90 || std::abs(cue.pitch) >= 12*rad) {
                cue.vertical = dz > 0 ? 1 : -1;
                if (precise && range <= 75) cue.meters = int(std::round(std::abs(dz)));
            }
        }
    }
    if (range < 2.5) {
        if (!cue.vertical) return {};
        cue.verticalOnly = true; // Standing over a cave: no useful horizontal bearing.
    } else {
        if (!cameraDegrees || !std::isfinite(*cameraDegrees)) return {};
        cue.yaw = std::remainder(std::atan2(east, -south) - *cameraDegrees * rad, 2*std::numbers::pi);
    }
    return cue;
}

inline Cue Ease(const Cue& old, Cue current, double seconds) {
    if (seconds < 0 || seconds > .18 || old.verticalOnly != current.verticalOnly) return current;
    const double angle = std::remainder(current.yaw-old.yaw, 2*std::numbers::pi);
    // No full-circle spin through north; catch up quickly on a deliberate camera whip.
    if (std::abs(angle) < 90*rad)
        current.yaw = old.yaw + angle * (1-std::exp(-seconds * (18 + 25*std::abs(angle))));
    if (old.vertical == current.vertical && current.pitch != 0)
        current.pitch = old.pitch + (current.pitch-old.pitch) * (1-std::exp(-seconds*14));
    return current;
}
}
