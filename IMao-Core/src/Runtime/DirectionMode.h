#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

namespace DirectionHud {
// Values are shared with the settings page and the configure command.
enum class Mode { Off, Arrow, Anchor, Both, Hybrid };
// A valid route sample keeps acquisition alive even when neither glyph
// was painted. In particular, the first OCR fix cannot draw an anchor yet.
class RouteContinuity {
    using Time=std::chrono::steady_clock::time_point;
    std::string target;
    std::uint64_t generation=0, geometry=0;
    int scene=0;
    Time sampledAt{};
public:
    bool Continues(const std::string& id, std::uint64_t positionGeneration,
                   std::uint64_t revision, int sceneId, Time now) {
        const bool same=target==id && generation==positionGeneration && geometry==revision &&
            scene==sceneId && now>=sampledAt && now-sampledAt<=std::chrono::milliseconds(400);
        if (!same) {
            target=id;
            generation=positionGeneration;
            geometry=revision;
            scene=sceneId;
        }
        sampledAt=now;
        return same;
    }
};

inline std::atomic<Mode> configuredMode{Mode::Off};
inline Mode CurrentMode() { return configuredMode.load(std::memory_order_relaxed); }
inline void SetMode(Mode mode) { configuredMode.store(mode,std::memory_order_relaxed); }
constexpr bool UsesAnchor(Mode mode) {
    return mode==Mode::Anchor || mode==Mode::Both || mode==Mode::Hybrid;
}
constexpr bool ShowArrow(Mode mode, bool anchorVisible) {
    return mode==Mode::Arrow || mode==Mode::Both || (mode==Mode::Hybrid && !anchorVisible);
}
}
