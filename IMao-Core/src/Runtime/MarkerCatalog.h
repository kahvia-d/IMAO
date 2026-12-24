#pragma once
#include "../Domain/MapData.h"
#include "../Coordinate/KuroMapCoordinates.h"
#include "../Coordinate/locationCalculator/RelativeCoordinates.h"
#include <istream>
#include <memory>
#include <nlohmann/json.hpp>

// A scene owns its points in display order. Route lookups refer to the same
// immutable items, while selected items remain independent mutable copies.
struct MarkerCatalog {
    using Json = nlohmann::json;
    struct Group {
        ItemsDatas items;
        // The completion ledger uses the original state, even for zero.
        // Rendering and route planning fall back to the scene for such points.
        std::vector<int> identityStates;
    };
    std::vector<Group> groups;
    std::unordered_map<std::string, const ItemDatas*> byKey;

    MarkerCatalog() = default;
    MarkerCatalog(const MarkerCatalog&) = delete;
    MarkerCatalog& operator=(const MarkerCatalog&) = delete;

    using HeightLookup = MarkerElevation (*)(const ItemDatas&, Coordinate, int);
    static std::shared_ptr<const MarkerCatalog> Read(std::istream& input, int scene,
                                                    int identityFallback, Json& labels,
                                                    HeightLookup lookup = nullptr) {
        const auto* descriptor = Scene::Find(scene);
        if (!descriptor) throw std::runtime_error("Unknown marker scene");
        auto result = std::make_shared<MarkerCatalog>();
        // Only one category's location tree needs to exist at a time. Keep
        // category metadata for glyph collection and marker display names.
        auto metadata = Json::parse(input, [&](int depth, Json::parse_event_t event, Json& category) {
            if (depth == 1 && event == Json::parse_event_t::object_end) {
                result->Add(category, scene, descriptor->kuroStateId, identityFallback, lookup);
                category.erase("location");
            }
            return true;
        });
        if (!metadata.is_array() || metadata.size() != result->groups.size())
            throw std::runtime_error("Invalid marker category list");
        for (const auto& group : result->groups)
            for (const auto& item : group.items.itemsDatas)
                result->byKey[PointIdentityKey(item)] = &item;
        labels = std::move(metadata);
        return result;
    }

private:
    static std::string Text(const Json& point, const char* key) {
        const auto it = point.find(key);
        if (it == point.end() || it->is_null()) return {};
        return it->is_string() ? it->get<std::string>() : it->dump();
    }

    void Add(const Json& category, int scene, int sceneState, int identityFallback, HeightLookup lookup) {
        auto& group = groups.emplace_back();
        group.items.nameId = category.value("id", "");
        const auto points = category.find("location");
        if (points == category.end()) return;
        group.items.itemsDatas.reserve(points->size());
        group.identityStates.reserve(points->size());
        for (const auto& point : *points) {
            const auto coordinate = KuroPositionToGameCoordinates(
                point.at("x").get<double>(), point.at("y").get<double>());
            ItemDatas item{point.at("id").get<std::string>(), group.items.nameId, {},
                RelativeCoordinates::IdentifyCoordToROC(coordinate, scene), false};
            item.layer.stateId = point.value("stateId", sceneState);
            if (item.layer.stateId <= 0) item.layer.stateId = sceneState;
            item.layer.countryId = point.value("countryId", 0);
            item.layer.floorId = Text(point, "floorId");
            item.layer.level = Text(point, "level");
            if (lookup && item.layer.stateId == sceneState) {
                const auto gravity = point.find("gravityType");
                item.elevation = lookup(item, coordinate,
                    gravity != point.end() && gravity->is_number_integer() ? gravity->get<int>() : 0);
            }
            group.identityStates.push_back(point.value("stateId", identityFallback));
            group.items.itemsDatas.push_back(std::move(item));
        }
    }
};
