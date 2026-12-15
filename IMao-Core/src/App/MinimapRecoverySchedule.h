#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <opencv2/core.hpp>

// Localization thread only. Controls when to ask for evidence, never whether
// a position is valid. A retained tracking lock keeps the normal update rate.
class MinimapRecoverySchedule {
public:
    using Clock = std::chrono::steady_clock;
    using Ms = std::chrono::milliseconds;

    void SetContext(std::uint64_t session, std::uint64_t generation, bool acquiring, Clock::time_point now) {
        if (acquiring && active_ && session == session_ && generation == generation_) return;
        if (active_) *this = {};
        if (!acquiring) return;
        active_ = true;
        session_ = session;
        generation_ = generation;
        warmUntil_ = now + Ms(1200);
    }

    void Readout(bool hasCandidates, Clock::time_point now) {
        if (!active_) return;
        blanks_ = hasCandidates ? 0 : (std::min)(blanks_ + 1, 3);
        if (hasCandidates) readableUntil_ = now + Ms(750);
        else if (blanks_ == 3) {
            // During a long load there is no text left to confirm. A later
            // read or a pending visual candidate can still resume fast work.
            warmUntil_ = readableUntil_ = now;
        }
    }

    int CycleMs(int normal, Clock::time_point now, bool confirming) const {
        if (!active_) return normal;
        if (confirming || now < warmUntil_) return (std::min)(normal, 75);
        if (now < readableUntil_) return (std::min)(normal, 110);
        return normal;
    }

    Ms OcrPeriod(Ms normal, Clock::time_point now) const {
        return active_ && (now < warmUntil_ || now < readableUntil_) ? (std::min)(normal, Ms(110)) : normal;
    }

    // A cheap window and a global page have different costs. The caller has
    // already decided which search is permitted, including global priority.
    bool Due(Clock::time_point now, Clock::time_point last, bool readoutWindow, bool confirming,
        const cv::Mat& normalized) const {
        if (last == Clock::time_point{}) return true;
        const auto elapsed = now - last;
        if (!active_) return elapsed >= Ms(150);
        if (readoutWindow) return elapsed >= Ms(75);
        if (elapsed < pagePeriod_) return false;
        if (confirming || elapsed >= Ms(500) || blanks_ < 3 || misses_ < 3) return true;
        // A keypoint count is not an image identity. Only suppress a repeat
        // when every normalized pixel matches the last image-only submission.
        return previous_.empty() || normalized.empty() || normalized.size() != previous_.size() ||
            normalized.type() != previous_.type() || cv::norm(previous_, normalized, cv::NORM_INF) != 0;
    }

    void Submitted(bool bounded, const cv::Mat& normalized) {
        if (!active_) return;
        // PrepareMinimap creates an immutable, independently owned 184x184 image.
        if (bounded) previous_.release();
        else previous_ = normalized;
    }

    void Completed(Ms cost, bool globalMiss) {
        if (!active_) return;
        misses_ = globalMiss ? (std::min)(misses_ + 1, 3) : 0;
        // Measure from submission, not result consumption. Limit sustained
        // expensive work without blocking cheaper checks or image-only progress.
        pagePeriod_ = std::clamp(cost + cost / 2, Ms(215), Ms(525));
    }

private:
    bool active_ = false;
    std::uint64_t session_ = 0, generation_ = 0;
    Clock::time_point warmUntil_{}, readableUntil_{};
    int blanks_ = 0, misses_ = 0;
    Ms pagePeriod_{215};
    cv::Mat previous_;
};
