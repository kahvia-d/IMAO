#pragma once
#include "ViewportRowSet.h"
#include <algorithm>
#include <map>
#include <vector>

namespace ViewportRanking {
using Tiles = std::vector<std::uint32_t>;
using Groups = std::map<int, Tiles>;

// A zero scene means the tile was not approved for runtime use. Keep all
// positive competitors, including scenes only considered during the sweep.
template<class SceneFor, class Checkpoint>
Groups Group(const std::vector<double>& scores, SceneFor sceneFor, Checkpoint checkpoint) {
    Groups groups;
    for (std::uint32_t i = 0; i < scores.size(); ++i) {
        if (i % 1024 == 0) checkpoint();
        if (!(scores[i] > 0)) continue;
        const int scene = sceneFor(i);
        if (scene) groups[scene].push_back(i);
    }
    for (auto& [scene, tiles] : groups) {
        checkpoint();
        std::sort(tiles.begin(), tiles.end(), [&](auto a, auto b) {
            if (scores[a] != scores[b]) return scores[a] > scores[b];
            return a < b;
        });
    }
    return groups;
}

// Only tile boundaries matter. Overlapping references spend bytes once,
// and the tile that reaches the target is part of the answer.
struct Prefix {
    std::vector<std::size_t> bytes;
    Tiles Slice(const Tiles& tiles, std::size_t budget, std::size_t cap) const {
        auto end = std::lower_bound(bytes.begin(), bytes.end(), budget);
        auto count = end == bytes.end() ? bytes.size() : std::size_t(end - bytes.begin()) + 1;
        return {tiles.begin(), tiles.begin() + (std::min)(cap, count)};
    }
};

template<class Visit, class Checkpoint>
Prefix CountPrefixes(const Tiles& tiles, ViewportRowSet& scratch, std::size_t cost,
    std::size_t budget, std::size_t cap, Visit visit, Checkpoint checkpoint) {
    scratch.Reset();
    Prefix prefix;
    prefix.bytes.reserve((std::min)(cap, tiles.size()));
    std::size_t bytes = 0, references = 0;
    for (const auto tile : tiles) {
        if (prefix.bytes.size() == cap) break;
        checkpoint();
        visit(tile, [&](std::uint32_t row) {
            if (++references % 1024 == 0) checkpoint();
            if (scratch.Insert(row)) bytes += cost;
        });
        prefix.bytes.push_back(bytes);
        if (bytes >= budget) break;
    }
    return prefix;
}
} // namespace ViewportRanking
