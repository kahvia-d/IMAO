#pragma once
#include "ImageAnchoredOverlay.h"

// The pixel tracker reports image measurements. The display also owns the
// short hold and the decision about which results may feed input consumers.
class MinimapPlacement {
    using Clock = std::chrono::steady_clock;
public:
    enum class Mode { Hidden, Attached, Held, Projected };
    struct Result {
        Mode mode = Mode::Hidden;
        OverlayScreenTransform motion{};
        bool Visible() const { return mode != Mode::Hidden; }
        bool Attached() const { return mode == Mode::Attached; }
        bool Projected() const { return mode == Mode::Projected; }
        bool Interactive() const { return Attached() || mode == Mode::Held; }
    };

    Result Update(const std::shared_ptr<const OverlayFrame>& frame, const CapturedFrame& capture,
        std::uint64_t visibleSince, Clock::time_point now = Clock::now()) {
        OverlayScreenTransform motion;
        if (!frame || !frame->minimapVisible || frame->mapVisible || frame->frameId < visibleSince ||
            frame->geometryRevision != capture.geometryRevision) {
            Reset();
            return {};
        }
        if (tracker_.Update(frame, capture, motion, now)) {
            lastMotion_ = motion;
            lastAt_ = tracker_.UsedReadoutProjection() ? Clock::time_point{} : now;
            lastFrame_ = frame->frameId;
            lastPosition_ = frame->positionFrameId;
            lastScene_ = frame->playerScene;
            lastGeneration_ = frame->minimapMotion.generation;
            lastGeometry_ = frame->geometryRevision;
            return {Mode::Attached, motion};
        }
        if (!tracker_.LostTerrain() || frame->minimapReadout.active || !frame->focused) {
            lastAt_ = {};
            return {};
        }
        if (ImageAnchoredOverlay::CanProjectVisual(*frame,capture,visibleSince,now)) {
            lastAt_ = {};
            return {Mode::Projected, {}};
        }
        // A measured offset belongs only to its own image, position and UI.
        if (lastAt_ != Clock::time_point{} && now >= lastAt_ &&
            now - lastAt_ <= std::chrono::milliseconds(150) &&
            frame->frameId == lastFrame_ && frame->positionFrameId == lastPosition_ &&
            frame->playerScene == lastScene_ && frame->minimapMotion.generation == lastGeneration_ &&
            frame->geometryRevision == lastGeometry_)
            return {Mode::Held, lastMotion_};
        lastAt_ = {};
        return {};
    }
    void Reset() { tracker_.Reset(); lastAt_ = {}; }
    const ImageAnchoredOverlay& Tracker() const { return tracker_; }
private:
    ImageAnchoredOverlay tracker_{true};
    OverlayScreenTransform lastMotion_{};
    Clock::time_point lastAt_{};
    std::uint64_t lastFrame_ = 0, lastPosition_ = 0, lastGeneration_ = 0, lastGeometry_ = 0;
    int lastScene_ = 0;
};
