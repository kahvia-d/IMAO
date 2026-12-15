#pragma once
#include "GlobalVisualLocalizer.h"
#include "../../Runtime/MarkerCatalog.h"

// The same immutable marker catalog used for drawing, independent of filters,
// account and past player positions. Anchors only prioritize terrain searches.
template<class Catalog>
std::vector<VisualMapHint> MinimapBeaconHints(Catalog catalog) {
    std::vector<VisualMapHint> out;
    for (int scene : Scene::sceneIds) {
        if (!Scene::IsRuntimeApproved(scene)) continue;
        const auto points = catalog(scene);
        const auto* plane = Scene::Find(scene);
        if (!points || !plane) continue;
        for (const auto& group : points->groups) {
            if (group.items.nameId != "CS_01" && group.items.nameId != "CS_02") continue;
            for (const auto& point : group.items.itemsDatas) {
                const auto& p = point.itemMapROC;
                out.push_back({scene, {plane->originX + p.x, plane->originY - p.y}});
            }
        }
    }
    return out;
}
