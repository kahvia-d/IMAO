#pragma once
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>

// One OCR observation for drawing only. It never seeds the position lock or route progress.
class NavigationHeight {
public:
    using Clock = std::chrono::steady_clock;
    struct Fix {
        int z;
        Clock::time_point at;
        double x, y;
        bool Fresh(Clock::time_point now) const {
            return now >= at && now - at <= std::chrono::milliseconds(600);
        }
    };

    void Observe(int scene, std::uint64_t generation, std::uint64_t frame, Clock::time_point at,
                 double x, double y, int z, float score) {
        if (scene <= 0 || !frame || !std::isfinite(score) || score < .80f ||
            !std::isfinite(x) || !std::isfinite(y) || z < -5000 || z > 5000) return;
        const bool same = scene == previous.scene && generation == previous.generation;
        if (same && (frame <= previous.frame || at <= previous.fix.at)) return;
        const double dt = std::chrono::duration<double>(at - previous.fix.at).count();
        const bool consistent = same && previous.fix.Fresh(at) &&
            std::hypot(x - previous.fix.x, y - previous.fix.y) <= 5 + 85 * dt &&
            std::abs(z - previous.fix.z) <= 3 + 75 * dt;
        previous = {scene, generation, frame, {z, at, x, y}, consistent};
    }

    std::optional<Fix> Read(int scene, std::uint64_t generation, Clock::time_point now, double x, double y) const {
        if (previous.confirmed && previous.scene == scene && previous.generation == generation &&
            previous.fix.Fresh(now) && std::hypot(x - previous.fix.x, y - previous.fix.y) <= 16) return previous.fix;
        return {};
    }
private:
    struct Sample {
        int scene;
        std::uint64_t generation, frame;
        Fix fix;
        bool confirmed;
    } previous{};
};
