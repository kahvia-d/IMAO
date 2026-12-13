#pragma once

// Everything a full-screen search does to decide *which map features it compares against*, kept in one
// place so the shipped path and the offline comparison cannot drift apart.
//
// The shipped path copies the selected rows into a de-duplicated candidate set and trains a FLANN index
// over that copy, once per window, caching a few of them. The alternative under evaluation compares
// against the map rows directly - no copy, no index, no cache - and de-duplicates the matched pairs
// instead of the candidates. Both are defined here, and both are driven by the same row selection, so a
// measurement says what the difference in matching actually costs rather than what two separate
// implementations happen to do (2026-10-02).

#include "../Feature/Match/FeatureMatch.h"
#include "../Feature/Match/UniqueFeatureSubset.h"
#include "../Feature/RuntimeFeatureRepository.h"
#include "../Feature/VisualIndex/MapVisualIndex.h"
#include "WorldSearchPrior.h"
#include "ViewportRowSet.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace MapViewportCandidates {

inline int TileScene(const RuntimeFeatureResources& resources, std::size_t index) {
    return index < resources.baseVisualTileCount ? Scene::SceneNameToId("World") :
        resources.visualIndex.tiles[index].sceneId;
}

inline bool IntersectsPrior(const MapVisualTile& tile, const WorldSearchPrior& prior) {
    const double nearestX = std::clamp(prior.centerMapCoordinate.x,
        static_cast<double>(tile.minX), static_cast<double>(tile.maxX));
    const double nearestY = std::clamp(prior.centerMapCoordinate.y,
        static_cast<double>(tile.minY), static_cast<double>(tile.maxY));
    return std::hypot(prior.centerMapCoordinate.x - nearestX,
        prior.centerMapCoordinate.y - nearestY) <= prior.radius;
}

inline std::vector<std::uint32_t> SelectSceneTileIndices(const RuntimeFeatureResources& resources,
    int sceneId, const std::optional<WorldSearchPrior>& prior) {
    // Build the verification set from the visual-index rows rather than
    // merely filtering all map keypoints by X/Y.  This keeps an independent
    // state with overlapping internal coordinates out of a World search, and
    // includes every approved World supplement (such as BlackShores) exactly
    // once.
    if (!resources.visualIndexReady || resources.visualIndex.tiles.empty()) {
        return {};
    }

    std::vector<std::uint32_t> selected;
    for (std::size_t tileIndex = 0; tileIndex < resources.visualIndex.tiles.size(); ++tileIndex) {
        const auto& tile = resources.visualIndex.tiles[tileIndex];
        if (TileScene(resources, tileIndex) != sceneId ||
            (prior.has_value() && prior->valid && !IntersectsPrior(tile, *prior))) {
            continue;
        }
        selected.push_back(static_cast<std::uint32_t>(tileIndex));
    }
    return selected;
}

// The rows the chosen tiles contribute, in map-row order, with rows the runtime has disabled or that
// fall outside the descriptor storage left out. Ascending order is part of the contract: the cached-key
// path relies on the same tile set producing the same sequence.
inline std::vector<std::uint32_t> SelectCandidateRows(const RuntimeFeatureResources& resources,
    const std::vector<std::uint32_t>& tileIndices, const std::function<bool()>& interrupted = {}) {
    if (tileIndices.empty()) return {};
    ViewportRowSet selected(resources.map.imgKeypoints.size());
    for (const auto tileIndex : tileIndices) {
        if (interrupted && interrupted()) throw SearchInterrupted{};
        if (tileIndex >= resources.visualIndex.tiles.size()) continue;
        resources.VisitTileRows(tileIndex, [&](std::uint32_t row) {
            selected.Insert(row);
        });
    }
    std::vector<std::uint32_t> rows;
    selected.VisitOrdered([&](std::uint32_t row) {
        if (resources.FeatureRowEnabled(row)) rows.push_back(row);
    }, [&] {
        if (interrupted && interrupted()) throw SearchInterrupted{};
    });
    return rows;
}

// The shipped path: one owned, de-duplicated copy of those rows. Two rows describing the same physical
// map point collapse here, which is what the geometry fit wants - one vote per point - and it is also
// what makes the copy necessary and what the copy costs.
inline ImageFeatureData SelectSceneCandidates(const RuntimeFeatureResources& resources,
    const std::vector<std::uint32_t>& tileIndices, const std::function<bool()>& interrupted = {}) {
    const auto rows = SelectCandidateRows(resources, tileIndices, interrupted);
    return UniqueFeatureSubset(resources.map, rows, interrupted);
}

inline std::string TileSetKey(std::vector<std::uint32_t> tileIndices) {
    // SelectCandidateRows emits the same ordered, unique rows for every
    // permutation. Binary keys are local to this immutable snapshot.
    if (tileIndices.empty()) return {};
    std::sort(tileIndices.begin(), tileIndices.end());
    const auto end = std::unique(tileIndices.begin(), tileIndices.end());
    return {reinterpret_cast<const char*>(tileIndices.data()),
            static_cast<size_t>(end - tileIndices.begin()) * sizeof(std::uint32_t)};
}

inline std::vector<cv::DMatch> FilterGoodMatches(const std::vector<std::vector<cv::DMatch>>& pairs) {
    std::vector<cv::DMatch> goodMatches;
    for (const auto& pair : pairs) {
        if (pair.size() < 2 || pair[0].distance >= 0.62f * pair[1].distance || pair[0].distance > 0.50f) continue;
        goodMatches.push_back(pair[0]);
    }
    return goodMatches;
}

}   // namespace MapViewportCandidates
