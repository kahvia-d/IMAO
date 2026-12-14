#pragma once
#include "MinimapResumePolicy.h"
#include "../Coordinate/VisualLocalization/GlobalVisualLocalizer.h"

// A map without a player arrow can only name a search plane. Neither the
// viewport centre nor the OCR prior ever becomes a player position here.
class RegionRecovery {
public:
    using Clock = std::chrono::steady_clock;
    void Name(int scene, Clock::time_point at) {
        *this = {};
        scene_ = scene;
        namedAt_ = at;
    }
    void BreakSequence() {
        last_ = {};
        visual_.Reset();
        pending_ = false;
    }
    struct Reading {
        std::uint64_t generation = 0, frame = 0;
        Clock::time_point at{};
        VisualMapHint hint{};
    };

    // Only supply unambiguous raw OCR observations that failed the normal
    // reachability gate without a current lock. Never reuse an OCR sample.
    bool Offer(const Reading& value, Clock::time_point now) {
        using namespace std::chrono_literals;
        const auto& p = value.hint.mapCoordinate;
        if (scene_ <= 0 || scene_ != value.hint.sceneId || !value.generation || !value.frame ||
            value.at < namedAt_ || now < value.at || now - value.at > 500ms || now - namedAt_ > 60s ||
            !std::isfinite(p.x) || !std::isfinite(p.y)) {
            BreakSequence();
            return false;
        }
        if (last_.generation == value.generation && (value.frame <= last_.frame || value.at <= last_.at))
            return false;
        if (value.generation != last_.generation || value.at - last_.at > 750ms ||
            std::hypot(p.x - last_.hint.mapCoordinate.x, p.y - last_.hint.mapCoordinate.y) > 8.0)
            BreakSequence();
        last_ = value;
        pending_ = true;
        return true;
    }
    std::optional<VisualMapHint> Take(std::uint64_t generation, std::uint64_t frame,
        Clock::time_point captured, Clock::time_point now) {
        using namespace std::chrono_literals;
        if (!pending_ || generation != last_.generation || frame < last_.frame ||
            frame <= checkedFrame_ || captured < last_.at || now < captured ||
            now - last_.at > 500ms || now < next_) return {};
        pending_ = false;
        checkedFrame_ = frame;
        next_ = now + 100ms;
        return last_.hint;
    }
    static bool Supported(const VisualLocalizationCandidate& c, const VisualMapHint& h) {
        return c.sceneId == h.sceneId && c.quality != VisualLocalizationQuality::Rejected &&
            c.scaleWithinExpectedRange && c.affineEstimated && c.inlierCount >= 8 && c.inlierRatio >= 0.50 &&
            c.coveredQuadrants >= 3 && c.medianReprojectionError <= 1.5 &&
            std::hypot(c.mapCenter.x - h.mapCoordinate.x, c.mapCenter.y - h.mapCoordinate.y) <= 8.0;
    }
    bool Verify(const VisualLocalizationCandidate& c, Clock::time_point now) {
        using namespace std::chrono_literals;
        if (!checkedFrame_ || checkedFrame_ == observedFrame_ || !last_.frame || pending_) return false;
        observedFrame_ = checkedFrame_;
        if (now < last_.at || now - last_.at > 500ms || !Supported(c, last_.hint)) {
            visual_.Reset();
            next_ = now + 300ms;
            return false;
        }
        return visual_.Observe(last_.generation, checkedFrame_, {scene_, c.mapCenter.x, c.mapCenter.y}, now);
    }
private:
    int scene_ = 0;
    Clock::time_point namedAt_{}, next_{};
    Reading last_{};
    bool pending_ = false;
    std::uint64_t checkedFrame_ = 0, observedFrame_ = 0;
    MinimapVisualConfirmation visual_;
};
