#pragma once
#include "../Coordinate/IdentifyWorldCoordinates/CoordinateTrust.h"
#include <chrono>

// The source determines which clocks and reference images can advance.
// In particular a confirmed terrain resume reacquires the lock, but the
// estimated shift must never become a new absolute image anchor.
struct MinimapFix {
    using Clock = std::chrono::steady_clock;
    enum class Source { Readout, Local, Relative, Global, ResumeTerrain };

    Source source;
    Clock::time_point capturedAt;
    std::uint64_t frame;
    bool matchedTrustedContour = false;

    bool Visual() const { return source != Source::Readout; }
    bool Relative() const { return source == Source::Relative || source == Source::ResumeTerrain; }
    bool Recognition() const { return source == Source::Global || source == Source::ResumeTerrain; }
    bool Independent() const { return source != Source::Relative; }
    bool UpdatesReference() const { return Visual() && !Relative(); }
    bool CanReplace(Clock::time_point lastCapture) const { return Relative() || capturedAt >= lastCapture; }
    const char* Name() const {
        if (Recognition()) return "recognition";
        if (!Visual()) return "readout";
        return Relative() ? "relative" : "tracked";
    }

    struct Jump {
        double distance;
        double limit;
        bool Allowed() const { return distance <= limit; }
    };

    Jump CheckJump(const Coordinate& point, const Coordinate& previous, Clock::time_point confirmedAt) const {
        const double elapsed = std::max(0.001, std::chrono::duration<double>(capturedAt - confirmedAt).count());
        return {std::hypot(point.x - previous.x, point.y - previous.y) / 1.205,
                std::max(120.0, elapsed * CoordinateTrust::kMaximumSpeedUnitsPerSecond)};
    }
};
