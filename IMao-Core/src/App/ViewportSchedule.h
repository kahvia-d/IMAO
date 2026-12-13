#pragma once
#include "MapViewportPredictor.h"
#include "MapViewportSearchGate.h"
#include "WorldSearchPrior.h"
#include <chrono>
#include <cmath>

// All time, motion and trust inputs belong to one frame. The caller owns
// request/result lifetimes and builds a candidate window only after this gate.
namespace ViewportSchedule {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
inline constexpr auto MaxBridgeAge = std::chrono::milliseconds(1200);
inline std::int64_t Millis(Time time) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count();
}
struct Frame {
    Time now, submitted, motion;
    std::int64_t fixedMs;
    std::chrono::milliseconds dragInterval;
    bool anchored, havePrior, resources;
    double motionScale;
    bool minor = false;
    bool refreshOpening = false;
};
struct Decision {
    bool submit = false, usePrediction = false, usePrior = false, minorDeferred = false;
    bool global() const { return !usePrediction && !usePrior; }
    enum class Event { None, Moving, Limit, Settled } event = Event::None;
    std::int64_t waited = 0;
};
inline Decision Decide(const Frame& frame, const MapViewportPrediction& prediction, Time& deferred) {
    using namespace std::chrono;
    Decision d;
    const auto since = frame.now - frame.submitted;
    // A weak opening preview can still see the fade at the regular
    // 250 ms boundary. Only this one retry waits for the map to settle.
    if (since < milliseconds(frame.refreshOpening ? 300 : 250)) return d;
    const bool stable = frame.anchored && std::abs(frame.motionScale - 1.0) <= 0.12;
    d.usePrediction = stable && frame.resources && prediction.confidence >= 2 &&
        Scene::IsRuntimeApproved(prediction.sceneId);
    d.usePrior = stable && frame.havePrior && !d.usePrediction;
    const bool settled = frame.motion == Time{} ||
        frame.now - frame.motion >= milliseconds(map_viewport_gate::kSettleMs);
    d.submit = true;
    if (!d.global() && prediction.confidence >= 2 && frame.fixedMs > 0) {
        if (Millis(frame.motion) <= frame.fixedMs) d.submit = since >= seconds(10);
        else {
            d.submit = settled || since >= frame.dragInterval;
            // A drag starts with a small displacement too. Keep its normal
            // cadence until the image has actually stopped moving.
            if (settled && frame.minor && d.usePrediction && Millis(frame.now) - frame.fixedMs < 1200) {
                d.submit = false;
                d.minorDeferred = true;
            }
        }
    }
    if (d.global() && !settled) {
        if (deferred == Time{}) {
            deferred = frame.now;
            d.event = Decision::Event::Moving;
        }
        d.waited = duration_cast<milliseconds>(frame.now - deferred).count();
        d.submit = map_viewport_gate::AllowFullScreenSearch(false, d.waited);
        if (d.submit) d.event = Decision::Event::Limit;
    } else if (deferred != Time{}) {
        d.event = Decision::Event::Settled;
        d.waited = duration_cast<milliseconds>(frame.now - deferred).count();
        deferred = {};
    }
    return d;
}
inline constexpr double CenterTolerance = 36.0, ScaleTolerance = 0.15;
inline bool Conflicts(const MapViewportPrediction& a, const MapViewportPrediction& b) {
    if (a.confidence < 2 || a.sceneId == 0) return false;
    if (a.sceneId != b.sceneId || a.captureCorners.size() != 4 || b.captureCorners.size() != 4 ||
        std::hypot(a.centerMapCoordinate.x - b.centerMapCoordinate.x,
                   a.centerMapCoordinate.y - b.centerMapCoordinate.y) > CenterTolerance) return true;
    for (const int i : {1, 3}) {
        const auto span = cv::norm(a.captureCorners[i] - a.captureCorners[0]);
        if (span <= 0 || std::abs(cv::norm(b.captureCorners[i] - b.captureCorners[0]) / span - 1.0)
            > ScaleTolerance) return true;
    }
    return false;
}
inline Coordinate Snap(const Coordinate& pos) {
    const double stride = MapVisualIndex::TileStride;
    return {std::round(pos.x / stride) * stride, std::round(pos.y / stride) * stride};
}
} // namespace ViewportSchedule
