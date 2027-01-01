#pragma once
#include "RoutePlanningModel.h"
#include <cmath>
#include <unordered_set>

namespace AutoRoute {
// ItemDatas names the layered map in floorId and the individual floor in level.
// An empty scope retains the original surface-only bulk selection.
struct BulkScope {
    int kuroStateId = 0;
    std::string mapId, level;

    bool operator==(const BulkScope&) const = default;
    bool Includes(const ItemDatas& item) const {
        if (mapId.empty()) return IsSurfaceTarget(item);
        return item.layer.stateId == kuroStateId && item.layer.floorId == mapId && item.layer.level == level;
    }
};

// Bulk viewport selection follows the map client area, even behind the tools
// window. Direct canvas gestures may only target unobscured points.
struct ViewportCandidates {
    explicit ViewportCandidates(BulkScope scope = {}) : scope(std::move(scope)) {}
    std::vector<ItemDatas> inViewport;
    std::vector<ItemDatas> onCanvas;
    std::vector<Coordinate> canvasPositions;

    void Add(const ItemDatas& item, Coordinate position, double width, double height,
        bool completed, bool coveredByTools) {
        if (completed || !std::isfinite(position.x) || !std::isfinite(position.y) ||
            position.x < 0 || position.y < 0 || position.x > width || position.y > height ||
            !keys.insert(Key(item)).second) return;
        inViewport.push_back(item);
        if (scope.Includes(item) && !coveredByTools) {
            onCanvas.push_back(item);
            canvasPositions.push_back(position);
        }
    }
private:
    BulkScope scope;
    std::unordered_set<std::string> keys;
};
}
