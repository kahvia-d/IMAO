// Share the isolated service harness's scene projection without linking the renderer.
#include "RoutePlanningServiceTestHost.h"
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

using Json = nlohmann::json;

static void Check(bool ok, const char* text) {
    if (!ok) throw std::runtime_error(text);
}

static size_t Compare(const std::string& text, int scene) {
    const auto original = Json::parse(text);
    std::istringstream input(text);
    Json labels;
    const int fallback = Scene::Find(scene)->kuroStateId;
    auto catalog = MarkerCatalog::Read(input, scene, fallback, labels);
    Check(labels.size() == original.size() && catalog->groups.size() == original.size(), "category count");
    size_t n = 0;
    for (size_t j=0; j<original.size(); ++j) {
        const auto& source = original[j];
        const auto& group = catalog->groups[j];
        auto meta = source;
        meta.erase("location");
        Check(labels[j] == meta && group.items.nameId == source.at("id").get<std::string>(), "labels and category order");
        const auto pts = source.value("location", Json::array());
        Check(pts.size() == group.items.itemsDatas.size(), "point count");
        for (size_t k=0; k<pts.size(); ++k) {
            const auto& p = pts[k];
            const auto& item = group.items.itemsDatas[k];
            const auto expected = RelativeCoordinates::IdentifyCoordToROC(
                KuroPositionToGameCoordinates(p.at("x").get<double>(),p.at("y").get<double>()),scene);
            const auto metadata = [&](const char* key) {
                if (!p.contains(key) || p.at(key).is_null()) return std::string{};
                return p.at(key).is_string() ? p.at(key).get<std::string>() : p.at(key).dump();
            };
            const int state = p.value("stateId",fallback);
            Check(item.itemMapROC.x == expected.x && item.itemMapROC.y == expected.y &&
                item.itemId == p.at("id").get<std::string>() && item.nameId == group.items.nameId &&
                item.layer.stateId == (state > 0 ? state : fallback) && group.identityStates.at(k) == state &&
                item.layer.countryId == p.value("countryId",0) &&
                item.layer.floorId == metadata("floorId") && item.layer.level == metadata("level"),
                "projected point and identity match the JSON reader");
            const auto found = catalog->byKey.find(PointIdentityKey(item));
            Check(found != catalog->byKey.end() && found->second == &item, "route index shares the immutable point");
            ++n;
        }
    }
    return n;
}

int main(int argc, char** argv) try {
    Compare(R"([{"location":[{"id":"p","x":1,"y":-20,"stateId":0,"level":3,"floorId":null},
        {"id":"p2","x":1.5,"y":2.5,"stateId":905,"floorId":"02","countryId":7,"level":"B2"}],
        "id":"c","name":"chest","extra":{"location":[]}},{"id":"empty"}])",1);
    bool rejected = false;
    try { Compare(R"([{"id":"c","location":[{"id":"p","x":1}]}])",1); }
    catch (const Json::exception&) { rejected = true; }
    Check(rejected,"missing coordinates must fail");
    size_t total = 0, scenes = 0;
    if (argc == 2) {
        for (int scene : Scene::sceneIds) {
            const auto path = std::filesystem::path(argv[1])/("itemsData_"+Scene::SceneIdToName(scene)+".json");
            std::ifstream input(path);
            Check(input.good(),"scene file");
            std::ostringstream text;
            text << input.rdbuf();
            total += Compare(text.str(),scene);
            ++scenes;
        }
        Check(total>0 && scenes==std::size(Scene::sceneIds),"real scene catalog");
    }
    std::cout << "Marker catalog equivalence passed scenes=" << scenes << " points=" << total << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
