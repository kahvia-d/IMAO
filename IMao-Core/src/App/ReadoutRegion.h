#pragma once
#include "../Coordinate/VisualLocalization/GlobalVisualLocalizer.h"
#include <cmath>

// Map evidence can corroborate a coordinate plane without measuring an accurate
// player center. Only the scene leaves this class. The OCR gates still own XY.
class ReadoutRegion {
public:
    using Clock = std::chrono::steady_clock;
    struct Window { VisualMapHint hint; VisualLocalizationCandidate fit; };
    struct Verdict { int scene = 0; bool confirmed = false; };

    // Callers keep completed windows local to a single captured image.
    static const VisualLocalizationCandidate* FindWindow(const std::vector<Window>& windows, const VisualMapHint& hint) {
        for (const auto& window : windows) {
            const auto& tested = window.hint;
            if (tested.sceneId == hint.sceneId && tested.mapCoordinate.x == hint.mapCoordinate.x &&
                tested.mapCoordinate.y == hint.mapCoordinate.y) return &window.fit;
        }
        return nullptr;
    }

    static bool RawEligible(float score, bool repaired, std::size_t rawCount) {
        return !repaired && rawCount == 1 && std::isfinite(score) && score >= .90f;
    }

    static bool CanMaintain(const VisualLocalizationCandidate& fit) {
        return fit.affineEstimated && fit.scaleWithinExpectedRange &&
            fit.inlierCount >= 8 && fit.coveredQuadrants >= 3 && fit.inlierRatio >= .30 &&
            fit.medianReprojectionError <= 2.5 && std::abs(fit.rotationDegrees) <= 4.;
    }

    static bool CanTakeOver(const VisualLocalizationCandidate& fit) {
        return fit.affineEstimated && fit.scaleWithinExpectedRange &&
            fit.inlierCount >= 12 && fit.coveredQuadrants >= 3 && fit.inlierRatio >= .35 &&
            fit.medianReprojectionError <= 2.0 && std::abs(fit.rotationDegrees) <= 4.;
    }

    // All approved planes must have been tested before any can win. Do not
    // count a timeout or a duplicated plane as a negative on another plane.
    Verdict Observe(std::uint64_t generation, std::uint64_t reading, Clock::time_point at,
            std::uint64_t frame, Clock::time_point captured, Clock::time_point now,
            const std::vector<Window>& windows, std::size_t expected) {
        using namespace std::chrono_literals;
        if (!generation || !reading || frame < reading || at == Clock::time_point{} ||
            captured < at || now < captured || now - at > 500ms || captured - at > 250ms ||
            windows.size() != expected || !expected) return Clear();
        if (last_.generation == generation && (reading <= last_.reading || frame <= last_.frame ||
            at <= last_.at || captured <= last_.captured)) return {};
        const Window* winner = nullptr;
        for (std::size_t i=0; i<windows.size(); ++i) {
            const auto& w = windows[i];
            if (w.hint.sceneId <= 0) return Clear();
            for (std::size_t k=0; k<i; ++k)
                if (windows[k].hint.sceneId == w.hint.sceneId) return Clear();
            const auto& c = w.fit;
            if (c.sceneId != w.hint.sceneId || !c.scaleWithinExpectedRange ||
                c.quality == VisualLocalizationQuality::Rejected ||
                (!c.affineEstimated && !(c.translationDescriptorScore > 0))) continue;
            const auto d = std::hypot(c.mapCenter.x - w.hint.mapCoordinate.x,
                c.mapCenter.y - w.hint.mapCoordinate.y);
            if (!(c.inlierCount >= 6 && c.inlierRatio >= .65 && c.coveredQuadrants >= 1 &&
                c.medianReprojectionError <= 1.2 && d <= 5. && std::abs(c.rotationDegrees) <= 4.) &&
                !(c.SupportsTerrainWindow() && d <= 8.)) continue;
            if (winner) return Clear();
            winner = &w;
        }
        if (!winner) return Clear();
        const auto& hint = winner->hint;
        const auto& p = hint.mapCoordinate;
        const bool spread = winner->fit.coveredQuadrants >= 2;
        const bool confirmed = last_.generation == generation && last_.scene == hint.sceneId &&
            at - last_.at <= 750ms && captured - last_.captured <= 750ms &&
            std::hypot(p.x-last_.center.x, p.y-last_.center.y) <= 8. && (spread || last_.spread);
        last_ = {generation,reading,frame,at,captured,hint.sceneId,p,spread};
        return {hint.sceneId,confirmed};
    }

private:
    struct Evidence {
        std::uint64_t generation=0, reading=0, frame=0;
        Clock::time_point at{}, captured{};
        int scene=0;
        Coordinate center{};
        bool spread=false;
    } last_;
    Verdict Clear() { last_ = {}; return {}; }
};
