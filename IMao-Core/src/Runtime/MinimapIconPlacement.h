#pragma once
#include "MarkerLayout.h"

// Render-thread state only. Keep the last *drawn* screen anchors so a slow
// drift accumulates, and move the entire group together when any icon moves.
// Filtering, grouping, proximity actions and the underlying fix stay exact.
class MinimapIconPlacement {
    struct Anchor { std::string key; double x, y; };
    std::vector<Anchor> drawn;
public:
    void Reset() { drawn.clear(); }

    // Physical pixels. Smaller than an antialiasing fringe, but above the
    // thousandths-of-a-pixel noise seen in stationary image tracking.
    static constexpr double tolerancePixels = 1.0 / 16;
    bool Place(std::vector<MarkerLayoutGroup>& groups) {
        bool changed = groups.size() != drawn.size();
        for (std::size_t i = 0; !changed && i < groups.size(); ++i) {
            const auto& p = groups[i].anchor;
            const auto& old = drawn[i];
            const double dx = p.x - old.x, dy = p.y - old.y;
            changed = p.key != old.key || dx * dx + dy * dy > tolerancePixels * tolerancePixels;
        }
        if (changed) {
            drawn.resize(groups.size());
            for (std::size_t i = 0; i < groups.size(); ++i) {
                const auto& p = groups[i].anchor;
                drawn[i] = {p.key, p.x, p.y};
            }
            return true;
        }
        for (std::size_t i = 0; i < groups.size(); ++i) {
            groups[i].anchor.x = drawn[i].x;
            groups[i].anchor.y = drawn[i].y;
        }
        return false;
    }
};
