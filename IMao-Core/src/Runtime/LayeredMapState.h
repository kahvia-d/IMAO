#pragma once

#include "../Domain/MapData.h"
#include "../Feature/LayeredFloorIndex.h"

#include <cstdint>
#include <chrono>
#include <functional>
#include <memory>
#include <filesystem>
#include <string>
#include <vector>

// Which floor of a layered map ("分层地图") the player is standing in, and what that means
// for one marker.
//
// Layers share the surface's coordinates, so "am I in a layer" is not a position test: the
// per-floor classifier reads the minimap imagery (LayeredFloorIndex) and this holds its
// answer, debounced so one odd frame cannot flip the whole marker display.
struct RuntimeFeatureResources;
namespace LayeredMap {

/// What to draw for one marker.
enum class MarkerRole {
    /// No floor known: everything draws as before, layered markers keep the layered badge.
    Normal,
    /// A floor is known and this marker is not part of it: do not draw it at all. Surface
    /// markers also come back as Normal while the player stands on shared ground, or on a floor
    /// whose map is open to the surface (Snapshot::openToSurface).
    Hidden,
    /// The floor the player is standing on: normal icon, no layered badge.
    Current,
    /// Another floor of the same layered map, higher up: dimmed with a warm up marker.
    Above,
    /// Another floor of the same layered map, lower down: dimmed with a cool down marker.
    Below,
};

struct Snapshot {
    bool active = false;
    /// The runtime scene (World = 1). Index entries are filtered by this.
    int sceneId = 0;
    /// The Kuro state the floor's tiles come from (World = 8). Markers carry THIS in
    /// ItemDatas::layer::stateId, not the scene id, so the two must not be confused: doing
    /// so silently matched nothing and every layered rule was skipped.
    int kuroStateId = 0;
    /// The layered map the floor belongs to (叩天关 = 1). Two layered maps can share a tile
    /// coordinate, so "above/below" only means anything within one of them.
    int layerId = 0;
    std::string floorId; // "-2/1"
    int level = 0;       // -2
    /// Which way this layered map's levels run; see FloorEntry::heightDirection. Only the fallback:
    /// a level does not always follow the height (虚妄摇篮), so heightRank is preferred.
    int heightDirection = 1;
    /// Where this floor sits inside its layered map, ascending with height; 0 when unknown.
    int heightRank = 0;
    /// The floor the player is standing on is open to the surface ("开放分层地图"): above ground, no
    /// defined entrance, and its ground floor IS the surface - 星炬学院 today, everything else in the
    /// game is enclosed. See LayeredFloors::FloorEntry::openToSurface.
    bool openToSurface = false;
    std::uint64_t revision = 0;
    /// Floors the imagery cannot tell apart from `floorId`.
    ///
    /// Inside 下层金库's 贵金属与艺术品藏区 the four floors are the same marble hall: their
    /// composites share one dimmed surface base and the interiors carry few distinctive
    /// features, so the votes come out 12/10/5/4 and the required 2x lead never appears - the
    /// layer state stayed off entirely. Containment already says all four caves hold the player,
    /// so the honest answer is "one of these", not "this one": everything on a floor in this set
    /// draws as the current floor instead of being asserted above or below.
    std::vector<std::string> equivalentFloorIds;
    /// The surface's own markers belong on screen here as well as the floor's.
    ///
    /// Two places say so, and both are ground the layer does not own outright: ground the active
    /// floor copied from the surface (see LayeredFloors::SharedFraction - 下层金库's plaza), and the
    /// rim of the floor's art, where the layer and the surface meet (see
    /// LayeredFloors::InsideWithMargin - the mouth of a cave). Hiding either map's markers there is
    /// a guess the imagery cannot support, and the field log shows what the guess cost: at
    /// 虚妄摇篮's mouth the surface's markers stayed hidden while the player stood in the open.
    bool sharedGround = false;
    // The layered area is retained while its exact floor lacks support.
    // Never hide markers on the basis of this provisional state.
    bool uncertain = false;
};

/// Where to point a search when the tool has no position at all yet.
///
/// A cold start has no prior, so the localizer sweeps the whole map; inside a cave that sweep
/// finds about eight mutual matches and fails geometric verification. The layered index does
/// know where each floor's cave is, and the same minimap frame says which floor it is, so a
/// cold start can be scoped to that floor instead of the entire map. It is a search scope, not
/// a position: nothing is published from it, and a wrong guess only costs one bounded search.
struct Scope {
    bool valid = false;
    int sceneId = 0;
    int layerId = 0;
    std::string floorId;
    double mapX = 0.0;
    double mapY = 0.0;
};

/// Loads every <featureDataRoot>/KuroTilePacks/<region>/layered-floors index. A pack
/// without one is normal - most regions have no layered maps - and is simply skipped.
enum class DescriptorStorage { FileBacked, HeapControl };
using SourceProvider = std::function<std::shared_ptr<const RuntimeFeatureResources>()>;
void Install(const std::filesystem::path& featureDataRoot,
    DescriptorStorage storage = DescriptorStorage::FileBacked, SourceProvider provide = {});

/// Classifies one minimap capture and debounces the answer into the state.
///
/// `sceneId` is 0 before the first localisation: that is the cold start, and there the call
/// only refreshes the search scope (see ScopeHint) because there is no position to interpret
/// a floor against. Once a scene is known, `mapX`/`mapY` are the player's map coordinate and
/// decide whether the player is still standing in the known floor's cave, which is what keeps
/// the answer stable where the imagery alone is too weak to re-confirm it every frame.
void ObserveMinimap(const ImageFeatureData& minimapFeatures, int sceneId, double mapX, double mapY);

// Localization-thread-only lifecycle. Background work owns an immutable index and never
// mutates state. Consume rechecks context and current-position containment before adoption.
// 判断当前坐标与状态是否需要跑异步楼层分类：非冷启动、未处于楼层且不在任何分层轮廓内时直接跳过，避免旷野每秒白跑全图暴力匹配。
bool NeedsMinimapClassification(int scene, double x, double y);
bool QueueMinimap(const ImageFeatureData& features, int scene, std::uint64_t session, std::uint64_t generation, double x, double y);
// Production gate: check worker capacity and cadence before scanning the floor footprints.
bool QueueMinimapIfNeeded(const ImageFeatureData& features, int scene, std::uint64_t session, std::uint64_t generation,
    double x, double y, std::shared_ptr<const RuntimeFeatureResources> resources = {},
    std::chrono::steady_clock::time_point capturedAt = {}, const cv::Mat& normalized = {});
bool ConsumeMinimap(int scene, double x, double y, std::uint64_t session, std::uint64_t generation);
void CancelPending();
void ReleaseSessionPages();
void SetBeforeAsyncClassifyForTest(std::function<void()> callback);
void WaitAsyncForTest();


/// Judges the known floor against a position alone, with no imagery involved.
///
/// A floor the player is standing outside of cannot be the floor they are on, and that is the one
/// test that does not need a minimap. It matters because the imagery is not always captured - the
/// game's big map hides the minimap, and while it is open the classification never runs - and
/// because classifications are far rarer than frames, so counting unknown ones to end a floor took
/// tens of seconds: the field log has the state still naming 虚妄摇篮's cave while the player was
/// standing in the open field outside it, with every surface marker around them hidden.
///
/// Called wherever a player coordinate becomes known. Cheap: one footprint test against the
/// already-parsed index.
void ObservePosition(int sceneId, double mapX, double mapY);
#ifdef IMAO_VISUAL_REGRESSION
bool ReplayVoteDue(double seconds);
// Run the production vote and state transitions synchronously on the source clock.
nlohmann::json ReplayMinimap(const ImageFeatureData& query, int scene, double x, double y, double seconds,
    const RuntimeFeatureResources& resources, const cv::Mat& normalized = {});
#endif

/// The current cold-start search scope; invalid once a scene is known.
Scope ScopeHint();

Snapshot Read();

/// The role of one marker under the current state. Used by both maps: they share the icon
/// drawing entry point.
///
/// Two kinds of layered map exist, and they differ in what "inside" suppresses. An ENCLOSED map
/// (cave, underground ruin, building interior - everything except 星炬学院 today) hides every point
/// that is not part of the floor the player stands on, and hides that floor's own points from the
/// surface in turn. An OPEN map (above ground, no defined entrance, its ground floor IS the surface)
/// suppresses nothing: the player is on the surface map, just higher up, so surface points and other
/// maps' points both stay on screen - only the same map's other floors keep their above/below
/// direction. See LayeredFloors::FloorEntry::openToSurface.
MarkerRole RoleFor(const ItemDatas& item);
MarkerRole RoleFor(const ItemDatas& item, const Snapshot& state);

// Completion uses the physical layer, even when navigation keeps a marker visible.
inline bool CanComplete(MarkerRole role) {
    return role == MarkerRole::Normal || role == MarkerRole::Current;
}

/// For tests and for tearing the app down.
void Reset();

/// Test hook: installs a state directly, so the marker-role mapping (which id field means
/// what) can be pinned by a unit test instead of only by playing the game.
void SetForTest(const Snapshot& snapshot);

/// Test hook: installs one scene's floors directly, without a pack on disk, so the position-only
/// rules can be pinned too. `transform` is used for every floor, which is what the real loader does
/// within one region.
void SetEntriesForTest(int sceneId, std::vector<LayeredFloors::FloorEntry> floors,
    LayeredFloors::Transform transform);

}

