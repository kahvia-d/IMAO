#include "LayeredMapState.h"
#include "LayerTransition.h"
#include "TextEncoding.h"
#include "LatestTaskWorker.h"
#include <memory>
#include <map>
#include "../Feature/Match/MappedDescriptorStorage.h"
#include <thread>

#include "../Diagnostics/Diagnostics.h"
#include "../Feature/FloorDescriptorStorage.h"
#include "../Feature/LocalFloorEvidence.h"
#include "../Runtime/ResourceSnapshotContext.h"

#include <nlohmann/json.hpp>
#include <opencv2/xfeatures2d.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>

namespace LayeredMap {
namespace {

struct Entry {
    int sceneId = 0;
    // ItemDatas::layer::stateId carries the Kuro state (World = 8), NOT the runtime scene id
    // (World = 1). RoleFor compares that field, so the state has to be kept alongside.
    int kuroStateId = 0;
    std::string regionId;
    LayeredFloors::FloorEntry floor;
    LayeredFloors::Transform transform;
    std::vector<cv::Point2f> positions;
    LayeredFloors::Local::PackProjection toPack;
    std::shared_ptr<const std::vector<bool>> linkedRows;
};

std::mutex stateMutex;
std::shared_ptr<std::vector<Entry>> entries = std::make_shared<std::vector<Entry>>();
Snapshot current;
Scope scope;
LayerTransition transition;
using FloorReference = LayeredFloors::Local::FloorReference;
std::shared_ptr<const FloorReference> floorReference;
int evidenceScene = 0;
std::uint64_t evidenceSession = 0, evidenceGeneration = 0;
// A floor has to win `kSwitchFrames` classifications in a row before it is adopted, and
// `kClearFrames` unknowns in a row before the state clears. Walking in and out of a cave
// otherwise flickers the entire marker set on and off.
constexpr int kSwitchFrames = 3;
// Long enough that a stretch of weak classifications cannot end a floor the player never left
// (see the footprint check in ObserveMinimap, which normally decides this on its own).
constexpr int kClearFrames = 10;
// How much of the active floor's own vote has to survive a frame that does NOT identify it, for the
// floor to stay adopted. The footprint alone cannot answer this: the surface directly above a cave
// shares the coordinate, so "the player is still inside the footprint" is as true on the snow over
// 天槎空间站 as it is inside its 实验舱段一区 (LayeredFloorIndex.h says as much). What does separate
// them is the composition of the frame's matches, which is the same measurement the adoption veto
// uses - out in the open the matches are the surface base plate every co-located floor carries
// (own/total 0.00-0.14), inside a cave they are the floor's own drawing (0.24-0.90).
//
// Field case, roysurface's 天槎空间站 (layer 44), 2026-10-01: adopted -3/44 inside 实验舱段一区 with
// own 9/9, and after the player walked out onto 盲望之塌's snow the same floor read own 3 -> 0 with
// ownShare 0.000 for four minutes while `containing=[-1/44 -3/44 -4/44]` stayed true, so the state
// kept an enclosed floor the player had left: every surface marker and every other layered map's
// marker stayed hidden, and the minimap was down to the two markers of the wrong floor.
constexpr double kRetainOwnShare = 0.20;
// The active floor's share of own-art matches in one frame's vote, and the counts behind it. No
// matches at all means the frame says nothing about the floor, which is read as no support.
struct VoteSupport {
    int own = 0;
    int total = 0;
    double share = 0.0;
};
// How long the player may stand outside the known floor's footprint before it is dropped. This is
// the position-only test, so it also runs while no minimap is being captured at all, and it is
// counted in TIME rather than classifications: those arrive every few seconds in practice, not
// every 300 ms, which is why ten of them meant tens of seconds of a stale floor.
constexpr auto kLeftFootprintFor = std::chrono::milliseconds(2500);
std::chrono::steady_clock::time_point outsideFootprintSince{};
// A near-tie among the floors the player can be in - 下层金库's 贵金属与艺术品藏区 votes 12/10/5/4
// for four floors of the same marble hall - is still a decision, but it takes this many matches to
// make: the winner is the only candidate too often for a small count to mean anything. It is a bar on
// the TOTAL vote, as it always was; what keeps a surface frame out of this path is the own-art share
// veto applied alongside it (see Classification::ownDominant), not a higher count.
constexpr int kNearTieMatches = 10;
std::string pendingFloorId;
// Consecutive decisive classifications; see kGroupResetFrames.
int decisiveStreak = 0;
// Consecutive close classifications; see kGroupGrowFrames.
int closeStreak = 0;
// Consecutive frames of shared-ground evidence; see kSharedGroundFraction. Signed: it counts up
// towards "shared" and down towards "not shared", so the verdict has the same hysteresis leaving
// the plaza as entering it.
int sharedGroundFrames = 0;
// The debounced verdict, and the last one that was logged, so the diagnostic is one line per
// change instead of one per second.
bool sharedGround = false;
bool sharedGroundLogged = false;
int pendingCount = 0;
int unknownCount = 0;
std::chrono::steady_clock::time_point lastClassifyAt{};
std::chrono::steady_clock::time_point lastReportAt{};
// Full-index cold start and descriptor-only control. The local path uses the
// shorter transition intervals and slower stable cadence in LayerTransition.
constexpr auto kMinimumInterval = std::chrono::milliseconds(300);
constexpr auto kIdleInterval = std::chrono::milliseconds(1000);

// Two floors count as the same place when their votes are within this factor. Inside 下层金库's
// 贵金属与艺术品藏区 the votes can be near-tied (12/10), and then the display must say "you are
// on one of these" instead of picking one and calling the others above or below - that is what
// stops the state flickering between them.
//
// It used to be 3, which was calibrated while the deciding vote ran on a 600-descriptor sample
// that could not separate the floors at all. With the full set the same captures lead 17 vs 8 and
// 15 vs 6, and a factor of 3 swallowed those real leads too: every floor showed as the current
// one, which is what the user saw. 1.5 keeps the near-tie case and lets a 2x lead mean something.
constexpr int kIndistinguishableFactor = 1.5;   // vote * 1.5 >= winner  <=>  vote >= winner / 1.5

// How many consecutive decisive classifications it takes before the equivalence group collapses
// back to the winner. Long enough that a burst of close frames cannot shrink it mid-tie (which
// would flicker the other floors' markers), short enough to stay under two seconds.
constexpr int kGroupResetFrames = 5;

// And how many consecutive close classifications it takes before a floor joins the group. The
// votes have two regimes - a clear frame reads 14 vs 4 while one against a blank wall reads
// 1 vs 1 - so a single weak frame must not decide that two floors are the same place.
constexpr int kGroupGrowFrames = 3;

// A layered map may reuse part of the surface as its own ground. Where this much of the art
// around the player is the surface's own pixels, the player is on ground both maps describe.
// Measured on 下层金库 with radius 3: the shared plaza reads 0.67-0.69, the hall inside the
// building 0.16-0.34, so 0.5 sits between them with roughly a 2x margin.
constexpr double kSharedGroundFraction = 0.5;
// Frames of that evidence before the verdict flips: the fraction moves as the player walks the
// boundary between the plaza and the building.
constexpr int kSharedGroundFrames = 3;

// Descriptors kept per floor when the index is loaded. The whole game has 90 floors and a cold
// start compares every one of them, because the question is "which floor", not "where". Measured
// against both real in-cave frames with all 90 floors on the table: keeping every descriptor gave
// 22 vs 7 and 22 vs 5, 600 gave 26 vs 12 and 20 vs 7, and 300 broke identification outright
// (22 vs 14, and a 9 vs 8 wrong answer), so 600 is the smallest cap that still separates them.
constexpr int kFloorDescriptorCap = 600;

// Immutable index ownership outlives replacement/reset while background work is running.
struct ClassificationRequest {
    std::shared_ptr<const std::vector<Entry>> index;
    std::shared_ptr<const RuntimeFeatureResources> resources;
    std::shared_ptr<const FloorReference> reference;
    ImageFeatureData features;
    cv::Mat normalized;
    int enclosedLayer = 0;
    std::string heldFloor;
    int scene = 0;
    double x = 0, y = 0;
    std::chrono::steady_clock::time_point submittedAt{};
    std::chrono::steady_clock::time_point capturedAt{};
    std::uint64_t session = 0, generation = 0;
    std::function<void()> beforeCompute;
};
struct CenterProbe {
    bool attempted = false, used = false;
    int outerHits = 0, retryHits = 0;
};
struct ClassificationResult {
    ClassificationRequest source;
    LayeredFloors::Classification classification;
    double computeMs = 0;
    bool continuous = false;
    CenterProbe center;
};
std::function<void()> beforeAsyncClassifyForTest;
std::chrono::steady_clock::time_point lastAsyncSubmitAt{};

void ClearFloorLocked() {
    floorReference.reset();
    const auto next = current.revision + 1;
    current = Snapshot{};
    current.revision = next;
    pendingFloorId.clear();
    pendingCount = unknownCount = decisiveStreak = closeStreak = sharedGroundFrames = 0;
    sharedGround = sharedGroundLogged = false;
    outsideFootprintSince = {};
}
LayeredFloors::Classification ClassifyFrame(const ImageFeatureData& features, const std::vector<Entry>& index,
        int scene, double x, double y, const RuntimeFeatureResources* resources) {
    std::vector<const LayeredFloors::FloorEntry*> floors;
    if (scene && resources && resources->visualIndexReady &&
        features.imgKeypoints.size() == static_cast<size_t>(features.imgDescriptors.rows)) {
        LayeredFloors::Local::Neighborhood local(x, y, Scene::MinimapScale(scene));
        size_t row = 0;
        bool complete = true;
        for (const auto& entry : index) {
            if (entry.sceneId != scene) continue;
            const bool eligible = LayeredFloors::Contains(entry.floor, entry.transform, x, y);
            if (eligible && entry.floor.ownArt.size() != entry.positions.size()) {
                // Old packs cannot separate own art from shared ground.
                // Keep their original full-scene vote and report the fallback.
                complete = false;
                break;
            }
            if (entry.linkedRows) local.linkedRows = entry.linkedRows.get();
            local.AddFloor(features, entry.floor, entry.positions, eligible, row++, entry.toPack, &resources->map);
        }
        if (complete) return local.Finish(features, *resources, scene);
    }
    for (const auto& entry : index)
        if (!scene || entry.sceneId == scene) floors.push_back(&entry.floor);
    return LayeredFloors::Classify(features, floors, 4, scene ? 2.0 : 1.5, .75f, .6f, !scene, .20,
        resources ? &resources->map : nullptr);
}
// Read under stateMutex, or from the single-threaded replay.
int EnclosedLayer(int scene) {
    return current.active && scene && current.sceneId == scene && !current.openToSurface && !current.sharedGround
        ? current.layerId : 0;
}

LayeredFloors::Classification ClassifyWithCenter(const ImageFeatureData& query, const std::vector<Entry>& index,
        int scene, double x, double y, const RuntimeFeatureResources* resources, int layer,
        const std::string& held, const cv::Mat& normalized, CenterProbe& probe) {
    using namespace LayeredFloors::Local;
    auto outer = ClassifyFrame(query,index,scene,x,y,resources);
    probe.outerHits = outer.winnerMatches;
    if (normalized.empty() || !NeedsCenterVote(outer,layer)) return outer;
    // Sparse minimaps sometimes already used TerrainMask during localization.
    // Re-extracting those points would not provide independent evidence.
    constexpr float radius = MinimapTerrainEvidence::PlayerMaskRadius - 1.f;
    for (const auto& point : query.imgKeypoints) {
        const auto delta = point.pt - cv::Point2f(92,92);
        if (delta.dot(delta) < radius*radius) return outer;
    }
    bool covered = false;
    for (const auto& entry : index) {
        if (entry.sceneId != scene || !LayeredFloors::Contains(entry.floor,entry.transform,x,y)) continue;
        if (entry.floor.openToSurface || (LayeredFloors::SharesSurfaceGround(entry.floor) &&
            LayeredFloors::SharedFraction(entry.floor,entry.transform,x,y) >= kSharedGroundFraction)) return outer;
        if (entry.floor.layerId == layer) covered = true;
    }
    if (!covered) return outer;
    auto mask = CenterMask(normalized);
    if (mask.empty()) return outer;
    probe.attempted = true;
    cv::Mat gray;
    cv::cvtColor(normalized,gray,cv::COLOR_BGR2GRAY);
    ImageFeatureData center;
    auto surf = cv::xfeatures2d::SURF::create(60.,8,4,true,true);
    surf->detectAndCompute(gray,mask,center.imgKeypoints,center.imgDescriptors);
    if (center.imgKeypoints.size() < 3) return outer;
    // Rank one combined query so a coherent room can span the edge of the
    // mask. Match deduplicates training rows; do not add two vote counts.
    ImageFeatureData combined;
    combined.imgKeypoints = query.imgKeypoints;
    combined.imgKeypoints.insert(combined.imgKeypoints.end(),center.imgKeypoints.begin(),center.imgKeypoints.end());
    cv::vconcat(query.imgDescriptors,center.imgDescriptors,combined.imgDescriptors);
    auto retry = ClassifyFrame(combined,index,scene,x,y,resources);
    probe.retryHits = retry.winnerMatches;
    if (!UseCenterVote(outer,retry,layer,held)) return outer;
    probe.used = true;
    retry.surfaceMatches = std::max(outer.surfaceMatches,retry.surfaceMatches);
    return retry;
}

bool FollowsFloor(const std::shared_ptr<const FloorReference>& reference, const ImageFeatureData& features,
        const LayeredFloors::Classification& vote, int scene, cv::Point2d xy, FloorReference::Clock::time_point at) {
    return reference && vote.local && vote.winnerMatches <= 1 && vote.surfaceMatches <= 1 &&
        reference->Follows(features,xy,static_cast<float>(Scene::MinimapScale(scene)),at);
}
LatestTaskWorker<ClassificationRequest, ClassificationResult> classifier([](ClassificationRequest request) {
    if (request.beforeCompute) request.beforeCompute();
    const auto begin = std::chrono::steady_clock::now();
    CenterProbe center;
    auto vote = ClassifyWithCenter(request.features,*request.index,request.scene,request.x,request.y,
        request.resources.get(),request.enclosedLayer,request.heldFloor,request.normalized,center);
    request.normalized.release();
    const bool continuous = FollowsFloor(request.reference,request.features,vote,request.scene,
        {request.x,request.y},request.capturedAt);
    const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    return ClassificationResult{std::move(request), std::move(vote), elapsed, continuous, center};
});

std::string JoinFloors(const std::vector<std::string>& floors) {
    std::string joined;
    for (const auto& floor : floors) {
        if (!joined.empty()) joined += " ";
        joined += floor;
    }
    return joined;
}

std::string VoteSummary(const std::vector<LayeredFloors::FloorVote>& votes,
    const std::vector<const Entry*>& source, bool own) {
    std::string summary;
    for (std::size_t index = 0; index < votes.size() && index < 4; ++index) {
        const auto& vote = votes[index];
        // The vote carries where it came from: with every region on the table the same floor id
        // can appear more than once, so looking the id up again would report the wrong region.
        const Entry* entry = vote.sourceIndex < source.size() ? source[vote.sourceIndex] : nullptr;
        if (!summary.empty()) summary += " ";
        summary += entry == nullptr ? vote.floorId : entry->regionId + ":" + entry->floor.floorId;
        summary += "=" + std::to_string(own ? vote.ownMatches : vote.matches);
    }
    return summary;
}

} // namespace

void Install(const std::filesystem::path& featureDataRoot, DescriptorStorage storage, SourceProvider provide) {
    std::shared_ptr<const RuntimeFeatureResources> source;
    std::shared_ptr<std::vector<bool>> linkedRows;
    std::vector<Entry> loaded;
    const auto packsRoot = featureDataRoot / "KuroTilePacks";
    std::error_code error;
    if (!std::filesystem::is_directory(packsRoot, error)) {
        Diagnostics::Record("layered-floor-index", "stage=skipped reason=no-packs-dir root=" + Utf8Text(packsRoot));
        return;
    }
    // Only the regions the player has switched on. Walking the directory took every pack on disk, so a
    // player who turned thirteen regions off still paid for their cave floors - measured at 205 MB for one
    // selected region against 354 MB for fourteen on 2026-10-02. Tile packages are what carry a floor
    // index, and the snapshot is the authority on which of them are selected, exactly as it is for the
    // feature packs themselves. Without a snapshot (a development tree, or --check-resources on a plain
    // asset root) every pack on disk is still the right answer.
    std::set<std::string> selected;
    if (ResourceSnapshotContext::Configured()) {
        for (const auto& package : ResourceSnapshotContext::Snapshot().at("packages")) {
            if (package.at("kind") != "tile") continue;
            selected.insert(ResourceSnapshotContext::Path(package.at("directory").get<std::string>())
                .filename().string());
        }
    }
    std::size_t skipped = 0;
    for (const auto& directory : std::filesystem::directory_iterator(packsRoot, error)) {
        if (error || !directory.is_directory()) continue;
        const auto packRoot = directory.path();
        // The final path component names the pack on both sides: the snapshot stores where this machine
        // keeps the copy, which may be an absolute path elsewhere or a junction under the run root, while
        // this walk produces the directory it found.
        if (ResourceSnapshotContext::Configured() && selected.find(packRoot.filename().string()) == selected.end()) {
            ++skipped;
            continue;
        }
        if (!std::filesystem::exists(packRoot / "layered-floors" / "floor-index.json")) continue;
        int sceneId = 0;
        int kuroStateId = 0;
        nlohmann::json packTransform;
        try {
            std::ifstream manifest(packRoot / "manifest.json");
            if (manifest) {
                nlohmann::json json;
                manifest >> json;
                sceneId = json.value("sceneId", 0);
                kuroStateId = json["source"].value("state", 0);
                if (json.contains("coordinateTransform")) packTransform = json.at("coordinateTransform");
            }
        }
        catch (...) {
            sceneId = 0;
            kuroStateId = 0;
        }
        LayeredFloors::Index index;
        std::string loadError;
        LayeredFloors::ResolveSource resolve;
        if (provide) resolve = [&]() -> LayeredFloors::SourceView {
            if (!source) source = provide();
            if (source) {
                for (const auto& pack : source->packRows) {
                    if (pack.directory == packRoot.filename().string() && pack.scene == sceneId)
                        return {&source->map, pack.first, pack.count, pack.sha256};
                }
            }
            return {};
        };
        if (!LayeredFloors::Load(packRoot, index, loadError, kFloorDescriptorCap, true, resolve)) {
            Diagnostics::Record("layered-floor-index", "region=" + Utf8Text(directory.path().filename()) +
                " loaded=0 error=" + loadError);
            continue;
        }
        const auto region = packRoot.filename().string();
        LayeredFloors::Local::PackProjection toPack;
        const auto& src = index.transform;
        if (packTransform.is_object() && packTransform["originX"].is_number() &&
            packTransform["originY"].is_number() && packTransform["scale"].is_number() &&
            packTransform["scale"].get<double>() > 0) {
            const double ratio = packTransform["scale"].get<double>() / src.scale;
            toPack = {ratio, packTransform["originX"].get<double>() - ratio * src.originX,
                             packTransform["originY"].get<double>() - ratio * src.originY};
        } else {
            Diagnostics::Record("layered-floor-index", "region=" + region +
                " fallback=identity reason=missing-or-invalid-pack-transform");
        }
        const bool useFileStorage = storage == DescriptorStorage::FileBacked;
        const bool linked = !index.floors.front().sourceRows.empty();
        if (linked && !linkedRows) linkedRows = std::make_shared<std::vector<bool>>(source->map.imgKeypoints.size());
        for (auto row : index.sharedSurfaceRows) (*linkedRows)[row] = true;
        const bool mapped = !linked && useFileStorage && LayeredFloors::MapRegionDescriptors(index, loadError);
        std::size_t positionBytes = 0;
        for (auto& floor : index.floors) {
            // Keep just projected XY, in descriptor order, for local geometry.
            std::vector<cv::Point2f> positions;
            positions.reserve(floor.features.imgKeypoints.size());
            for (const auto& point : floor.features.imgKeypoints) positions.push_back(point.pt);
            positionBytes += positions.capacity() * sizeof(cv::Point2f);
            if (floor.ownArt.size() != positions.size())
                Diagnostics::Record("layered-floor-index", "fallback=full-scene reason=missing-art-mask floor=" + floor.floorId);
            if (useFileStorage) {
                std::vector<cv::KeyPoint>().swap(floor.features.imgKeypoints);
                std::vector<cv::KeyPoint>().swap(floor.sampleFeatures.imgKeypoints);
            }
            for (auto row : floor.sourceRows) (*linkedRows)[row] = true;
            loaded.push_back(Entry{sceneId, kuroStateId, region, std::move(floor), index.transform,
                std::move(positions), toPack, linked ? linkedRows : nullptr});
        }
        Diagnostics::Record("layered-floor-index", "region=" + region + " scene=" + std::to_string(sceneId) +
            " kuroState=" + std::to_string(kuroStateId) + " floors=" + std::to_string(index.floors.size()) +
            " descriptorCap=" + std::to_string(kFloorDescriptorCap) +
            " positionBytes=" + std::to_string(positionBytes) +
            (linked ? " storage=pack-rows" : mapped ? " storage=mapped" : " storage=heap") +
            (loadError.empty() ? "" : " mappingError=" + loadError));
    }

    std::lock_guard lock(stateMutex);
    entries = std::make_shared<std::vector<Entry>>(std::move(loaded));
    ClearFloorLocked();
    transition = {};
    evidenceScene = 0;
    lastClassifyAt = lastAsyncSubmitAt = {};
    Diagnostics::Record("layered-floor-index", "stage=ready floors=" + std::to_string(entries->size()) +
        " packsSkipped=" + std::to_string(skipped) + " selectedPacks=" +
        std::to_string(ResourceSnapshotContext::Configured() ? selected.size() : 0));
}

// What this frame's vote says about one floor: how many of its matches came from art it draws
// itself, out of how many it got at all. Both tables are searched because Classify keeps them
// separate (see Classification::votes and ::ownVotes).
VoteSupport SupportOf(const LayeredFloors::Classification& classification, int layerId,
    const std::string& floorId) {
    VoteSupport support;
    for (const auto& vote : classification.votes) {
        if (vote.layerId == layerId && vote.floorId == floorId) { support.total = vote.matches; break; }
    }
    for (const auto& vote : classification.ownVotes) {
        if (vote.layerId == layerId && vote.floorId == floorId) { support.own = vote.ownMatches; break; }
    }
    if (support.total > 0) support.share = static_cast<double>(support.own) / support.total;
    return support;
}

static void ApplyMinimap(const ImageFeatureData& minimapFeatures, int sceneId, double mapX, double mapY,
    const LayeredFloors::Classification* prepared = nullptr,
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now(),
    cv::Point2d capturePosition = {}, bool continuous = false) {
    if (!prepared && minimapFeatures.imgDescriptors.empty()) return;

    // Cold start: no scene is known, so no position can be interpreted either. The minimap can
    // still say which floor's cave it is looking at, and that floor's footprint is somewhere to
    // point the localizer's sweep. Nothing is published from this - it is a search scope only.
    if (sceneId == 0) {
        // Pointers, not copies: a FloorEntry owns its descriptors, and once every floor in the
        // game is a candidate that copy was tens of megabytes per frame. `entries` is written
        // once by Install and never mutated afterwards, so referring into it is safe.
        std::vector<const Entry*> all;
        {
            std::lock_guard lock(stateMutex);
            if (entries->empty()) return;
            if (!prepared && lastClassifyAt.time_since_epoch().count() != 0 && now - lastClassifyAt < kMinimumInterval) return;
            lastClassifyAt = now;
            all.reserve(entries->size());
            for (const auto& entry : *entries) all.push_back(&entry);
        }
        std::vector<const LayeredFloors::FloorEntry*> floors;
        floors.reserve(all.size());
        for (const auto* entry : all) floors.push_back(&entry->floor);
        // The scope only has to pick the right cave, not confirm a position: a wrong guess
        // costs one bounded search that falls back to the global sweep anyway.
        // Every floor in the game is a candidate here and the answer only scopes a search, so the
        // capped sample is enough - see FloorEntry::sampleFeatures.
        //
        // Deliberately the TOTAL vote and not the own-art one that decides adoption further down:
        // the capped sample is thin, and this value never reaches `current` - a wrong scope costs
        // one wasted sweep, it cannot hide a marker. Asking for own-art evidence here would make the
        // cold start give up on the scoping hint inside a cave, which is the case it exists for.
        const auto classification = prepared ? *prepared : LayeredFloors::Classify(minimapFeatures, floors, 4, 1.5, 0.75f, 0.6f, true);
        std::lock_guard lock(stateMutex);
        if (!classification.identified) return;
        const auto found = std::find_if(all.begin(), all.end(), [&](const Entry* entry) {
            return entry->floor.floorId == classification.floorId;
        });
        if (found == all.end() || !(*found)->floor.hasCenter) return;
        const auto& scopeEntry = **found;
        if (scope.valid && scope.floorId == classification.floorId && scope.sceneId == scopeEntry.sceneId) return;
        scope.valid = true;
        scope.sceneId = scopeEntry.sceneId;
        scope.layerId = scopeEntry.floor.layerId;
        scope.floorId = scopeEntry.floor.floorId;
        scope.mapX = scopeEntry.floor.centerMapX;
        scope.mapY = scopeEntry.floor.centerMapY;
        Diagnostics::Record("layered-floor-scope", "scene=" + std::to_string(scope.sceneId) +
            " region=" + scopeEntry.regionId + " floor=" + scope.floorId + " name=" + scopeEntry.floor.floorName +
            " center=" + std::to_string(scope.mapX) + "," + std::to_string(scope.mapY) +
            " matches=" + std::to_string(classification.winnerMatches) +
            " runnerUp=" + std::to_string(classification.runnerUpMatches));
        return;
    }

    std::vector<const Entry*> candidates;
    // The floors the player's position can physically be in; the deciding vote below needs them
    // outside the lock as well.
    std::vector<const Entry*> inside;
    bool restricted = false;
    std::string containing;
    {
        std::lock_guard lock(stateMutex);
        // A scene is known again, so the cold-start scope has done its job.
        if (scope.valid) scope = Scope{};
        if (entries->empty()) return;
        const auto interval = current.active ? kMinimumInterval : kIdleInterval;
        if (!prepared && lastClassifyAt.time_since_epoch().count() != 0 && now - lastClassifyAt < interval) return;
        lastClassifyAt = now;
        // Keep scene order for diagnostic vote IDs even when a local comparison
        // decoded only the floors that contain this position.
        for (const auto& entry : *entries) {
            if (entry.sceneId != sceneId) continue;
            candidates.push_back(&entry);
            if (LayeredFloors::Contains(entry.floor, entry.transform, mapX, mapY)) inside.push_back(&entry);
        }
        restricted = !inside.empty();
        // A shared piece of ground belongs to both maps: 下层金库's 贵金属与艺术品藏区 draws the
        // plaza in front of the building by copying the surface pixels, so a player standing there
        // matches the floor's imagery and sits inside its footprint, yet the surface markers
        // around them (measured: one three units away) belong on screen. Nothing here can tell
        // which map the player means, so both are shown: the floor keeps its markers and the
        // surface's come back (MarkerRole::Normal), instead of guessing one and hiding the other.
        //
        // Where the layer drew its ground FROM the surface drawing, or where it sits above or
        // below the surface, the comparison says nothing: a floor only shares the surface's ground
        // if it is the one next to the surface AND its art is not a redrawing of the surface's own
        // (see LayeredFloors::SharesSurfaceGround - 星炬学院's 广场区 is the case that proved both
        // halves are needed, since its 73%-copied art made a plaza of the academy's own interior).
        bool onSharedGround = false;
        double sharedFraction = 0.0;
        const Entry* sharedEntry = nullptr;
        for (const auto& entry : *entries) {
            if (entry.sceneId != sceneId) continue;
            if (!LayeredFloors::SharesSurfaceGround(entry.floor)) continue;
            const double fraction = LayeredFloors::SharedFraction(entry.floor, entry.transform, mapX, mapY);
            if (fraction < kSharedGroundFraction) continue;
            onSharedGround = true;
            sharedFraction = fraction;
            sharedEntry = &entry;
            break;
        }
        sharedGroundFrames += onSharedGround ? 1 : -1;
        if (sharedGroundFrames > kSharedGroundFrames) sharedGroundFrames = kSharedGroundFrames;
        if (sharedGroundFrames < -kSharedGroundFrames) sharedGroundFrames = -kSharedGroundFrames;
        sharedGround = sharedGroundFrames >= kSharedGroundFrames;
        if (sharedGround != sharedGroundLogged) {
            sharedGroundLogged = sharedGround;
            Diagnostics::Record("layered-floor-shared", "scene=" + std::to_string(sceneId) +
                " shared=" + std::to_string(sharedGround) +
                " fraction=" + std::to_string(sharedFraction) +
                " floor=" + (sharedEntry == nullptr ? current.floorId : sharedEntry->floor.floorId) +
                " region=" + (sharedEntry == nullptr ? std::string("?") : sharedEntry->regionId) +
                " copiedFraction=" + std::to_string(sharedEntry == nullptr ? 0.0 : sharedEntry->floor.copiedFraction));
        }
        // Carried on the snapshot so the marker roles can see it; a stale flag is impossible
        // because the assignment happens before the floor is adopted below, in the same call.
        current.sharedGround = sharedGround;
        for (const auto* entry : inside) {
            if (!containing.empty()) containing += " ";
            containing += entry->floor.floorId;
        }
    }
    if (candidates.empty()) return;

    std::vector<const LayeredFloors::FloorEntry*> floors;
    floors.reserve(candidates.size());
    for (const auto* entry : candidates) floors.push_back(&entry->floor);
    // Without a surface index retain the full-scene comparison as a control.
    const auto classification = prepared ? *prepared : LayeredFloors::Classify(minimapFeatures, floors, 4, 2.0);

    const auto contained = [&](const std::string& floorId) {
        return std::any_of(inside.begin(), inside.end(), [&](const Entry* entry) {
            return entry->floor.floorId == floorId;
        });
    };
    // The floor the imagery names has to be one the player can physically be standing in: a cave
    // whose art the position is outside of is the cave BELOW the player, not the one they are in.
    const bool winnerContained = contained(classification.floorId);
    // A near-tie is no longer a decision here - the 2x lead is what says the frame is a cave frame -
    // but 下层金库's 贵金属与艺术品藏区 is four floors of one marble hall voting 12/10/5/4, where the
    // lead never comes. Such a frame still counts when the tie is between floors that share the
    // player's position and there is a real match count behind it: "the only candidate won" is not
    // evidence, and on the surface above a cave the tie is between the cave's floors and the one
    // the position points at (the field log's 21/21/18 in 入口 while standing in 一层).
    std::vector<std::string> equivalent;
    // `ownDominant` is the veto that keeps a surface frame out of BOTH paths: the floor the vote
    // named has to have been named by art it draws itself, not by the surface base plate every
    // co-located floor carries. See Classification::ownDominant for the measurements.
    bool adopted = classification.identified && winnerContained && classification.ownDominant;
    if (!adopted && restricted && winnerContained && classification.winnerMatches >= kNearTieMatches &&
        classification.ownDominant) {
        const bool tieIsLocal = std::all_of(classification.votes.begin(), classification.votes.end(),
            [&](const LayeredFloors::FloorVote& vote) {
                return vote.matches == 0 ||
                    vote.matches * kIndistinguishableFactor < classification.winnerMatches ||
                    contained(vote.floorId);
            });
        if (tieIsLocal) adopted = true;
    }
    if (adopted && restricted) {
        for (const auto& vote : classification.votes) {
            if (vote.matches == 0 ||
                vote.matches * kIndistinguishableFactor < classification.winnerMatches) continue;
            if (contained(vote.floorId)) equivalent.push_back(vote.floorId);
        }
    }

    std::lock_guard lock(stateMutex);
    const bool sameFloor = current.active && classification.floorId == current.floorId;
    // Overlap is symmetric. A winner in the held group, or a new group
    // containing the held floor, should not flip every marker in a shared hall.
    const auto inGroup = [&](const std::string& floor) {
        return std::find(current.equivalentFloorIds.begin(), current.equivalentFloorIds.end(), floor) !=
               current.equivalentFloorIds.end();
    };
    const bool equivalentToCurrent = current.active && (inGroup(classification.floorId) ||
        std::any_of(equivalent.begin(), equivalent.end(), [&](const std::string& floor) {
            return floor == current.floorId || inGroup(floor);
        }));
    bool confirmed = false;
    if (classification.local) {
        const auto oldPhase = transition.State();
        const auto support = SupportOf(classification, current.layerId, current.floorId);
        const bool openWinner = std::any_of(inside.begin(), inside.end(), [&](const Entry* entry) {
            return entry->floor.floorId == classification.floorId && entry->floor.openToSurface;
        });
        const bool sharedOrOpen = current.sharedGround || current.openToSurface || openWinner;
        const bool keep = continuous && current.active && !current.uncertain && !sharedOrOpen &&
            contained(current.floorId);
        const bool checkAlignment = current.active && !sharedOrOpen && winnerContained &&
            current.layerId == classification.layerId && (sameFloor || support.total <= 1);
        const bool aligned = checkAlignment && LayeredFloors::Local::AlignedLead(classification,sameFloor);
        // A doorway tied with the ground is never decisive. Require both
        // rankings to agree before giving the tie any extra weight.
        const bool doorway = !current.active && !sharedOrOpen && adopted && classification.identified &&
            classification.winnerOwnMatches == classification.surfaceMatches &&
            LayeredFloors::Local::AlignedWinner(classification) &&
            classification.votes.front().alignedOwn >= 2*classification.surfaceMatches &&
            classification.votes.front().aligned >= classification.winnerMatches;
        const auto action = transition.Observe({classification.floorId, adopted, sameFloor || equivalentToCurrent,
            current.active, keep || (support.total > 0 && support.share >= kRetainOwnShare),
            sharedOrOpen, classification.winnerMatches,
            classification.winnerOwnMatches, classification.runnerUpMatches, classification.surfaceMatches,
            winnerContained && current.layerId == classification.layerId,
            aligned, checkAlignment && !sameFloor && !aligned &&
                LayeredFloors::Local::AlignedLead(classification,false,true), doorway}, now);
        if (oldPhase != transition.State() || transition.Strength()) {
            Diagnostics::Record("layered-environment", "scene=" + std::to_string(sceneId) +
                " phase=" + transition.Name() + " current=" + current.floorId +
                " winner=" + classification.floorId + " own=" + std::to_string(classification.winnerOwnMatches) +
                " total=" + std::to_string(classification.winnerMatches) +
                " next=" + std::to_string(classification.runnerUpMatches) +
                " surface=" + std::to_string(classification.surfaceMatches) +
                " aligned=" + std::to_string(aligned) + " continuous=" + std::to_string(keep) +
                " strength=" + std::to_string(transition.Strength()));
        }
        if (action == LayerTransition::Action::ConfirmSurface || action == LayerTransition::Action::Forget) {
            Diagnostics::Record("layered-floor-change", "scene=" + std::to_string(sceneId) +
                " floor=cleared previous=" + current.floorId + " reason=" +
                (action == LayerTransition::Action::ConfirmSurface ? "surface-confirmed" : "evidence-expired"));
            ClearFloorLocked();
            return;
        }
        if (action == LayerTransition::Action::ShowAlternatives && !current.uncertain) {
            current.uncertain = true;
            ++current.revision;
        }
        confirmed = action == LayerTransition::Action::ConfirmFloor;
        // Only direct floor evidence can establish a reference. A fresh vote
        // for the surface or another floor invalidates it immediately.
        if (sharedOrOpen || current.uncertain || !contained(current.floorId) ||
            classification.surfaceMatches >= 3 || (!sameFloor && classification.winnerMatches >= 3))
            floorReference.reset();
        if (confirmed && !sharedOrOpen && (sameFloor || !equivalentToCurrent) && classification.identified &&
            classification.winnerOwnMatches >= 2 && classification.winnerOwnMatches > classification.surfaceMatches &&
            FloorReference::Usable(minimapFeatures)) {
            floorReference = std::make_shared<FloorReference>(minimapFeatures,capturePosition,now);
        }
        if (confirmed && current.uncertain) { current.uncertain = false; ++current.revision; }
        pendingFloorId = transition.Pending();
        pendingCount = transition.Strength();
        adopted = confirmed;
    }
    if (adopted) {
        unknownCount = 0;
        if (sameFloor || equivalentToCurrent) {
            pendingFloorId.clear();
            pendingCount = 0;
            // The group exists to stop the display flickering while the votes are close (12/10),
            // not to keep floors lumped together once a clear lead says otherwise. Both changes
            // are debounced, because the votes have two regimes: a clear frame reads 14 vs 4,
            // while one taken against a blank wall reads 1 vs 1 and would otherwise pull its two
            // floors into the group on its own - the "everything is one layer" the user saw now
            // and then. Growing therefore needs kGroupGrowFrames close frames in a row, and
            // shrinking needs kGroupResetFrames decisive ones.
            const bool decisive = classification.winnerMatches >=
                2 * std::max(classification.runnerUpMatches, 1) && classification.winnerMatches >= 4;
            bool applyGroup = false;
            if (decisive) {
                // Decrement rather than reset the other counter: the two regimes alternate (the log
                // shows 7 vs 1, then 4 vs 3, then 14 vs 4), so a strict run of five decisive frames
                // never happened and the group stayed open for minutes. A close frame now only
                // delays the collapse instead of cancelling it.
                closeStreak = std::max(0, closeStreak - 1);
                if (++decisiveStreak >= kGroupResetFrames) {
                    current.equivalentFloorIds = equivalent;
                    decisiveStreak = 0;
                    applyGroup = false;   // the collapsed set is already the group
                }
            }
            else {
                decisiveStreak = std::max(0, decisiveStreak - 1);
                if (++closeStreak >= kGroupGrowFrames) {
                    closeStreak = 0;
                    applyGroup = true;
                }
            }
            // Merge instead of replace: the set comes from noisy votes, so a frame that separates
            // them once must not shrink the group back and make the display flip again.
            if (applyGroup) {
                for (const auto& floor : equivalent) {
                    if (std::find(current.equivalentFloorIds.begin(), current.equivalentFloorIds.end(), floor) ==
                        current.equivalentFloorIds.end()) current.equivalentFloorIds.push_back(floor);
                }
            }
            if (std::find(current.equivalentFloorIds.begin(), current.equivalentFloorIds.end(),
                current.floorId) == current.equivalentFloorIds.end()) {
                current.equivalentFloorIds.push_back(current.floorId);
            }
        }
        else if (!confirmed) {
            if (classification.floorId == pendingFloorId) ++pendingCount;
            else {
                pendingFloorId = classification.floorId;
                pendingCount = 1;
            }
        }
        if ((confirmed || pendingCount >= kSwitchFrames) && !sameFloor && !equivalentToCurrent) {
            const auto found = std::find_if(candidates.begin(), candidates.end(), [&](const Entry* entry) {
                return entry->floor.floorId == classification.floorId;
            });
            const Entry* entry = found == candidates.end() ? nullptr : *found;
            current.active = true;
            current.sceneId = sceneId;
            current.kuroStateId = entry == nullptr ? 0 : entry->kuroStateId;
            current.floorId = classification.floorId;
            current.level = entry == nullptr ? LayeredFloors::FloorLevel(classification.floorId) : entry->floor.level;
            current.layerId = entry == nullptr ? LayeredFloors::FloorLayerId(classification.floorId) : entry->floor.layerId;
            current.heightDirection = entry == nullptr ? 1 : entry->floor.heightDirection;
            current.heightRank = entry == nullptr ? 0 : entry->floor.heightRank;
            // Whether this floor's map is open to the surface decides what RoleFor suppresses for
            // as long as the floor is held; it travels with the floor, not with the scene.
            current.openToSurface = entry != nullptr && entry->floor.openToSurface;
            current.equivalentFloorIds = equivalent;
            ++current.revision;
            pendingFloorId.clear();
            pendingCount = 0;
            Diagnostics::Record("layered-floor-change", "scene=" + std::to_string(sceneId) +
                " region=" + (entry == nullptr ? std::string("?") : entry->regionId) +
                " floor=" + current.floorId +
                " name=" + (entry == nullptr ? std::string("?") : entry->floor.floorName) +
                " matches=" + std::to_string(classification.winnerMatches) +
                " runnerUp=" + std::to_string(classification.runnerUpMatches) +
                " ownMatches=" + std::to_string(classification.winnerOwnMatches) +
                " ownRunnerUp=" + std::to_string(classification.runnerUpOwnMatches) +
                " heightDirection=" + std::to_string(current.heightDirection) +
                " heightRank=" + std::to_string(current.heightRank) +
                " open=" + std::to_string(current.openToSurface) +
                " equivalent=[" + JoinFloors(equivalent) + "]");
        }
    }
    else if (!classification.local) {
        pendingFloorId.clear();
        pendingCount = 0;
        ++unknownCount;
        // The imagery alone is not decisive: at some spots inside 眠龙庭·上层 the correct floor
        // scores 4-11 against a threshold of 10 while surface frames reach 6, so requiring a
        // fresh identification every few seconds made the state flicker on and off. Once a
        // floor is known, it is kept for as long as the player is standing in that floor's
        // cave; leaving the cave (or a position jump) is what ends it.
        const auto active = std::find_if(entries->begin(), entries->end(), [&](const Entry& entry) {
            return entry.floor.floorId == current.floorId && entry.sceneId == current.sceneId;
        });
        const bool stillInside = current.active && active != entries->end() &&
            LayeredFloors::Contains(active->floor, active->transform, mapX, mapY);
        // ... and "standing in that floor's cave" cannot be read off the footprint, because the
        // surface ABOVE a cave shares the coordinate: the player who walked out of 天槎空间站's
        // 实验舱段一区 onto the snow above it is still inside every one of that map's footprints.
        // The vote is what tells the two apart, and this is the same measurement the adoption veto
        // uses (see kRetainOwnShare): while the frame still looks like the floor's own art the floor
        // is kept, however weak the identification is, and once it stops looking like it the floor is
        // dropped even with the position unchanged.
        const auto support = SupportOf(classification, current.layerId, current.floorId);
        const bool stillSupported = support.total > 0 && support.share >= kRetainOwnShare;
        if (current.active && unknownCount >= kClearFrames && (!stillInside || !stillSupported)) {
            const auto previous = current.floorId;
            current = Snapshot{};
            decisiveStreak = 0;
            closeStreak = 0;
            sharedGroundFrames = 0;
            sharedGround = false;
            sharedGroundLogged = false;
            outsideFootprintSince = std::chrono::steady_clock::time_point{};
            ++current.revision;
            Diagnostics::Record("layered-floor-change", "scene=" + std::to_string(sceneId) +
                " floor=cleared previous=" + previous + " unknownFrames=" + std::to_string(unknownCount) +
                " reason=" + (stillInside ? "unsupported" : "left-footprint") +
                " ownShare=" + std::to_string(support.share) +
                " own=" + std::to_string(support.own) + " total=" + std::to_string(support.total));
        }
    }

    // Periodic evidence line so a session log shows what the classifier saw, not just what
    // it decided: the vote table is what makes a wrong decision diagnosable after the fact.
    if (now - lastReportAt >= std::chrono::seconds(5)) {
        lastReportAt = now;
        // This frame's support for the floor being held, which is what ends it now that the
        // footprint cannot tell "inside the cave" from "on the surface above it".
        const auto activeSupport = SupportOf(classification, current.layerId, current.floorId);
        Diagnostics::Record("layered-floor", "scene=" + std::to_string(sceneId) +
            " active=" + std::to_string(current.active) + " floor=" + (current.floorId.empty() ? "-" : current.floorId) +
            " open=" + std::to_string(current.openToSurface) +
            " restricted=" + std::to_string(restricted) + " containing=[" + containing + "]" +
            " identified=" + std::to_string(classification.identified) +
            " ownDominant=" + std::to_string(classification.ownDominant) +
            " ownFloor=" + (classification.ownFloorId.empty() ? std::string("-") : classification.ownFloorId) +
            " adopted=" + std::to_string(adopted) +
            " winnerContained=" + std::to_string(winnerContained) +
            " decisiveStreak=" + std::to_string(decisiveStreak) +
            " closeStreak=" + std::to_string(closeStreak) +
            " equivalent=[" + JoinFloors(current.equivalentFloorIds) + "]" +
            " activeOwn=" + std::to_string(activeSupport.own) +
            " activeTotal=" + std::to_string(activeSupport.total) +
            " activeShare=" + std::to_string(activeSupport.share) +
            " winner=" + std::to_string(classification.winnerMatches) +
            " runnerUp=" + std::to_string(classification.runnerUpMatches) +
            " ownWinner=" + std::to_string(classification.winnerOwnMatches) +
            " ownShare=" + std::to_string(classification.winnerOwnShare) +
            " ownRunnerUp=" + std::to_string(classification.runnerUpOwnMatches) +
            " votes=[" + VoteSummary(classification.votes, candidates, false) + "]" +
            " ownVotes=[" + VoteSummary(classification.ownVotes, candidates, true) + "]");
    }
}

void ObserveMinimap(const ImageFeatureData& features, int scene, double x, double y) {
    ApplyMinimap(features, scene, x, y);
}

// Called after the overlay and localization threads have exited. Leave the
// index intact if a cancelled classifier still has its own immutable reference.
void ReleaseSessionPages() {
    std::lock_guard lock(stateMutex);
    floorReference.reset();
    if (entries.use_count() != 1) {
        Diagnostics::Record("floor-session-idle", "skipped=active-readers");
        return;
    }
    std::map<cv::UMatData*, std::vector<cv::Mat*>> groups;
    for (auto& entry : *entries) {
        for (auto* view : {&entry.floor.features.imgDescriptors, &entry.floor.sampleFeatures.imgDescriptors})
            if (MappedDescriptorStorage::IsMapped(*view)) groups[view->u].push_back(view);
    }
    size_t reopened = 0;
    for (auto& [data, views] : groups) {
        std::string error;
        if (MappedDescriptorStorage::ReopenIdleViews(views, error)) reopened += data->size;
        else Diagnostics::Record("floor-session-idle-error", error);
    }
    Diagnostics::Record("floor-session-idle", "sections=" + std::to_string(groups.size()) +
        " reopenedLogicalBytes=" + std::to_string(reopened));
}

void CancelPending() {
    classifier.Cancel();
    std::lock_guard lock(stateMutex);
    floorReference.reset();
    lastAsyncSubmitAt = {};
}

namespace {
bool NeedsMinimapClassificationLocked(int scene, double x, double y) {
    if (entries->empty()) return false;
    // 冷启动未知场景、当前已激活楼层或处于共享地面时，必须保持分类运行。
    if (scene == 0 || current.active || current.sharedGround) return true;
    for (const auto& entry : *entries) {
        if (entry.sceneId == scene && LayeredFloors::Contains(entry.floor, entry.transform, x, y)) {
            return true;
        }
    }
    return false;
}

bool TryQueueMinimap(const ImageFeatureData& features, int scene, std::uint64_t session, std::uint64_t generation, double x, double y,
    bool checkCoverage, std::shared_ptr<const RuntimeFeatureResources> resources = {},
    std::chrono::steady_clock::time_point capturedAt = {}, const cv::Mat& normalized = {}) {
    if (features.imgDescriptors.empty() || !classifier.CanSubmit()) return false;
    const auto now = std::chrono::steady_clock::now();
    ClassificationRequest request;
    {
        std::lock_guard lock(stateMutex);
        const auto interval = scene && resources ? transition.Interval(current.uncertain) :
            (scene == 0 || current.active ? kMinimumInterval : kIdleInterval);
        if (entries->empty() || (lastAsyncSubmitAt.time_since_epoch().count() != 0 && now - lastAsyncSubmitAt < interval)) return false;
        if (checkCoverage && !NeedsMinimapClassificationLocked(scene, x, y)) {
            floorReference.reset();
            transition = {};
            return false;
        }
        request.index = entries;
        if (scene && evidenceScene == scene && evidenceSession == session && evidenceGeneration == generation) {
            request.reference = floorReference;
            request.enclosedLayer = EnclosedLayer(scene);
            if (request.enclosedLayer) request.heldFloor = current.floorId;
        }
    }
    request.resources = std::move(resources);
    if (request.enclosedLayer && request.resources && normalized.size() == cv::Size(184,184) &&
        (normalized.type() == CV_8UC3 || normalized.type() == CV_8UC4))
        request.normalized = normalized.clone();
    if (request.resources && scene) request.features.imgKeypoints = features.imgKeypoints;
    request.features.imgDescriptors = features.imgDescriptors.clone();
    request.x = x; request.y = y; request.submittedAt = now;
    request.capturedAt = capturedAt == std::chrono::steady_clock::time_point{} ? now : capturedAt;
    request.scene = scene; request.session = session; request.generation = generation;
    request.beforeCompute = beforeAsyncClassifyForTest;
    if (!classifier.Submit(std::move(request))) return false;
    lastAsyncSubmitAt = now;
    return true;
}
} // namespace

bool NeedsMinimapClassification(int scene, double x, double y) {
    std::lock_guard lock(stateMutex);
    return NeedsMinimapClassificationLocked(scene, x, y);
}

bool QueueMinimap(const ImageFeatureData& features, int scene, std::uint64_t session, std::uint64_t generation, double x, double y) {
    return TryQueueMinimap(features, scene, session, generation, x, y, false);
}

bool QueueMinimapIfNeeded(const ImageFeatureData& features, int scene, std::uint64_t session, std::uint64_t generation,
    double x, double y, std::shared_ptr<const RuntimeFeatureResources> resources,
    std::chrono::steady_clock::time_point capturedAt, const cv::Mat& normalized) {
    return TryQueueMinimap(features, scene, session, generation, x, y, true, std::move(resources), capturedAt, normalized);
}

bool ConsumeMinimap(int scene, double x, double y, std::uint64_t session, std::uint64_t generation) {
    ClassificationResult result;
    std::string error;
    if (!classifier.Take(result, error)) return false;
    if (!error.empty()) {
        Diagnostics::Record("layered-floor-async", "stage=failed error=" + error);
        return false;
    }
    const auto& source = result.source;
    bool valid;
    {
        std::lock_guard lock(stateMutex);
        valid = source.index == entries && source.scene == scene && source.session == session && source.generation == generation &&
            (!result.center.used || (source.enclosedLayer == EnclosedLayer(scene) && source.heldFloor == current.floorId));
    }
    bool samePositionEvidence = true;
    if (valid && scene != 0) {
        if (result.classification.local && std::hypot(x-source.x, y-source.y) > 32.) samePositionEvidence = false;
        for (const auto& entry : *source.index) {
            if (entry.sceneId != scene) continue;
            if (LayeredFloors::Contains(entry.floor, entry.transform, source.x, source.y) !=
                LayeredFloors::Contains(entry.floor, entry.transform, x, y)) { samePositionEvidence = false; break; }
            if (LayeredFloors::SharesSurfaceGround(entry.floor) &&
                (LayeredFloors::SharedFraction(entry.floor, entry.transform, source.x, source.y) >= kSharedGroundFraction) !=
                (LayeredFloors::SharedFraction(entry.floor, entry.transform, x, y) >= kSharedGroundFraction)) {
                samePositionEvidence = false; break;
            }
        }
    }
    valid = valid && samePositionEvidence;
    Diagnostics::Record("layered-floor-async", "stage=" + std::string(valid ? "consume" : "discard") +
        " local=" + std::to_string(result.classification.local) +
        " rows=" + std::to_string(result.classification.localRows) +
        " surfaceRows=" + std::to_string(result.classification.surfaceRows) +
        " scene=" + std::to_string(source.scene) + " session=" + std::to_string(source.session) +
        " generation=" + std::to_string(source.generation) + " computeMs=" + std::to_string(result.computeMs) +
        " positionEvidenceChanged=" + std::to_string(!samePositionEvidence) +
        " centerTried=" + std::to_string(result.center.attempted) +
        " centerUsed=" + std::to_string(result.center.used) +
        " outerHits=" + std::to_string(result.center.outerHits) +
        " retryHits=" + std::to_string(result.center.retryHits) +
        " submitToConsumeMs=" + std::to_string(std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - source.submittedAt).count()));
    if (!valid) return false;
    {
        std::lock_guard lock(stateMutex);
        if (evidenceSession != session || evidenceGeneration != generation) {
            transition = {};
            pendingFloorId.clear();
            pendingCount = unknownCount = 0;
            floorReference.reset();
            evidenceSession = session;
            evidenceGeneration = generation;
        }
        result.continuous = result.continuous && source.reference == floorReference;
    }
    // Only the localization thread commits. Do not combine an old image with new containment
    // or shared-ground evidence: movement within the same evidence region remains admissible.
    ApplyMinimap(source.features, scene, x, y, &result.classification, source.capturedAt,
        {source.x,source.y}, result.continuous);
    return true;
}

void SetBeforeAsyncClassifyForTest(std::function<void()> callback) {
    beforeAsyncClassifyForTest = std::move(callback);
}
void WaitAsyncForTest() {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!classifier.HasResult() && !classifier.CanSubmit()) {
        if (std::chrono::steady_clock::now() > until) throw std::runtime_error("async classification test timed out");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

Scope ScopeHint() {
    std::lock_guard lock(stateMutex);
    return scope;
}

static void ObservePositionAt(int sceneId, double mapX, double mapY, std::chrono::steady_clock::time_point now) {
    std::lock_guard lock(stateMutex);
    if (entries->empty()) return;
    if (sceneId > 0 && evidenceScene != sceneId) {
        if ((current.active && sceneId != current.sceneId) || evidenceScene != 0) ClearFloorLocked();
        transition = {};
        evidenceScene = sceneId;
        lastAsyncSubmitAt = {};
    }
    if (!current.active || sceneId == 0 || sceneId != current.sceneId) {
        outsideFootprintSince = std::chrono::steady_clock::time_point{};
        return;
    }
    const auto active = std::find_if(entries->begin(), entries->end(), [&](const Entry& entry) {
        return entry.floor.floorId == current.floorId && entry.sceneId == current.sceneId;
    });
    if (active == entries->end()) {
        outsideFootprintSince = std::chrono::steady_clock::time_point{};
        return;
    }
    if (LayeredFloors::Contains(active->floor, active->transform, mapX, mapY)) {
        outsideFootprintSince = std::chrono::steady_clock::time_point{};
        return;
    }
    if (outsideFootprintSince.time_since_epoch().count() == 0) { outsideFootprintSince = now; return; }
    if (now - outsideFootprintSince < kLeftFootprintFor) return;
    const auto previous = current.floorId;
    ClearFloorLocked();
    transition = {};
    Diagnostics::Record("layered-floor-change", "scene=" + std::to_string(sceneId) +
        " floor=cleared previous=" + previous + " reason=left-footprint map=" +
        std::to_string(mapX) + "," + std::to_string(mapY));
}

void ObservePosition(int sceneId, double mapX, double mapY) {
    ObservePositionAt(sceneId, mapX, mapY, std::chrono::steady_clock::now());
}

#ifdef IMAO_VISUAL_REGRESSION
bool ReplayVoteDue(double seconds) {
    using namespace std::chrono;
    const auto now = steady_clock::time_point{} + hours(1) + microseconds(std::llround(seconds * 1e6));
    return now - lastClassifyAt >= transition.Interval(current.uncertain);
}
nlohmann::json ReplayMinimap(const ImageFeatureData& query, int scene, double x, double y, double seconds,
    const RuntimeFeatureResources& resources, const cv::Mat& normalized) {
    using namespace std::chrono;
    if (entries->empty()) throw std::runtime_error("no floor index in replay snapshot");
    const auto now = steady_clock::time_point{} + hours(1) + microseconds(std::llround(seconds * 1e6));
    ObservePositionAt(scene, x, y, now);
    const auto before = lastClassifyAt;
    const auto start = steady_clock::now();
    LayeredFloors::Classification c;
    bool continuous = false;
    CenterProbe center;
    if (!query.imgDescriptors.empty() && ReplayVoteDue(seconds) &&
        NeedsMinimapClassification(scene, x, y)) {
        c = ClassifyWithCenter(query,*entries,scene,x,y,&resources,EnclosedLayer(scene),current.floorId,normalized,center);
        continuous = FollowsFloor(floorReference,query,c,scene,{x,y},now);
        ApplyMinimap(query, scene, x, y, &c, now, {x,y},continuous);
    }
    return {{"sampled", before != lastClassifyAt}, {"ms", duration<double,std::milli>(steady_clock::now()-start).count()},
        {"winner",c.floorId},{"hits",c.winnerMatches},{"own",c.winnerOwnMatches},{"next",c.runnerUpMatches},
        {"centerTried",center.attempted},{"centerUsed",center.used},
        {"outerHits",center.outerHits},{"retryHits",center.retryHits},
        {"aligned",c.votes.empty() ? 0 : c.votes.front().aligned},
        {"alignedOwn",c.votes.empty() ? 0 : c.votes.front().alignedOwn},{"continuityMatch",continuous},
        {"surface",c.surfaceMatches},{"groundRows",c.surfaceRows},{"rows",c.localRows},{"local",c.local},
        {"floor",current.floorId}, {"phase",transition.Name()}, {"uncertain",current.uncertain},
        {"pending",pendingFloorId}, {"count",pendingCount},
        {"unknown",unknownCount}, {"shared",current.sharedGround}, {"open",current.openToSurface}};
}
#endif

Snapshot Read() {
    std::lock_guard lock(stateMutex);
    return current;
}

namespace {

// A surface marker - one with no floor, or the entrance marker that stands on the surface above a
// layered map - while a floor is known. It normally hides, but it belongs on screen wherever the
// two maps are really the same place: ground the layer copied from the surface (see
// LayeredFloors::SharedFraction), or a whole map that is open to the surface, where the floor the
// player stands on IS the surface seen from higher up (星炬学院 - see
// LayeredFloors::FloorEntry::openToSurface).
MarkerRole SurfaceRole(const Snapshot& state) {
    return state.sharedGround || state.openToSurface ? MarkerRole::Normal : MarkerRole::Hidden;
}

} // namespace

MarkerRole RoleFor(const ItemDatas& item) {
    return RoleFor(item, Read());
}

MarkerRole RoleFor(const ItemDatas& item, const Snapshot& state) {
    if (!state.active || state.uncertain) return MarkerRole::Normal;
    // The marker carries the Kuro state (World = 8); the state holds that same field. Keeping
    // the two id spaces apart is what makes this check meaningful - comparing it against the
    // runtime scene id matched nothing and silently skipped every layered rule.
    if (item.layer.stateId != 0 && state.kuroStateId != 0 && item.layer.stateId != state.kuroStateId) {
        return MarkerRole::Normal;
    }

    // The two fields mean different things, which is easy to get backwards: the point's
    // `floorId` names the LAYERED MAP ("1" = 叩天关, "48" = 元林再生舱) and its `level` names
    // the floor inside that map ("-2/1"). The classifier reports the floor id.
    const auto& mapId = item.layer.floorId;
    const auto& floorId = item.layer.level;
    if (mapId.empty() || floorId.empty()) return SurfaceRole(state); // plain surface collectible
    const int level = LayeredFloors::FloorLevel(floorId);
    // An entrance marker ("-1000000/1") and a floor-less point ("0") sit on the surface.
    if (level == 0 || level <= -1000000) return SurfaceRole(state);
    if (floorId == state.floorId) return MarkerRole::Current;
    // A floor the imagery cannot separate from the current one is not "above" or "below": it is
    // another candidate for where the player is standing, so it draws as the current floor.
    if (std::find(state.equivalentFloorIds.begin(), state.equivalentFloorIds.end(), floorId) !=
        state.equivalentFloorIds.end()) return MarkerRole::Current;

    // What the index knows about the marker's own floor: where it sits (for above/below) and
    // whether its map is open to the surface. One locked lookup for both, and a pointer into
    // `entries` is safe for the same reason the classifier uses one - it is written once by
    // Install and never mutated afterwards.
    const LayeredFloors::FloorEntry* markerFloor = nullptr;
    {
        std::lock_guard lock(stateMutex);
        for (const auto& entry : *entries) {
            if (entry.floor.floorId == floorId) { markerFloor = &entry.floor; break; }
        }
    }
    // A point of an OPEN map is a surface point: it is drawn on the surface map, so an enclosed
    // floor hides it exactly as it hides the surface's own markers.
    const bool markerOnOpenMap = markerFloor != nullptr && markerFloor->openToSurface;

    if (LayeredFloors::FloorLayerId(floorId) != state.layerId) {
        // Another layered map. On open ground nothing is suppressed, so its points stay on screen
        // too - the player is standing on the surface, just higher up.
        if (markerOnOpenMap) return SurfaceRole(state);
        return state.openToSurface ? MarkerRole::Normal : MarkerRole::Hidden;
    }
    // Same map, another floor. Which way the level runs is a property of the layered map, not of
    // the code: 叩天关's 上层(-1) sits above 下层(-3), while 下层金库's 1楼(-1) sits below 4楼(-4).
    // Assuming the first convention marked the floors above a player standing on 1楼 as below them.
    //
    // The rank, where the floor's name states one, is preferred to the level: a level does not
    // always follow the height (黯原's 虚妄摇篮 is 二层 at the bottom, 入口 in the middle, 一层 on
    // top), and a single direction can never express that. Openness does not change this: the
    // floors of an open map are still different heights, so they keep their direction.
    const int markerRank = markerFloor == nullptr ? 0 : markerFloor->heightRank;
    const int comparison = LayeredFloors::HeightComparison(state.heightRank, state.level, markerRank, level,
        state.heightDirection);
    return comparison < 0 ? MarkerRole::Below : MarkerRole::Above;
}

void Reset() {
    CancelPending();
    std::lock_guard lock(stateMutex);
    entries = std::make_shared<std::vector<Entry>>();
    evidenceScene = 0;
    floorReference.reset();
    evidenceSession = evidenceGeneration = 0;
    transition = {};
    current = Snapshot{};
    scope = Scope{};
    pendingFloorId.clear();
    pendingCount = 0;
    unknownCount = 0;
    lastClassifyAt = std::chrono::steady_clock::time_point{};
    lastReportAt = std::chrono::steady_clock::time_point{};
    sharedGroundFrames = 0;
    sharedGround = false;
    sharedGroundLogged = false;
    outsideFootprintSince = std::chrono::steady_clock::time_point{};
}

void SetForTest(const Snapshot& snapshot) {
    std::lock_guard lock(stateMutex);
    current = snapshot;
    outsideFootprintSince = std::chrono::steady_clock::time_point{};
}

void SetEntriesForTest(int sceneId, std::vector<LayeredFloors::FloorEntry> floors,
    LayeredFloors::Transform transform) {
    std::vector<Entry> loaded;
    loaded.reserve(floors.size());
    for (auto& floor : floors) {
        Entry entry;
        entry.sceneId = sceneId;
        entry.kuroStateId = sceneId;   // one scene in these tests, so the two spaces coincide
        entry.regionId = "test";
        for (const auto& point : floor.features.imgKeypoints) entry.positions.push_back(point.pt);
        entry.floor = std::move(floor);
        entry.transform = transform;
        loaded.push_back(std::move(entry));
    }
    std::lock_guard lock(stateMutex);
    entries = std::make_shared<std::vector<Entry>>(std::move(loaded));
    outsideFootprintSince = std::chrono::steady_clock::time_point{};
}

} // namespace LayeredMap






