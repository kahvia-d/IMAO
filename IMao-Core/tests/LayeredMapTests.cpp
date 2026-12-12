// Pins the marker-role mapping, which is easy to get backwards: a point's `floorId` names
// the layered map ("1" = 叩天关) while its `level` names the floor inside it ("-2/1"), and
// `layer::stateId` is the Kuro state (8) rather than the runtime scene id (1). Two earlier
// revisions mixed those up and silently drew every marker as if no floor were known.

#include "Runtime/LayeredMapState.h"
#include "Runtime/NearbySelection.h"
#include "Feature/Processing/FeatureBinaryCodec.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <future>
#include <atomic>

namespace {

using LayeredMap::MarkerRole;

void Require(bool result, const char* reason) {
    if (!result) throw std::runtime_error(reason);
}

ItemDatas Marker(int kuroStateId, const std::string& mapId, const std::string& level) {
    ItemDatas item;
    item.itemId = "test";
    item.nameId = "test";
    item.layer.stateId = kuroStateId;
    item.layer.floorId = mapId;
    item.layer.level = level;
    return item;
}

// The grid packing the floors below share: one bit per cell, four cells per hex nibble.
std::string PackGrid(const std::vector<int>& source) {
    std::string hex;
    for (std::size_t i = 0; i < source.size(); i += 4) {
        hex += "0123456789abcdef"[source[i] | (source[i + 1] << 1) | (source[i + 2] << 2) |
            (source[i + 3] << 3)];
    }
    return hex;
}

// A floor whose occupancy covers tile (3,0) completely, so a position in it is "inside the
// footprint" whatever the vote says about the floor.
void CoverTile(LayeredFloors::FloorEntry& floor) {
    const int grid = 64;
    const int bits = grid * grid;
    std::vector<int> occupancy(bits, 1), shared(bits, 0);
    LayeredFloors::FloorTile tile;
    tile.x = 3;
    tile.y = 0;
    tile.occupancy = PackGrid(occupancy);
    tile.shared = PackGrid(shared);
    floor.tiles.push_back(std::move(tile));
}

// A single-tile floor whose occupancy covers the whole tile and whose left half is marked as
// ground the layered map copied from the surface. Used to pin SharedFraction: the left half must
// read as shared and the right half as the layer's own art.
LayeredFloors::FloorEntry SharedGroundFloor() {
    LayeredFloors::FloorEntry floor;
    floor.layerId = 15;
    floor.floorId = "-1/15";
    floor.floorName = "贵金属与艺术品藏区1楼";
    floor.level = -1;
    const int grid = 64;
    const int bits = grid * grid;
    std::vector<int> occupancy(bits, 1), shared(bits, 0);
    for (int y = 0; y < grid; ++y) {
        for (int x = 0; x < grid / 2; ++x) shared[y * grid + x] = 1;
    }
    LayeredFloors::FloorTile tile;
    tile.x = 3;
    tile.y = 0;
    tile.occupancy = PackGrid(occupancy);
    tile.shared = PackGrid(shared);
    floor.tiles.push_back(std::move(tile));
    return floor;
}

// One floor of an open layered map ("开放分层地图"): above ground, no defined entrance, its ground
// floor IS the surface. 星炬学院 is the only one in the game today, and it is what makes standing
// there stop hiding the collectibles that carry no floor of their own (2026-09-27). See
// Docs/LayeredMapOpenness_20260927.md.
LayeredFloors::FloorEntry OpenFloor(const std::string& floorId, int layerId,
    const std::string& floorName, int level, int heightRank) {
    LayeredFloors::FloorEntry floor;
    floor.layerId = layerId;
    floor.floorId = floorId;
    floor.floorName = floorName;
    floor.level = level;
    floor.heightRank = heightRank;
    floor.openToSurface = true;
    return floor;
}

LayeredMap::Snapshot State(int layerId, const std::string& floorId, int level) {
    LayeredMap::Snapshot snapshot;
    snapshot.active = true;
    snapshot.sceneId = 1;      // World
    snapshot.kuroStateId = 8;  // ... and the Kuro state World markers carry
    snapshot.layerId = layerId;
    snapshot.floorId = floorId;
    snapshot.level = level;
    return snapshot;
}

LayeredMap::Snapshot SharedState(int layerId, const std::string& floorId, int level) {
    auto snapshot = State(layerId, floorId, level);
    snapshot.sharedGround = true;
    snapshot.heightDirection = -1; // 下层金库's 1楼 sits at the bottom, its 4楼 on top
    return snapshot;
}

// A one-hot descriptor set: two distinct rows are sqrt(2) apart, a row and its copy are 0 apart, so a
// floor built from copies of query rows matches exactly those rows under Classify's ratio test and
// nothing else. That makes the vote counts below exact rather than approximate.
cv::Mat OneHotDescriptors(int rows) {
    cv::Mat descriptors = cv::Mat::zeros(rows, 128, CV_32FC1);
    for (int row = 0; row < rows; ++row) descriptors.at<float>(row, row) = 1.0f;
    return descriptors;
}

// The query those floors are voted against.
ImageFeatureData QueryWithDescriptors(int rows) {
    ImageFeatureData query;
    query.imgDescriptors = OneHotDescriptors(rows);
    for (int row = 0; row < rows; ++row) query.imgKeypoints.emplace_back(0.0f, 0.0f, 1.0f);
    return query;
}

// A frame no floor was built from: the surface's own drawing over a cave, where the vote is a flat
// scatter that names nothing. Rows 100/101 are outside every basis the floors below use.
ImageFeatureData UnrelatedQuery() {
    ImageFeatureData query;
    query.imgDescriptors = cv::Mat::zeros(2, 128, CV_32FC1);
    for (int row = 0; row < 2; ++row) {
        query.imgDescriptors.at<float>(row, 100 + row) = 1.0f;
        query.imgKeypoints.emplace_back(0.0f, 0.0f, 1.0f);
    }
    return query;
}

// A floor whose descriptor set is those rows of the 10-row query, with `own` marking which of them
// came from the layer's own art. `own` may be left empty (an index built before the grid existed) or
// deliberately the wrong length (a mask that no longer lines up) - Classify has to cope with both.
LayeredFloors::FloorEntry ClassifierFloor(const std::string& floorId, int layerId,
    const std::vector<int>& copiesOf, const std::vector<std::uint8_t>& own) {
    LayeredFloors::FloorEntry floor;
    floor.layerId = layerId;
    floor.floorId = floorId;
    floor.floorName = floorId;
    const cv::Mat query = OneHotDescriptors(10);
    cv::Mat descriptors(static_cast<int>(copiesOf.size()), 128, CV_32FC1);
    for (std::size_t row = 0; row < copiesOf.size(); ++row) {
        query.row(copiesOf[row]).copyTo(descriptors.row(static_cast<int>(row)));
        floor.features.imgKeypoints.emplace_back(0.0f, 0.0f, 1.0f);
    }
    floor.features.imgDescriptors = descriptors;
    floor.ownArt = own;
    return floor;
}

} // namespace

int main() {
    try {
    // Hold a real background classification before it starts: the caller must remain
    // responsive, reject backlog, and discard results across UI generations/index swaps.
    {
        LayeredMap::Reset();
        LayeredFloors::FloorEntry floor;
        floor.floorId = "-1/1";
        LayeredMap::SetEntriesForTest(1, {floor}, {});
        ImageFeatureData feature;
        feature.imgDescriptors = cv::Mat::zeros(2, 64, CV_32F);
        std::promise<void> entered, release;
        auto released = release.get_future().share();
        LayeredMap::SetBeforeAsyncClassifyForTest([&] { entered.set_value(); released.wait(); });
        Require(LayeredMap::QueueMinimap(feature, 1, 1, 1, 0, 0), "async classifier accepts first capture");
        const bool started = entered.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        const bool blockedQueue = !LayeredMap::QueueMinimap(feature, 1, 1, 1, 0, 0);
        const bool pollEmpty = !LayeredMap::ConsumeMinimap(1, 0, 0, 1, 1);
        LayeredMap::CancelPending();
        release.set_value();
        Require(started && blockedQueue && pollEmpty, "classification must not block consumers or queue stale frames");
        LayeredMap::WaitAsyncForTest();
        Require(!LayeredMap::ConsumeMinimap(1, 0, 0, 1, 1), "cancelled classification cannot publish");
        LayeredMap::SetBeforeAsyncClassifyForTest({});
        Require(LayeredMap::QueueMinimap(feature, 1, 1, 1, 0, 0), "new work accepted after cancellation");
        LayeredMap::WaitAsyncForTest();
        Require(!LayeredMap::ConsumeMinimap(1, 0, 0, 1, 2), "old UI generation is rejected");
        LayeredMap::CancelPending();
        Require(LayeredMap::QueueMinimap(feature, 1, 1, 2, 0, 0), "new generation can classify");
        LayeredMap::WaitAsyncForTest();
        Require(!LayeredMap::ConsumeMinimap(2, 0, 0, 1, 2), "old scene is rejected");
        LayeredMap::CancelPending();
        Require(LayeredMap::QueueMinimap(feature, 1, 1, 2, 0, 0), "index snapshot test submits");
        LayeredMap::SetEntriesForTest(1, {floor}, {});
        LayeredMap::WaitAsyncForTest();
        Require(!LayeredMap::ConsumeMinimap(1, 0, 0, 1, 2), "old index cannot publish after replacement");
        LayeredMap::CancelPending();
        Require(LayeredMap::QueueMinimap(feature, 1, 1, 2, 0, 0), "current context submits");
        LayeredMap::WaitAsyncForTest();
        Require(LayeredMap::ConsumeMinimap(1, 0, 0, 1, 2), "current context result is consumed");
        Require(!LayeredMap::ConsumeMinimap(1, 0, 0, 1, 2), "same result cannot be consumed twice");
        LayeredMap::Reset();
    }
    {
        auto first = ClassifierFloor("-3/44", 44, {0,1,2,3,4,5,6,7,8,9}, {1,1,1,1,1,1,1,1,1,1});
        auto second = ClassifierFloor("-4/44", 44, {0,1,2,3,4,5,6,7,8,9}, {1,1,1,1,1,1,1,1,1,1});
        CoverTile(first); CoverTile(second);
        LayeredFloors::Transform transform;
        const double x = 2.5 * transform.virtualMapSize * transform.scale + transform.originX;
        const double y = 0.5 * transform.virtualMapSize * transform.scale + transform.originY;
        Require(!LayeredFloors::Contains(first, transform, 0, 0) && LayeredFloors::Contains(first, transform, x, y), "fixture crosses floor boundary");
        LayeredMap::SetEntriesForTest(1, {first, second}, transform);
        Require(LayeredMap::QueueMinimap(QueryWithDescriptors(10), 1, 1, 1, 0, 0), "near tie submitted outside footprints");
        LayeredMap::WaitAsyncForTest();
        Require(!LayeredMap::ConsumeMinimap(1, x, y, 1, 1), "old outside image cannot become a local tie after entering overlap");
        Require(!LayeredMap::Read().active, "cross-boundary result cannot activate a floor");
        LayeredMap::CancelPending();
        Require(LayeredMap::QueueMinimap(QueryWithDescriptors(10), 1, 1, 1, x, y), "inside near tie submits");
        LayeredMap::WaitAsyncForTest();
        Require(LayeredMap::ConsumeMinimap(1, x + 0.001, y, 1, 1), "normal movement within same footprints does not starve classification");
        for (int vote = 0; vote < 2; ++vote) {
            LayeredMap::CancelPending();
            Require(LayeredMap::QueueMinimap(QueryWithDescriptors(10), 1, 1, 1, x, y), "next valid tie submits");
            LayeredMap::WaitAsyncForTest();
            Require(LayeredMap::ConsumeMinimap(1, x, y, 1, 1), "next valid tie consumed");
        }
        Require(LayeredMap::Read().active, "three valid 10:10 local ties still adopt a floor");
        Require(LayeredMap::NeedsMinimapClassification(1, 0, 0), "已激活楼层时即使在轮廓外也必须继续分类以便退出");
        LayeredMap::Reset();
        LayeredMap::SetEntriesForTest(1, {first, second}, transform);
        Require(!LayeredMap::NeedsMinimapClassification(1, 0, 0), "已知场景且不在任何分层轮廓内时应跳过暴力匹配");
        Require(LayeredMap::NeedsMinimapClassification(1, x, y), "进入分层轮廓内时应立即启用楼层分类");
        Require(LayeredMap::NeedsMinimapClassification(0, 0, 0), "冷启动未知场景时必须保留楼层分类");
        const auto query = QueryWithDescriptors(10);
        Require(!LayeredMap::QueueMinimapIfNeeded(query, 1, 1, 2, 0, 0),
            "coverage gate skips empty known-scene ground without consuming the time slot");
        Require(LayeredMap::QueueMinimapIfNeeded(query, 1, 1, 2, x, y),
            "covered ground can still submit immediately");
        LayeredMap::WaitAsyncForTest();
        Require(LayeredMap::ConsumeMinimap(1, x, y, 1, 2), "covered vote consumed");
        LayeredMap::CancelPending();
        Require(LayeredMap::QueueMinimapIfNeeded(query, 0, 1, 2, 0, 0),
            "a cold start still runs outside known footprints");
        LayeredMap::WaitAsyncForTest();
        LayeredMap::Reset();
    }
    {
        const auto query = QueryWithDescriptors(16);
        std::vector<LayeredFloors::FloorEntry> encoded, decoded;
        for (int rows : {9, 4, 12, 3, 7}) {
            auto& floor = encoded.emplace_back();
            floor.floorId = std::to_string(rows);
            floor.layerId = rows;
            floor.ownArt.resize(rows);
            for (int row = 0; row < rows; ++row) floor.ownArt[row] = row % 2;
            auto& data = floor.features;
            data.imgDescriptors = OneHotDescriptors(rows);
            if (rows != 3) {
                data.imgDescriptors.convertTo(data.imgDescriptors, CV_8U, 8, 2);
                data.descriptorEncoding = {{rows / 2, 0.125f, -2}, {rows, 0.125f, -2}};
            }
            auto& reference = decoded.emplace_back(floor);
            reference.features.imgDescriptors = data.FloatDescriptors();
            reference.features.descriptorEncoding.clear();
        }
        const auto classify = [&](const auto& source) {
            std::vector<const LayeredFloors::FloorEntry*> floors;
            for (const auto& floor : source) floors.push_back(&floor);
            return LayeredFloors::Classify(query, floors, 4, 1.2);
        };
        const auto actual = classify(encoded), reference = classify(decoded);
        Require(actual.identified && actual.floorId == "12" && actual.votes.size() == encoded.size(),
            "classification preserves the winner across mixed sizes and formats");
        for (size_t i = 0; i < actual.votes.size(); ++i) {
            const auto& a = actual.votes[i];
            const auto& b = reference.votes.at(i);
            Require(a.sourceIndex == b.sourceIndex && a.matches == a.layerId &&
                a.matches == b.matches && a.ownMatches == b.ownMatches && a.ownMatches == a.layerId/2,
                "every reused descriptor range preserves exact votes and own-art flags");
        }
    }
        // No floor known: nothing changes, layered markers keep their badge.
        LayeredMap::SetForTest({});
        Require(LayeredMap::RoleFor(Marker(8, "1", "-1/1")) == MarkerRole::Normal,
            "an unknown floor must not hide anything");
        Require(LayeredMap::RoleFor(Marker(8, "", "")) == MarkerRole::Normal,
            "an unknown floor must leave surface markers alone");

        // Standing on 叩天关·中层: layered map 1, floor "-2/1".
        LayeredMap::SetForTest(State(1, "-2/1", -2));
        Require(LayeredMap::RoleFor(Marker(8, "", "")) == MarkerRole::Hidden,
            "a surface collectible must hide while inside a layer");
        Require(LayeredMap::RoleFor(Marker(8, "1", "-2/1")) == MarkerRole::Current,
            "the floor the player is on is current");
        Require(LayeredMap::RoleFor(Marker(8, "1", "-1/1")) == MarkerRole::Above,
            "floor -1 sits above floor -2");
        Require(LayeredMap::RoleFor(Marker(8, "1", "-3/1")) == MarkerRole::Below,
            "floor -3 sits below floor -2");
        Require(LayeredMap::RoleFor(Marker(8, "2", "-3/2")) == MarkerRole::Hidden,
            "a different layered map sharing the tile is not above or below");
        Require(LayeredMap::RoleFor(Marker(8, "1", "-1000000/1")) == MarkerRole::Hidden,
            "an entrance marker sits on the surface");
        Require(LayeredMap::RoleFor(Marker(8, "1", "0")) == MarkerRole::Hidden,
            "a point with no floor sits on the surface");
        Require(LayeredMap::RoleFor(Marker(900, "1", "-1/1")) == MarkerRole::Normal,
            "a marker from another Kuro state is not this state's business");

        // Leaving the layer restores the plain display.
        LayeredMap::SetForTest({});
        Require(LayeredMap::RoleFor(Marker(8, "1", "-1/1")) == MarkerRole::Normal,
            "clearing the floor must restore the badge behaviour");

        // The nearby hotkeys act on what the player can see. While standing in a layered map the
        // surface markers are hidden, so a key press must not complete one of them - and it must
        // not complete a chest from another floor either, which the player cannot have reached:
        // standing on 1楼 may not tick off the chest on 4楼.
        {
            LayeredMap::Snapshot state;
            state.active = true;
            state.kuroStateId = 902;     // 下层金库
            state.layerId = 15;          // 贵金属与艺术品藏区
            state.floorId = "-1/15";     // 1楼
            state.level = -1;
            state.heightDirection = -1;  // 1楼 at the bottom, 4楼 on top
            LayeredMap::SetForTest(state);

            const auto candidate = [](const std::string& mapId, const std::string& floorId, double pixels) {
                NearbySelection::Candidate item;
                item.item.layer.stateId = 902;
                item.item.layer.floorId = mapId;
                item.item.layer.level = floorId;
                item.item.itemId = mapId + floorId;
                item.distance = pixels;
                item.screenDistance = pixels;
                return item;
            };
            const auto here = candidate("15", "-1/15", 5);
            const auto topFloor = candidate("15", "-4/15", 5);
            const auto surface = candidate("", "", 1);
            const auto elsewhere = candidate("16", "-1/16", 5);

            Require(NearbySelection::Includes(here, NearbySelection::Intent::Complete),
                "the floor the player stands on must stay completable");
            Require(!NearbySelection::Includes(topFloor, NearbySelection::Intent::Complete),
                "another floor's chest must not be completable by the key");
            Require(NearbySelection::Includes(topFloor, NearbySelection::Intent::Guide),
                "reading another floor's guide is still allowed");
            Require(!NearbySelection::Includes(surface, NearbySelection::Intent::Complete),
                "a hidden surface marker must not be completable by the key");
            Require(!NearbySelection::Includes(surface, NearbySelection::Intent::Guide),
                "a hidden surface marker must not be reachable by the key at all");
            Require(!NearbySelection::Includes(elsewhere, NearbySelection::Intent::Guide),
                "another layered map's marker is hidden too");

            // Out in the open nothing is hidden, so the same marker is completable again.
            LayeredMap::SetForTest({});
            Require(NearbySelection::Includes(surface, NearbySelection::Intent::Complete),
                "leaving the layer must restore surface completion");

            // On shared ground the surface marker is a candidate again, because the marker role
            // itself is what decides this - see the role test below.
            LayeredMap::SetForTest(SharedState(15, "-1/15", -1));
            Require(NearbySelection::Includes(surface, NearbySelection::Intent::Complete),
                "a surface marker on shared ground must be completable by the key");
            Require(NearbySelection::Includes(here, NearbySelection::Intent::Complete),
                "the floor's own marker stays completable on shared ground");
        }

        // Ground a layered map copied from the surface reads as shared, and ground it drew itself
        // does not. The runtime uses this to show the surface's own markers again where the layer
        // only drew the surface's art as its ground, instead of hiding one set of markers or the
        // other: 下层金库's plaza carries the surface's markers while the vault's own markers sit
        // a few units inside the door.
        {
            using LayeredFloors::SharedFraction;
            LayeredFloors::Transform transform;   // the World defaults are enough for the geometry
            const auto floor = SharedGroundFloor();
            // Tile (3,0) pixel -> map coordinate: the inverse of the mapping the index stores.
            const auto mapPointOf = [&](double pixelX, double pixelY) {
                const double gameX = (3.0 * transform.tileSize + pixelX - transform.tileSize) *
                    transform.virtualMapSize / transform.tileSize;
                const double gameY = pixelY * transform.virtualMapSize / transform.tileSize;
                return std::pair<double, double>{ gameX * transform.scale + transform.originX,
                    gameY * transform.scale + transform.originY };
            };
            const auto left = mapPointOf(256.0, 512.0);    // shared half
            const auto right = mapPointOf(768.0, 512.0);   // the layer's own art
            Require(SharedFraction(floor, transform, left.first, left.second, 0) == 1.0,
                "copied ground must read as fully shared");
            Require(SharedFraction(floor, transform, right.first, right.second, 0) == 0.0,
                "the layer's own art must not read as shared");
            // A tile outside the one the floor covers says nothing, rather than claiming shared.
            const auto elsewhere = mapPointOf(256.0, 512.0 + 2048.0);
            Require(SharedFraction(floor, transform, elsewhere.first, elsewhere.second, 0) == 0.0,
                "a coordinate outside the covered tile must not report shared ground");

            // Only the floor next to the surface can share the surface's ground. 拉海's 星炬学院
            // floors are drawn from the surface drawing (51-84% of their pixels are the surface's
            // own), and their own markers stand on that art - but only the ground floor is at
            // ground level: 广场区 is the lowest floor and 运载区 the highest.
            auto floorAt = floor;
            floorAt.level = -1;
            Require(LayeredFloors::AdjacentToSurface(floorAt),
                "the floor next to the surface may share its ground");
            floorAt.level = -2;
            Require(!LayeredFloors::AdjacentToSurface(floorAt),
                "a floor above or below the surface must not use the comparison");
            floorAt.level = -4;
            Require(!LayeredFloors::AdjacentToSurface(floorAt),
                "so must a floor deeper in the building");

            // Both halves of the shared-ground test, and they are both needed. 下层金库's plaza is
            // the floor next to the surface and only 27-32% the surface's pixels, so it shares;
            // 星炬学院's 广场区 is ALSO the floor next to the surface (level -1) but its art is 73%
            // the surface's drawing, and a player standing there is inside the academy - the field
            // log has the surface markers coming back there, which is what the player reported.
            auto plaza = floor;
            plaza.level = -1;
            plaza.copiedFraction = 0.32;   // measured on 声骸藏区1楼 / 贵金属与艺术品藏区1楼
            Require(LayeredFloors::SharesSurfaceGround(plaza),
                "the vault's plaza shares the surface's ground");
            auto academy = floor;
            academy.level = -1;
            academy.copiedFraction = 0.73;   // measured on 星炬学院·广场区
            Require(LayeredFloors::ArtIsSurfaceCopy(academy),
                "a floor drawn from the surface drawing is recognised as such");
            Require(!LayeredFloors::SharesSurfaceGround(academy),
                "the academy's plaza is the layer's own ground, not the surface's");
            academy.copiedFraction = 0.16;   // measured on 联坠长廊·基座段
            Require(LayeredFloors::SharesSurfaceGround(academy),
                "a floor that only adopts a piece of the surface keeps the comparison");

            // Inside the art and on its rim are different answers to "is the player in this cave".
            // Contains keeps a cell of slack so it is true a step outside the mouth; the rim test
            // is what stops the position alone from holding a floor the player has walked out of.
            // The fixture's occupancy covers its whole tile, so the tile's edge is the art's edge.
            const auto cellCentre = [&](double pixelX, double pixelY) {
                const double gameX = (3.0 * transform.tileSize + pixelX - transform.tileSize) *
                    transform.virtualMapSize / transform.tileSize;
                const double gameY = pixelY * transform.virtualMapSize / transform.tileSize;
                return std::pair<double, double>{ gameX * transform.scale + transform.originX,
                    gameY * transform.scale + transform.originY };
            };
            auto rimFloor = SharedGroundFloor();
            const auto deep = cellCentre(512.0, 512.0);      // middle of the tile
            const auto rim = cellCentre(8.0, 512.0);         // first cell column: art on one side only
            Require(LayeredFloors::InsideWithMargin(rimFloor, transform, deep.first, deep.second, 1),
                "a coordinate in the middle of the art is solidly inside it");
            Require(!LayeredFloors::InsideWithMargin(rimFloor, transform, rim.first, rim.second, 1),
                "a coordinate on the rim of the art is not solidly inside it");
            Require(LayeredFloors::Contains(rimFloor, transform, rim.first, rim.second),
                "the rim is still inside the floor as far as containment goes");

            // A layered map whose floors carry no number at all still gets an above/below order:
            // 星炬学院's zones are the plaza at the bottom, the teaching area, then the transport
            // area on top, against levels -1/-2/-3.
            {
                const auto zone = [](int layerId, const std::string& floorId, const std::string& name, int level) {
                    LayeredFloors::FloorEntry entry;
                    entry.layerId = layerId;
                    entry.floorId = floorId;
                    entry.floorName = name;
                    entry.level = level;
                    return entry;
                };
                std::vector<LayeredFloors::FloorEntry> academy{
                    zone(30, "-1/30", "星炬学院·广场区", -1),
                    zone(30, "-2/30", "星炬学院·教学区", -2),
                    zone(30, "-3/30", "星炬学院·运载区", -3),
                    zone(30, "-4/30", "文献中心·休憩区", -4),
                };
                Require(LayeredFloors::LayerHeightDirection(academy, 30) == -1,
                    "the academy's plaza is the lowest floor, so a bigger level is lower");
                // 下层金库 numbers its floors in the names, and they run the same way.
                std::vector<LayeredFloors::FloorEntry> vault{
                    zone(15, "-1/15", "贵金属与艺术品藏区1楼", -1),
                    zone(15, "-2/15", "贵金属与艺术品藏区2楼", -2),
                    zone(15, "-3/15", "贵金属与艺术品藏区3楼", -3),
                };
                Require(LayeredFloors::LayerHeightDirection(vault, 15) == -1,
                    "the vault's 1楼 is the ground floor");
                // 叩天关's names run the other way and are read from the same rule.
                std::vector<LayeredFloors::FloorEntry> pass{
                    zone(1, "-1/1", "叩天关·上层", -1),
                    zone(1, "-2/1", "叩天关·中层", -2),
                    zone(1, "-3/1", "叩天关·下层", -3),
                };
                Require(LayeredFloors::LayerHeightDirection(pass, 1) == 1,
                    "without a name that states an order, a bigger level is higher");
                // A name that states nothing is no evidence either way.
                std::vector<LayeredFloors::FloorEntry> unnamed{
                    zone(9, "-1/9", "愚人乐土", -1),
                    zone(9, "-2/9", "愚人乐土·深处", -2),
                };
                Require(LayeredFloors::LayerHeightDirection(unnamed, 9) == 1,
                    "two floors whose names state no order keep the common convention");

                // The ranks are what the markers actually use, and they survive a layer whose
                // heights do not follow its levels: 黯原's 虚妄摇篮 is 二层 (-3) at the bottom,
                // 入口 (-1) in the middle and 一层 (-2) on top.
                std::vector<LayeredFloors::FloorEntry> cradle{
                    zone(52, "-1/52", "入口·虚妄摇篮", -1),
                    zone(52, "-2/52", "一层·虚妄摇篮", -2),
                    zone(52, "-3/52", "二层·虚妄摇篮", -3),
                };
                LayeredFloors::AssignHeightRanks(cradle);
                Require(LayeredFloors::HeightRank(cradle, "-3/52") == 1 &&
                    LayeredFloors::HeightRank(cradle, "-1/52") == 2 &&
                    LayeredFloors::HeightRank(cradle, "-2/52") == 3,
                    "the cradle's ranks must be 二层 < 入口 < 一层");
                // 日树's floors are numbered upward, the opposite of the old default.
                std::vector<LayeredFloors::FloorEntry> tree{
                    zone(40, "-1/40", "一层·第一日树", -1),
                    zone(40, "-2/40", "二层·第一日树", -2),
                    zone(40, "-3/40", "三层·第一日树", -3),
                };
                LayeredFloors::AssignHeightRanks(tree);
                Require(LayeredFloors::HeightRank(tree, "-3/40") > LayeredFloors::HeightRank(tree, "-1/40"),
                    "the day tree's 三层 is above its 一层");
                // 秘藏之地's 地下一层 is the shallower of the two, so it ranks higher.
                std::vector<LayeredFloors::FloorEntry> hoard{
                    zone(18, "-1/18", "秘藏之地·地下一层", -1),
                    zone(18, "-2/18", "秘藏之地·地下二层", -2),
                };
                LayeredFloors::AssignHeightRanks(hoard);
                Require(LayeredFloors::HeightRank(hoard, "-1/18") > LayeredFloors::HeightRank(hoard, "-2/18"),
                    "地下一层 sits above 地下二层");

                // And that is what the markers do with it: standing on 入口, 一层 is above and
                // 二层 below - the ranks decide, and the level would have got both backwards.
                const auto rank = [&](const std::vector<LayeredFloors::FloorEntry>& floors, const char* id) {
                    return LayeredFloors::HeightRank(floors, id);
                };
                const int entrance = rank(cradle, "-1/52");
                Require(LayeredFloors::HeightComparison(entrance, -1, rank(cradle, "-2/52"), -2, 1) > 0,
                    "一层 must read as above 入口");
                Require(LayeredFloors::HeightComparison(entrance, -1, rank(cradle, "-3/52"), -3, 1) < 0,
                    "二层 must read as below 入口");
                // Without ranks the level comparison is what runs, unchanged.
                Require(LayeredFloors::HeightComparison(0, -1, 0, -2, 1) < 0,
                    "without ranks a bigger level is still higher");
                Require(LayeredFloors::HeightComparison(0, -1, 0, -2, -1) > 0,
                    "and the direction still flips it where the names say so");
            }

            // Leaving a layered map ends it on the position alone. The imagery cannot do this job:
            // the game's big map hides the minimap, so no classification runs at all while it is
            // open, and classifications are rare enough that counting unknown ones took tens of
            // seconds. The field log has the state still naming 虚妄摇篮's cave while the player
            // stood in the open field outside it, with every surface marker hidden.
            {
                LayeredFloors::Transform transform;   // World defaults; the geometry is all this needs
                auto floor = SharedGroundFloor();     // one tile, (3,0), covering that whole tile
                floor.copiedFraction = 0.0;
                LayeredMap::SetEntriesForTest(1, { floor }, transform);
                LayeredMap::SetForTest(State(15, "-1/15", -1));

                const auto pixelToMap = [&](double pixelX, double pixelY) {
                    const double gameX = (3.0 * transform.tileSize + pixelX - transform.tileSize) *
                        transform.virtualMapSize / transform.tileSize;
                    const double gameY = pixelY * transform.virtualMapSize / transform.tileSize;
                    return std::pair<double, double>{ gameX * transform.scale + transform.originX,
                        gameY * transform.scale + transform.originY };
                };
                const auto inside = pixelToMap(512.0, 512.0);
                LayeredMap::ObservePosition(1, inside.first, inside.second);
                LayeredMap::ObservePosition(1, inside.first, inside.second);
                Require(LayeredMap::Read().active, "a position inside the floor must keep it");

                // One frame outside is not enough - the footprint test has a cell of slack and the
                // player is walking across its edge.
                const auto outside = pixelToMap(512.0, 512.0 + 2048.0);
                LayeredMap::ObservePosition(1, outside.first, outside.second);
                Require(LayeredMap::Read().active, "one frame outside must not end the floor");
                std::this_thread::sleep_for(std::chrono::milliseconds(2700));
                LayeredMap::ObservePosition(1, outside.first, outside.second);
                Require(!LayeredMap::Read().active, "a position outside the floor must end it");

                // Walking back in re-arms it: the next classification can adopt the floor again.
                LayeredMap::SetForTest(State(15, "-1/15", -1));
                LayeredMap::ObservePosition(1, inside.first, inside.second);
                Require(LayeredMap::Read().active, "being inside again must not clear it");
                LayeredMap::SetEntriesForTest(1, {}, transform);
            }

            // The surface ABOVE a cave shares the coordinate, so the footprint cannot say whether
            // the player is still inside it - LayeredFloorIndex.h says as much where it defines
            // Contains. Field case 2026-10-01, roysurface's 天槎空间站 (layer 44) under 盲望之塌's
            // snow: adopted -3/44 实验舱段一区 while the player was inside it (own 9/9), then
            // own 3 -> 0 with ownShare 0.000 for four minutes after they walked back out, with
            // containing=[-1/44 -3/44 -4/44] the whole time. The state held an enclosed floor the
            // player had left, so SurfaceRole hid every surface marker and every other layered
            // map's marker, and the minimap was down to the two markers of the wrong floor.
            //
            // What ends the floor now is the vote, not the footprint: the frame has to still look
            // like art the floor draws itself (the same own-art measurement the adoption veto uses).
            {
                LayeredFloors::Transform transform;   // World defaults again
                // Two floors of layer 44, each covering the tile the player stands on, so the vote
                // has a competitor to be undecided against and containment is true either way.
                auto basement = ClassifierFloor("-3/44", 44, {0, 1, 2, 3, 4}, {1, 1, 1, 1, 1});
                basement.floorName = "实验舱段一区·天槎空间站";
                basement.level = -3;
                CoverTile(basement);
                auto deeper = ClassifierFloor("-4/44", 44, {5, 6, 7, 8, 9}, {1, 1, 1, 1, 1});
                deeper.floorName = "实验舱段二区·天槎空间站";
                deeper.level = -4;
                CoverTile(deeper);
                LayeredMap::SetEntriesForTest(1, { basement, deeper }, transform);

                const auto pixelToMap = [&](double pixelX, double pixelY) {
                    const double gameX = (3.0 * transform.tileSize + pixelX - transform.tileSize) *
                        transform.virtualMapSize / transform.tileSize;
                    const double gameY = pixelY * transform.virtualMapSize / transform.tileSize;
                    return std::pair<double, double>{ gameX * transform.scale + transform.originX,
                        gameY * transform.scale + transform.originY };
                };
                const auto here = pixelToMap(512.0, 512.0);
                Require(LayeredFloors::Contains(basement, transform, here.first, here.second),
                    "this case is only interesting while the footprint still contains the player");

                LayeredMap::SetForTest(State(44, "-3/44", -3));
                // A frame that matches both floors equally: no 2x lead, so nothing is identified -
                // but every match the held floor gets is still its own art (5/5), which is the
                // 眠龙庭·上层 situation (2-5 own matches inside a floor) and must not end it.
                const auto tie = QueryWithDescriptors(10);
                for (int frame = 0; frame < 12; ++frame) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(320));
                    LayeredMap::ObserveMinimap(tie, 1, here.first, here.second);
                }
                Require(LayeredMap::Read().active && LayeredMap::Read().floorId == "-3/44",
                    "weak support that is still the floor's own art must keep it, however long it lasts");

                // The surface's own frame, with the player in exactly the same place: this is what
                // the field log spent four minutes in.
                const auto surface = UnrelatedQuery();
                for (int frame = 0; frame < 12; ++frame) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(320));
                    LayeredMap::ObserveMinimap(surface, 1, here.first, here.second);
                }
                Require(!LayeredMap::Read().active,
                    "a frame that is no longer the floor's own art must end it, footprint or not");
                Require(LayeredMap::RoleFor(Marker(8, "", "")) == MarkerRole::Normal,
                    "and clearing it must give the surface markers back");
                LayeredMap::SetEntriesForTest(1, {}, transform);
            }
        }

        // Standing on ground the active floor copied from the surface: the floor's own markers
        // keep their roles and the surface's own markers come back, instead of one set being
        // hidden on a guess. This is 下层金库's plaza, where the surface marker three units away
        // belongs on screen and so does the marker just inside the vault door.
        {
            LayeredMap::SetForTest(SharedState(15, "-1/15", -1));
            Require(LayeredMap::RoleFor(Marker(8, "", "")) == MarkerRole::Normal,
                "a surface collectible must return on shared ground");
            Require(LayeredMap::RoleFor(Marker(8, "15", "0")) == MarkerRole::Normal,
                "a floor-less point must return on shared ground");
            Require(LayeredMap::RoleFor(Marker(8, "15", "-1000000/15")) == MarkerRole::Normal,
                "the entrance marker above the layer must return on shared ground");
            Require(LayeredMap::RoleFor(Marker(8, "15", "-1/15")) == MarkerRole::Current,
                "the floor's own marker stays current on shared ground");
            Require(LayeredMap::RoleFor(Marker(8, "15", "-2/15")) == MarkerRole::Above,
                "another floor of the same map keeps its above/below role on shared ground");
            Require(LayeredMap::RoleFor(Marker(8, "16", "-1/16")) == MarkerRole::Hidden,
                "a different layered map stays hidden on shared ground");
            // Off the copied piece the surface hides again.
            LayeredMap::SetForTest(State(15, "-1/15", -1));
            Require(LayeredMap::RoleFor(Marker(8, "", "")) == MarkerRole::Hidden,
                "surface markers must hide again off the shared ground");
        }

        // An OPEN layered map: 星炬学院. Its ground floor IS the surface (an above-ground building
        // with no defined entrance), so standing on any of its floors must hide nothing - this is
        // the field case of 2026-09-27, where 拉海洛's 终声残卷 never appeared while the player was
        // inside the academy, and the reason the class exists at all.
        {
            LayeredFloors::Transform transform;
            auto plaza = OpenFloor("-1/30", 30, "星炬学院·广场区", -1, 1);
            auto teaching = OpenFloor("-2/30", 30, "星炬学院·教学区", -2, 2);
            auto tunnel = SharedGroundFloor();   // an enclosed map: layer 15, one tile
            tunnel.copiedFraction = 0.0;
            LayeredMap::SetEntriesForTest(1, { plaza, teaching, tunnel }, transform);

            auto inAcademy = State(30, "-1/30", -1);
            inAcademy.kuroStateId = 906;      // 拉海洛
            inAcademy.heightRank = 1;
            inAcademy.heightDirection = -1;   // 广场区(1) < 教学区(2), so -2 sits above -1
            inAcademy.openToSurface = true;
            LayeredMap::SetForTest(inAcademy);

            // The reported point: a collectible with no floor of its own.
            Require(LayeredMap::RoleFor(Marker(906, "", "0")) == MarkerRole::Normal,
                "an open floor must not hide a collectible that carries no floor");
            Require(LayeredMap::RoleFor(Marker(906, "", "")) == MarkerRole::Normal,
                "an open floor must not hide a plain surface collectible");
            Require(LayeredMap::RoleFor(Marker(906, "30", "-1/30")) == MarkerRole::Current,
                "the floor the player stands on is still the current one");
            Require(LayeredMap::RoleFor(Marker(906, "30", "-2/30")) == MarkerRole::Above,
                "another floor of an open map keeps its direction");
            Require(LayeredMap::RoleFor(Marker(906, "15", "-1/15")) == MarkerRole::Normal,
                "an open floor suppresses nothing, including another layered map's points");
            Require(LayeredMap::RoleFor(Marker(906, "15", "-1000000/15")) == MarkerRole::Normal,
                "the entrance marker of another map stands on the surface, so it stays");

            // The mirror case: an enclosed floor still hides everything that is not part of it, and
            // a point of an OPEN map is a surface point, so it hides with the rest.
            auto inTunnel = State(15, "-1/15", -1);
            inTunnel.kuroStateId = 906;
            LayeredMap::SetForTest(inTunnel);
            Require(LayeredMap::RoleFor(Marker(906, "", "0")) == MarkerRole::Hidden,
                "an enclosed floor still hides the surface's collectibles");
            Require(LayeredMap::RoleFor(Marker(906, "30", "-1/30")) == MarkerRole::Hidden,
                "an enclosed floor hides an open map's points (they are surface points)");
            Require(LayeredMap::RoleFor(Marker(906, "30", "-2/30")) == MarkerRole::Hidden,
                "...and the rest of that map's floors");

            // An index that never heard of the field reads as enclosed, so a pack built before it
            // existed keeps exactly the behaviour it had.
            auto legacy = SharedGroundFloor();
            legacy.copiedFraction = 0.0;
            LayeredMap::SetEntriesForTest(1, { legacy }, transform);
            LayeredMap::SetForTest(State(15, "-1/15", -1));
            Require(LayeredMap::RoleFor(Marker(8, "", "")) == MarkerRole::Hidden,
                "a floor with no surfaceAccess field must stay enclosed");

            LayeredMap::SetEntriesForTest(1, {}, transform);
            LayeredMap::SetForTest({});
        }

        // A surface frame must not adopt the cave under it. The floor the TOTAL vote names also
        // counts the surface base plate the composite carries underneath every floor, which is the
        // same picture for every floor sharing a tile - and for a floor that owns its tile outright,
        // it is the surface the player may be standing on. Measured at 虎口山脉 on 2026-09-26: a frame
        // captured on the surface voted 寒雾深坑 10-17 against 3-7 on that base plate, and the tool
        // then hid every surface marker.
        //
        // The veto is the FRACTION of the winner's matches that came from art it draws itself, not a
        // count. An absolute bar cannot work: on a real 眠龙庭·上层 frame the correct floor scores 2-5
        // own matches, and a surface frame above 寒雾深坑 scores 0-5 for the floor it names. What
        // separates them is composition - out in the open the winner's matches are almost all base
        // plate (share 0.00-0.14), inside a cave they are the floor's own drawing (0.24-0.90).
        {
            const auto query = QueryWithDescriptors(10);
            std::vector<LayeredFloors::FloorEntry> floors;
            // Wins the total vote (8 matches) but only 1 of them came from its own art.
            floors.push_back(ClassifierFloor("-1/1", 1, {0, 1, 2, 3, 4, 5, 6, 7}, {1, 0, 0, 0, 0, 0, 0, 0}));
            // Fewer matches overall (4), but every one of them is its own art.
            floors.push_back(ClassifierFloor("-1/7", 7, {2, 3, 4, 5}, {1, 1, 1, 1}));
            const auto classification = LayeredFloors::Classify(query, floors, 4, 2.0, 0.75f, 0.6f, false, 0.20);
            Require(classification.floorId == "-1/1" && classification.winnerMatches == 8,
                "the total vote must still name the floor the imagery as a whole resembles");
            Require(classification.winnerOwnMatches == 1 && classification.winnerOwnShare < 0.20,
                "the winner's own share must be measured on the winner");
            Require(!classification.ownDominant,
                "a winner whose matches are mostly the shared base plate must be refused");
            Require(classification.ownFloorId == "-1/7",
                "the own-art ranking is still reported, even when it is not the decision");

            // ... and the veto reads the TOTAL winner, not the floor that tops the own-art ranking:
            // here the total winner's share is 2/8 = 0.25 while the own-ranking winner's is 1.0.
            std::vector<LayeredFloors::FloorEntry> mixed;
            mixed.push_back(ClassifierFloor("-1/1", 1, {0, 1, 2, 3, 4, 5, 6, 7}, {1, 1, 0, 0, 0, 0, 0, 0}));
            mixed.push_back(ClassifierFloor("-1/7", 7, {2, 3}, {1, 1}));
            const auto dominant = LayeredFloors::Classify(query, mixed, 4, 2.0, 0.75f, 0.6f, false, 0.20);
            Require(dominant.floorId == "-1/1" && dominant.winnerOwnShare >= 0.20 && dominant.ownDominant,
                "the winner's own share, not the own-ranking winner's, decides");
            Require(!LayeredFloors::Classify(query, mixed, 4, 2.0, 0.75f, 0.6f, false, 0.30).ownDominant,
                "a share below the minimum must be refused even with a clear total lead");

            // An index built before the grid existed carries no mask: every match counts as the
            // layer's own, so the share is 1.0 and the pack behaves exactly as it did before.
            std::vector<LayeredFloors::FloorEntry> legacy;
            legacy.push_back(ClassifierFloor("-1/1", 1, {0, 1, 2, 3, 4, 5, 6, 7}, {}));
            legacy.push_back(ClassifierFloor("-1/7", 7, {2, 3, 4, 5}, {}));
            const auto carried = LayeredFloors::Classify(query, legacy, 4, 2.0, 0.75f, 0.6f, false, 0.20);
            Require(carried.ownFloorId == carried.floorId &&
                carried.winnerOwnMatches == carried.winnerMatches && carried.ownDominant,
                "without a mask the own-art vote must equal the total vote");

            // A mask whose length no longer matches the descriptor set is refused rather than
            // trusted: marking the wrong half of a set as the layer's own would corrupt every vote
            // silently, which is worse than not having a mask at all.
            std::vector<LayeredFloors::FloorEntry> misaligned;
            misaligned.push_back(ClassifierFloor("-1/1", 1, {0, 1, 2, 3, 4, 5, 6, 7}, {1, 0, 0}));
            const auto guarded = LayeredFloors::Classify(query, misaligned, 4, 2.0, 0.75f, 0.6f, false, 3);
            Require(guarded.winnerOwnMatches == guarded.winnerMatches,
                "a misaligned mask must be ignored, not trusted");
        }

        // The mask is indexed by descriptor POSITION, so a mask that does not line up with the
        // descriptor set has to be dropped rather than read. A generator bug on 2026-09-26 prefixed
        // every mask with the decimal text of a StringBuilder capacity ("346.2500" for 1381
        // keypoints), shifting every bit by 24-32 descriptors; Load then marked the wrong descriptors
        // as the layer's own and every vote was quietly wrong, while the generator's own report still
        // showed the correct totals. This pins the guard that turns that into "no mask at all".
        {
            const auto root = std::filesystem::temp_directory_path() / "imao-layered-own-mask-test";
            const auto layerDirectory = root / "layered-floors";
            std::filesystem::remove_all(root);
            std::filesystem::create_directories(layerDirectory);

            ImageFeatureData features;
            features.imgDescriptors = OneHotDescriptors(8);
            for (int row = 0; row < 8; ++row) features.imgKeypoints.emplace_back(0.0f, 0.0f, 1.0f);
            std::string error;
            Require(FeatureBinaryCodec::Save(layerDirectory / "floor.imf", features, {}, error),
                "the mask fixture .imf must be writable");

            // 8 descriptors need exactly 2 hex characters.
            const auto writeIndex = [&](const std::string& mask) {
                std::ofstream index(layerDirectory / "floor-index.json", std::ios::trunc);
                index << "{\"formatVersion\":1,\"regionId\":\"test\",\"frame\":8,\"gridSize\":64,"
                    << "\"floors\":[{\"layerId\":1,\"floorId\":\"-1/1\",\"layerName\":\"test\","
                    << "\"floorName\":\"test\",\"file\":\"floor.imf\",\"keypointCount\":8,"
                    << "\"ownMask\":\"" << mask << "\",\"ownMaskKeypoints\":8,\"tiles\":[]}]}";
            };

            LayeredFloors::Index index;
            writeIndex("1.5000");     // the bug's shape: capacity text glued to a 2-character mask
            Require(LayeredFloors::Load(root, index, error, 0), "the mask fixture index must load");
            Require(index.floors.size() == 1 && index.floors[0].ownArt.empty(),
                "a mask whose length does not match the descriptor set must be dropped, not read");

            writeIndex("10");         // exact length: low bit first, so descriptors 0-3 are own
            Require(LayeredFloors::Load(root, index, error, 0), "the mask fixture index must load");
            const auto& own = index.floors[0].ownArt;
            Require(own.size() == 8 && own[0] == 1 && own[1] == 0 && own[3] == 0 && own[4] == 0,
                "an exact-length mask must decode bit for bit, low bit first");

            std::filesystem::remove_all(root);
        }

        std::cout << "Layered marker role tests passed\n";
        return 0;    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
