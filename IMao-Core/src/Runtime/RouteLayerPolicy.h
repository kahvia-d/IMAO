#pragma once
#include "LayeredMapState.h"
#include "RoutePlanningService.h"

namespace AutoRoute {
inline BulkScope BulkScopeFor(const LayeredMap::Snapshot& state, int scene) {
    if (!state.active || state.uncertain || state.sceneId != scene || state.kuroStateId <= 0 ||
        state.layerId <= 0 || state.floorId.empty()) return {};
    return {state.kuroStateId, std::to_string(state.layerId), state.floorId};
}

// One snapshot per map pass keeps grouping, picking and icon rendering in sync.
// Only the display role gets an exception. Selection and completion use the floor itself.
class RouteMarkerDisplay {
public:
    RouteMarkerDisplay(const LayeredMap::Snapshot& floor, const RoutePlanningView& view,
        const DrawVisibility& visibility, int scene, const std::string& profile, bool minimap)
        : floor(floor) {
        if (!floor.active || floor.uncertain || floor.sceneId != scene || !view.active ||
            view.profileId != profile || view.active->profileId != profile || view.active->sceneId != scene) return;
        // Opening the world map suspends live location while navigation remains requested.
        if (!view.navigating && (minimap || view.navigationStatus != "waitingForLocation")) return;
        RouteDatas identity("", scene);
        identity.profileId = profile;
        identity.routePlanId = view.active->id;
        identity.orderRevision = view.orderRevision;
        if (!visibility.Allows(identity, minimap)) return;
        for (const auto& stop : view.active->stops) {
            auto key = Key(stop);
            if (!view.completed.contains(key) && !view.active->skipped.contains(key))
                remaining.insert(std::move(key));
        }
    }

    LayeredMap::MarkerRole RoleFor(const ItemDatas& item) const {
        const auto role = LayeredMap::RoleFor(item, floor);
        if (role == LayeredMap::MarkerRole::Hidden && remaining.contains(Key(item)))
            return LayeredMap::MarkerRole::Normal;
        return role;
    }
private:
    LayeredMap::Snapshot floor;
    std::unordered_set<std::string> remaining;
};
}
