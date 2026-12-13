#pragma once
#include <chrono>
#include <string>

namespace LayeredMap {

// The environment and the exact floor can be known with different confidence.
// Only fresh votes authorize a change. A period without a match never votes for
// the surface. The caller separately handles leaving the footprint by position.
class LayerTransition {
public:
    using Clock = std::chrono::steady_clock;
    enum class Phase { Outside, Nearby, Entering, Inside, Switching, Unresolved, Leaving, Surface };
    enum class Action { Wait, ConfirmFloor, ConfirmSurface, ShowAlternatives, Forget };
    struct Observation {
        std::string floor;
        bool eligible = false;
        bool same = false;
        bool active = false;
        bool supported = false;
        bool sharedOrOpen = false;
        int hits = 0, own = 0, runner = 0, surface = 0;
        bool sameBuilding = true;
        bool alignedLead = false, alignedHint = false, alignedEntrance = false;
    };

    Phase State() const { return phase_; }
    int Strength() const { return strength_; }
    const std::string& Pending() const { return target_; }
    const char* Name() const {
        switch (phase_) {
        case Phase::Nearby: return "nearby";
        case Phase::Entering: return "entering";
        case Phase::Inside: return "inside";
        case Phase::Switching: return "switching";
        case Phase::Unresolved: return "unresolved";
        case Phase::Leaving: return "leaving";
        case Phase::Surface: return "surface";
        default: return "outside";
        }
    }
    std::chrono::milliseconds Interval(bool uncertain = false) const {
        using namespace std::chrono_literals;
        if (uncertain) return 180ms;
        switch (phase_) {
        case Phase::Inside: return 500ms;
        case Phase::Surface: return 650ms;
        case Phase::Nearby: return 500ms;
        default: return 180ms;
        }
    }
    Action Observe(const Observation& v, Clock::time_point now) {
        using namespace std::chrono_literals;
        if (now <= last_) return Action::Wait;
        if (now - last_ > 1500ms) {
            ClearVotes();
            unsupportedSince_ = {};
        }
        // A weak but spatially aligned pattern is useful only on the very
        // next capture, and only if it is followed by an independent lead.
        const bool backed = !hint_.empty() && hint_ == v.floor && now-last_ <= 650ms;
        hint_.clear();
        last_ = now;
        if (strength_ && now - first_ > 1500ms) ClearVotes();

        // A ground match on a shared plaza or an open floor cannot refute
        // that floor. In an enclosed area require a positive, distinct lead.
        const bool ground = !v.sharedOrOpen && v.surface >= 5 && v.surface >= 2 * v.own;
        if (ground) {
            unsupportedSince_ = {};
            if (!v.active) {
                ClearVotes();
                phase_ = Phase::Surface;
                return Action::Wait;
            }
            phase_ = Phase::Leaving;
            if (!Accumulate({}, v.surface >= 8, now)) return Action::Wait;
            phase_ = Phase::Surface;
            return Action::ConfirmSurface;
        }

        // Repeated texture in a hall can tie the surface. It may corroborate a
        // later decisive frame, but cannot authorize entry, even after a long wait.
        const bool aligned = v.alignedLead && v.active && v.sameBuilding && !v.sharedOrOpen;
        const bool distinct = aligned || (v.eligible && (v.sharedOrOpen || v.own > v.surface));
        const bool hall = !v.active && !v.sharedOrOpen && v.hits >= 6 && v.hits >= 2*v.runner &&
            v.own >= 2 && v.own >= v.surface;
        // Across an elevator landing a whole series can be below the normal
        // four-hit threshold. Require a known building, no competing ground
        // or held-floor support, and independent three-hit leads on both
        // ends of a purely sparse sequence. Two hits can only corroborate.
        const bool pending = strength_ && target_ == v.floor;
        const bool unanimous = v.hits == 3 && v.own == 3 && v.runner == 0;
        const bool sparse = v.active && v.sameBuilding && !v.same && !v.supported &&
            !v.sharedOrOpen && (pending || unanimous) && v.surface == 0 &&
            v.hits < 4 && v.hits >= 2*v.runner && v.own >= 2;
        if (!distinct && hall) {
            phase_ = Phase::Entering;
            // An aligned doorway can supply the preparatory votes together.
            // Even repeated ties stay below the confirmation threshold.
            const bool coherent = v.eligible && v.alignedEntrance && v.own >= 3;
            // This capture independently supplies both preparatory votes.
            // An older, weaker vote must not shorten their lifetime.
            if (coherent) ClearVotes();
            Accumulate(v.floor, coherent, now, false);
            return Action::Wait;
        }
        if (distinct || sparse) {
            unsupportedSince_ = {};
            if (v.same) {
                ClearVotes();
                phase_ = Phase::Inside;
                return Action::ConfirmFloor;
            }
            phase_ = v.active ? Phase::Switching : Phase::Entering;
            const bool sameBuildingLead = v.active && v.sameBuilding && !v.supported &&
                !v.sharedOrOpen && v.own >= 3 && 2*v.own >= v.hits;
            const bool strong = (v.own >= 5 || sameBuildingLead) && v.hits >= 6 &&
                v.hits >= 2*v.runner && v.own >= 2*v.surface;
            if (aligned && backed) {
                ClearVotes();
                phase_ = Phase::Inside;
                return Action::ConfirmFloor;
            }
            const bool canFinish = distinct || unanimous || !sparseStart_;
            if (!Accumulate(v.floor, strong || aligned, now, canFinish)) {
                // A unanimous three-point cluster may also pass alignment.
                // It is still a sparse opening: a subsequent pair cannot
                // decide the floor, nor can a blank frame lift the filter.
                if (!pending) sparseStart_ = sparse;
                else if (distinct && !sparse) sparseStart_ = false;
                // Spatial agreement speeds confirmation. It does not grant
                // permission to keep an otherwise unsupported filter.
                if (!strong && v.active && !v.supported && v.own >= 4 && v.hits >= 2*v.runner)
                    return Action::ShowAlternatives;
                return Action::Wait;
            }
            phase_ = Phase::Inside;
            return Action::ConfirmFloor;
        }

        if (v.alignedHint && v.active && !v.same && v.sameBuilding && !v.sharedOrOpen) hint_ = v.floor;
        // One exclusive landmark on the pending floor cannot count as a
        // vote. It also need not break an otherwise strong sequence. Keep
        // the original first_ deadline, including across repeated sightings.
        if (pending && strength_ >= 2 && v.active && v.sameBuilding && !v.same && !v.supported &&
            !v.sharedOrOpen && v.hits == 1 && v.own == 1 && !v.runner && !v.surface)
            return Action::Wait;
        // A single weak frame can interrupt a pair of good observations.
        // Conflicting positive evidence always starts a new sequence.
        if (strength_ && ++gaps_ > 1) ClearVotes();
        if (strength_) {
            if (!sparseStart_ && phase_ == Phase::Switching && v.active && !v.supported && !v.sharedOrOpen &&
                now-first_ >= 500ms) return Action::ShowAlternatives;
            return Action::Wait;
        }
        if (!v.active) {
            phase_ = Phase::Nearby;
            return Action::Wait;
        }
        if (v.supported) {
            unsupportedSince_ = {};
            phase_ = Phase::Inside;
            return Action::Wait;
        }
        phase_ = Phase::Unresolved;
        if (unsupportedSince_ == Clock::time_point{}) unsupportedSince_ = now;
        if (now - unsupportedSince_ >= 5s) {
            unsupportedSince_ = {};
            phase_ = Phase::Nearby;
            return Action::Forget;
        }
        return now - unsupportedSince_ >= 1500ms ? Action::ShowAlternatives : Action::Wait;
    }
private:
    Phase phase_ = Phase::Outside;
    Clock::time_point first_{}, last_{}, unsupportedSince_{};
    int strength_ = 0, gaps_ = 0;
    bool sparseStart_ = false;
    std::string target_, hint_;
    void ClearVotes() {
        target_.clear();
        strength_ = gaps_ = 0;
        sparseStart_ = false;
    }
    bool Accumulate(const std::string& floor, bool strong, Clock::time_point now, bool decisive = true) {
        if (!strength_ || target_ != floor) {
            ClearVotes();
            first_ = now;
            target_ = floor;
        }
        gaps_ = 0;
        strength_ += strong ? 2 : 1;
        if (!decisive) {
            if (strength_ > 2) strength_ = 2;
            return false;
        }
        if (strength_ < 3) return false;
        ClearVotes();
        return true;
    }
};

} // namespace LayeredMap
