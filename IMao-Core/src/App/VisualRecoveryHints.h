#pragma once
#include "../Coordinate/VisualLocalization/GlobalVisualLocalizer.h"
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <algorithm>

// Scheduling evidence only. This policy never accepts or publishes a position.
class VisualRecoveryHints {
public:
    using Clock = std::chrono::steady_clock;
    // Anchor a search revision to the first observation in its neighbourhood.
    // Comparing consecutive readings instead would hide a long slow walk.
    // Only the tile shortlist uses this anchor. OCR publication uses the fresh reading.
    static bool SameSearchArea(const std::vector<VisualMapHint>& anchor,
        const std::vector<VisualMapHint>& next) {
        if (anchor.size() != next.size()) return false;
        for (size_t i = 0; i < anchor.size(); ++i) {
            if (anchor[i].sceneId != next[i].sceneId ||
                !(std::hypot(next[i].mapCoordinate.x - anchor[i].mapCoordinate.x,
                    next[i].mapCoordinate.y - anchor[i].mapCoordinate.y) <= 8.0)) return false;
        }
        return true;
    }
    void SetEpoch(std::uint64_t session, std::uint64_t generation) {
        if (session_ == session && generation_ == generation) return;
        session_ = session;
        generation_ = generation;
        failed_.clear();
        timeouts_.clear();
        globalUntil_ = {};
        retryVersion_ = 0;
        retriedSinceGlobal_ = false;
        active_ = 0;
        scope_.clear();
    }
    bool PreserveGlobal(Clock::time_point now) const { return now < globalUntil_; }
    // A unique, strict window match can fail on the newer live image. Allow
    // just the next scheduled capture to try the same OCR area again. Keep
    // the global fallback armed if the text changes or disappears first.
    bool AllowReadoutRetry(std::uint64_t version, Clock::time_point now) const {
        return retryVersion_ != 0 && version == retryVersion_ && PreserveGlobal(now);
    }
    bool AllowScope(const std::string& scope, Clock::time_point now) const {
        return !scope.empty() && !PreserveGlobal(now) && !failed_.contains(scope);
    }
    void Submitted(std::uint64_t request, std::string scope, bool bounded, bool readoutRetry = false) {
        retryVersion_ = 0;
        if (!bounded) retriedSinceGlobal_ = false;
        if (readoutRetry) {
            retriedSinceGlobal_ = true;
            globalUntil_ = {};
        }
        active_ = request;
        scope_ = std::move(scope);
        bounded_ = bounded;
    }
    void Complete(std::uint64_t request, bool incomplete, bool rejected,
        bool hasCandidate, Clock::time_point now, std::uint64_t failedWindowVersion = 0) {
        if (request != active_ || active_ == 0) return;
        active_ = 0;
        if (!scope_.empty() && rejected && !incomplete) failed_.insert(scope_);
        // A timed-out scope is inconclusive. Give the global search a continuous
        // opportunity before retrying. A global candidate gets its existing
        // two-second independent-frame confirmation window.
        if (!scope_.empty() && incomplete) {
            auto& attempts = timeouts_[scope_];
            attempts = std::min(attempts + 1, 11u);
            globalUntil_ = now + std::chrono::seconds(1u << attempts);
        }
        // A new OCR read can arrive before every search finishes. Protect a
        // continuous global pass even when the rejected hint has been superseded.
        else if (scope_.empty() && bounded_ && (incomplete || rejected)) {
            globalUntil_ = now + std::chrono::milliseconds(1500);
            // A good retry followed by a failed second confirmation must
            // not start another retry/confirmation loop without a global pass.
            if (!retriedSinceGlobal_ && !incomplete && rejected) retryVersion_ = failedWindowVersion;
        }
        else if ((!scope_.empty() && rejected) ||
            (!bounded_ && hasCandidate && !incomplete && !rejected))
            globalUntil_ = now + std::chrono::seconds(2);
        scope_.clear();
    }
private:
    std::uint64_t session_ = 0, generation_ = 0, active_ = 0;
    bool bounded_ = false;
    std::uint64_t retryVersion_ = 0;
    bool retriedSinceGlobal_ = false;
    std::string scope_;
    std::unordered_set<std::string> failed_;
    std::unordered_map<std::string, unsigned> timeouts_;
    Clock::time_point globalUntil_{};
};
