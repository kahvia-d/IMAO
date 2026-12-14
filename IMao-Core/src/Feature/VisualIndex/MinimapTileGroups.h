#pragma once

#include "MapVisualIndex.h"
#include <algorithm>
#include <cstdint>
#include <map>
#include <span>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

// Copies from different packs can cover the same grid cell. Store two
// cell links and one scene index per tile, never its descriptors or a duplicate list of rows.
// This table has exactly the lifetime of the immutable visual index.
class MinimapTileGroups {
public:
    using Ranked = std::vector<std::pair<std::uint32_t, double>>;

    MinimapTileGroups(std::span<const MapVisualTile> tiles, size_t baseCount, int world)
        : links_(tiles.size()) {
        if (tiles.size() >= end) throw std::length_error("too many visual tiles");
        std::map<std::tuple<int, int, int>, std::uint32_t> tails;
        for (std::uint32_t i = 0; i < tiles.size(); ++i) {
            const auto& tile = tiles[i];
            const int scene = i < baseCount ? world : tile.sceneId;
            byScene_[scene].push_back(i);
            const auto key = std::tuple{scene, tile.gridY, tile.gridX};
            auto [entry, first] = tails.try_emplace(key, i);
            if (first) {
                links_[i].head = i;
            } else {
                auto& last = entry->second;
                links_[i].head = links_[last].head;
                links_[last].next = i;
                last = i;
            }
        }
    }

    // Local tracking and OCR windows need all original copies in file order.
    std::span<const std::uint32_t> InScene(int scene) const {
        const auto it = byScene_.find(scene);
        if (it == byScene_.end()) return {};
        return it->second;
    }

    template<class Visit>
    void Copies(std::uint32_t tile, Visit visit) const {
        for (auto i = links_.at(tile).head; i != end; i = links_[i].next) visit(i);
    }

    template<class Include>
    Ranked Rank(std::span<const double> scores, Include include) const {
        if (scores.size() != links_.size()) throw std::invalid_argument("tile score count mismatch");
        Ranked result;
        result.reserve(scores.size());
        for (std::uint32_t head = 0; head < links_.size(); ++head) {
            if (links_[head].head != head) continue;
            std::uint32_t representative = end;
            double score = 0;
            Copies(head, [&](std::uint32_t i) {
                if (!include(i)) return;
                // Even a zero-score copy can represent the cell. OCR filters
                // apply per copy, so the representative need not be the head.
                if (representative == end) representative = i;
                score = (std::max)(score, scores[i]);
            });
            if (score > 0) result.emplace_back(representative, score);
        }
        std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
            if (a.second != b.second) return a.second > b.second;
            return a.first < b.first;
        });
        return result;
    }

private:
    static constexpr std::uint32_t end = UINT32_MAX;
    struct Link { std::uint32_t head = end, next = end; };
    std::vector<Link> links_;
    std::map<int, std::vector<std::uint32_t>> byScene_;
};
