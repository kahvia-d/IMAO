#pragma once

#include "Match/FeatureMatch.h"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// Which floor of a layered map ("分层地图") the player is standing in.
//
// V2 identifies floor rows in the regional localization IMF. V1 stores a second
// set of descriptors per floor, which remains supported for existing packs.
//
// The index is optional. A pack without one is not an error: callers simply keep treating
// every layered marker the same way they do today.
namespace LayeredFloors {

/// One tile of a floor, with a coarse "the player is standing inside this floor's cave" mask:
/// the overlay's alpha downsampled to a gridSize x gridSize bit grid, packed as hex.
struct FloorTile {
    int x = 0;
    int y = 0;
    std::string occupancy; // gridSize*gridSize bits, big-endian nibbles, row-major
    /// Same layout, but set where the layer reused the surface tile's own pixels instead of
    /// drawing its own art. A layered map can take a piece of the surface as its own ground -
    /// 下层金库's 贵金属与艺术品藏区 draws the plaza in front of the building by copying it - and
    /// a player standing there is on the surface, not inside the layer, even though the layer's
    /// art covers the spot and its imagery matches. Empty on an index built before this grid
    /// existed, which simply means "nothing is shared".
    std::string shared;
};

/// The index's coordinate transform, needed to turn a runtime map coordinate into a tile
/// pixel so the occupancy grids can be queried.
struct Transform {
    double originX = 0.0;
    double originY = 0.0;
    double scale = 1.0;
    double virtualMapSize = 850.0;
    double tileSize = 1024.0;
    int gridSize = 64;
};

struct FloorEntry {
    // The layered map this floor belongs to (the denominator of floorId): 叩天关 is 1,
    // 环木阙 2, 眠龙庭 3. Two different layered maps can occupy the same tile coordinate,
    // which is why "above/below" only means anything inside one of them.
    int layerId = 0;
    std::string floorId;   // "-1/1"
    std::string layerName; // "叩天关"
    std::string floorName; // "叩天关·上层"
    int level = 0;         // "-1": lower (more negative) is deeper
    /// +1 when a bigger level is higher, -1 when the level runs the other way. Upstream uses two
    /// naming conventions and their levels run opposite ways (see LayerHeightDirection), so the
    /// above/below markers must not assume one of them.
    int heightDirection = 1;
    /// Where the floor sits inside its layered map, ascending with height; bigger is higher.
    ///
    /// Read off the floor's NAME (AssignHeightRanks) and preferred over `level * heightDirection`,
    /// because a level does not always follow the height: 黯原's 虚妄摇篮 is 二层 (-3) at the
    /// bottom, 入口 (-1) in the middle and 一层 (-2) on top. Floors whose names state nothing keep
    /// the level comparison, which is what the whole game used before the names were read.
    int heightRank = 0;
    /// True when this floor is open to the surface ("开放分层地图"): no wall, no defined entrance, and
    /// the ground floor IS the surface, so the surface map and this floor are one place seen at
    /// different heights. 星炬学院 is the only map in the game that answers yes today; a cave, an
    /// underground ruin or a building interior answers no.
    ///
    /// It changes what the runtime hides: on an OPEN floor nothing is suppressed (surface markers
    /// and the points of other layered maps draw as they do out in the open), while an enclosed
    /// floor hides everything that is not part of it. The class is decided at build time - two
    /// measurements plus recorded game facts - and shipped per floor by
    /// scripts/LayeredSurfaceAccess.ps1; see Docs/LayeredMapOpenness_20260927.md.
    ///
    /// Absent in the index means enclosed, so a pack built before this field existed behaves
    /// exactly as it did.
    bool openToSurface = false;
    ImageFeatureData features;
    // Only the live v2 path uses these global rows. The query owns the
    // repository reference, so this index cannot pin a mapped session.
    std::vector<std::uint32_t> sourceRows;
    std::size_t sampleStride = 1;
    /// A capped copy of `features`, used only when every floor in the game is a candidate.
    ///
    /// The cold start compares all 90 floors and only needs an answer good enough to scope a
    /// search, so it can afford a sample. The vote that DECIDES a floor runs against a handful
    /// of floors that containment already narrowed down, and there the full set matters: on two
    /// real 下层金库 captures a 600-descriptor sample picks the wrong floor (13 vs 13, 11 vs 10)
    /// where the full set picks 贵金属与艺术品藏区1楼 at 17 vs 8 and 15 vs 6.
    ImageFeatureData sampleFeatures;
    /// One flag per descriptor in `features`, in the same order: set when that descriptor was
    /// extracted where THIS layer actually draws (its RGBA overlay is opaque at that pixel), clear
    /// when it came from the surface base plate the composite carries underneath.
    ///
    /// The base plate is the same picture for every floor that shares a tile, and for a floor that
    /// owns its tile outright it is the surface's own art - so a descriptor taken from it can
    /// neither separate two co-located floors nor rule a floor out. Only the flags set here are
    /// evidence about WHICH floor a frame belongs to. See Docs/LayeredMapFalsePositive_Hukou_20260926.md
    /// for the field case that made this necessary: a frame captured on the surface above 寒雾深坑
    /// reached 71% of that floor's descriptors, because they were the surface's own features.
    ///
    /// Empty on an index built before this grid existed, and that is read as "every descriptor is
    /// the layer's own" - an old pack keeps exactly the behaviour it had, and the fix engages when
    /// the pack is rebuilt with the mask (see New-LayeredFloorIndex.ps1).
    std::vector<std::uint8_t> ownArt;
    /// `ownArt` reduced by the same stride `Load` applied to `sampleFeatures`, so the cold-start
    /// vote can ask the same question of the capped set.
    std::vector<std::uint8_t> sampleOwnArt;
    std::vector<FloorTile> tiles;
    /// How much of this floor's own art is the surface's art instead: shared cells / opaque cells
    /// over the whole floor (0 on an index built before the shared grid existed).
    ///
    /// Reported, not decided on: it is what says whether upstream drew this map FROM the surface
    /// drawing (拉海's 星炬学院 floors are 0.51-0.84, every other floor at most 0.32), which is
    /// worth seeing when a floor's above/below markers look wrong. What decides whether the
    /// comparison may be used at all is AdjacentToSurface.
    double copiedFraction = 0.0;
    // Centre of the floor's footprint in map coordinates. A cold start has no position at
    // all, and this is the only coordinate the layered index can offer to scope a search.
    double centerMapX = 0.0;
    double centerMapY = 0.0;
    bool hasCenter = false;
};

struct SourceView {
    const ImageFeatureData* data = nullptr;
    std::uint32_t first = 0, count = 0;
    std::string sha256;
};
using ResolveSource = std::function<SourceView()>;

struct Index {
    std::vector<FloorEntry> floors;
    Transform transform;
    // Real surface rows also visible on the dimmed background of a floor.
    // They stay in the localization map but cannot independently confirm exit.
    std::vector<std::uint32_t> sharedSurfaceRows;
};

struct FloorVote {
    int layerId = 0;
    std::string floorId;
    int matches = 0;
    /// Of `matches`, the ones whose training descriptor sits on this layer's OWN art (see
    /// FloorEntry::ownArt). Equal to `matches` when the index carries no mask. This is the half of
    /// the vote that says anything about the floor's identity; `matches` on its own also counts the
    /// surface base plate every co-located floor shares.
    int ownMatches = 0;
    // Index of this floor in the vector handed to Classify. Two regions can name a floor the
    // same way, so a caller that wants to report *which* region won cannot look the id up again.
    std::size_t sourceIndex = 0;
    // Tighter geometry, with at least two unambiguous pairs in the cluster.
    int aligned = 0, alignedOwn = 0;
};

struct Classification {
    bool identified = false;
    // Local comparisons exclude points also present on a floor composite.
    bool local = false;
    int surfaceMatches = 0;
    int surfaceRows = 0;
    int localRows = 0;
    int layerId = 0;
    std::string floorId;
    int winnerMatches = 0;
    int runnerUpMatches = 0;
    // Descending by matches; kept in full so a caller can log why it decided what it did.
    std::vector<FloorVote> votes;

    /// The floor the OWN-art vote names, and that ranking - diagnostics only. The decision itself is
    /// taken on the total vote with `ownDominant` below as a veto, because the own ranking is a
    /// strictly smaller sample and picks a different (and on real frames, wrong) floor far more often.
    std::string ownFloorId;
    /// The winner's own-art count, the runner-up's, and the share. `winnerOwnMatches` is what the
    /// veto tests; `ownFloorId`'s ranking is kept so a session log still shows both readings.
    int winnerOwnMatches = 0;
    int runnerUpOwnMatches = 0;
    double winnerOwnShare = 0.0;
    /// True when the floor the TOTAL vote named got its matches from art that floor draws itself,
    /// rather than from the surface base plate every co-located floor shares.
    ///
    /// An absolute count cannot do this job. On a real 眠龙庭·上层 frame the correct floor scores 2-5
    /// own matches, and a frame captured on the surface above 寒雾深坑 scores 0-5 for the floor it
    /// names - the counts overlap. What does not overlap is their composition: out in the open the
    /// winner's matches are almost all base plate (own/total 0.00-0.14), inside a cave they are the
    /// floor's own drawing (0.24-0.90). The fraction is also scale-free, which matters because
    /// 眠龙庭's minimap yields ~54 keypoints where others yield 200+.
    ///
    /// Measured 2026-09-26 on 702 synthetic surface positions inside a footprint and on the real
    /// frames of two player sessions; see Docs/LayeredMapFalsePositive_Hukou_20260926.md section 10.
    bool ownDominant = false;
    /// `votes` ordered by `ownMatches` instead of `matches`, for callers that need the identity
    /// ranking (the equivalence group is built from this one). Empty when `votes` is empty.
    std::vector<FloorVote> ownVotes;

    /// Convenience: the vote for `floorId` in the own-art ranking, or nullptr.
    const FloorVote* OwnVote(const std::string& id) const {
        for (const auto& vote : ownVotes) {
            if (vote.floorId == id) return &vote;
        }
        return nullptr;
    }
};

/// Reads layered-floors/floor-index.json. An absent or invalid index returns false with an error.
/// V1 reads each floor IMF. V2 resolves rows of the merged map, or loads the pack IMF when
/// called by a standalone probe without a resolver.
/// `maxKeypointsPerFloor` caps only the cold-start vote (0 disables sampling). A linked
/// floor stores its sampling stride instead of keeping a copy of the sampled descriptors.
/// The deciding vote always has access to the full set.
bool Load(const std::filesystem::path& packDirectory, Index& index, std::string& error,
    int maxKeypointsPerFloor = 0, bool keepQuantized = false, const ResolveSource& resolve = {});

/// True when the map coordinate falls inside this floor's cave. One coordinate can be inside
/// several floors' footprints only where two caves overlap, and it is inside none of them out
/// on the surface - but note that standing on the surface ABOVE a cave shares the coordinate,
/// so containment can never decide "am I in a layer", only "which one".
bool Contains(const FloorEntry& floor, const Transform& transform, double mapX, double mapY);

/// True when the coordinate is inside the floor's art with `marginCells` of art around it, i.e.
/// standing on drawn art rather than beside it.
///
/// NOT an "am I inside the cave" test: the layer art is a drawing, so the rooms inside a floor -
/// 虚妄摇篮's 一层, every room of 下层金库 - are transparent holes in it and read as "not inside".
/// Contains, which keeps a cell of slack, is what the runtime uses for containment.
bool InsideWithMargin(const FloorEntry& floor, const Transform& transform, double mapX, double mapY,
    int marginCells = 1);

/// How much of the layered art around this coordinate is the surface's own pixels rather than the
/// layer's own drawing: the fraction of opaque cells in a (2*radiusCells+1) square that the tile
/// marks as shared. A layered map can adopt a piece of the surface as its own ground (下层金库's
/// 贵金属与艺术品藏区 draws the plaza in front of the building by copying it), and a player
/// standing on that piece is on the surface - the layer covers the spot and its imagery matches,
/// so nothing but this comparison can say so.
///
/// Measured with radius 3 on 下层金库: the shared plaza reads 0.67-0.69, the hall inside the
/// building 0.16-0.34, so a threshold of 0.5 sits between them with roughly a 2x margin.
double SharedFraction(const FloorEntry& floor, const Transform& transform, double mapX, double mapY,
    int radiusCells = 3);

/// True when a floor can share ground with the surface at all, which only the floor next to the
/// surface can. Everything above or below it is a different place, so art it copied from the
/// surface drawing (拉海's 星炬学院 floors are 51-84% the surface's own pixels) is NOT surface
/// ground, and acting on the comparison there would hide the markers the player is standing on.
/// Measured over all 90 floors: only 拉海's 星炬学院 and 日树 floors copy more than 32% of their art,
/// and their level -2/-3 floors do it while their level -1 floor is the one at ground level.
bool AdjacentToSurface(const FloorEntry& floor);

/// True when a floor's art is mostly the surface's own drawing, which makes SharedFraction
/// meaningless for it: the layer drew its whole ground by copying the surface, so "this spot looks
/// like the surface" is true of the layer's OWN ground too.
///
/// 星炬学院 is the case that proved it: all four of its floors are 58-84% the surface's pixels
/// (against at most 32% for every other floor in the game), and a player standing in its 广场区 is
/// inside the academy - the field log has `shared=1 fraction=1.0` there and the surface markers
/// coming back, which is exactly what the player did not want.
bool ArtIsSurfaceCopy(const FloorEntry& floor, double gate = 0.5);

/// True when the shared-ground comparison may be used for this floor at all: it has to be the floor
/// next to the surface, and its art must not be a redrawing of the surface's own.
///
/// 下层金库's plaza answers yes on both (1楼, 27-32% copied) and is why the comparison exists at
/// all; 星炬学院's 广场区 is the floor next to the surface (level -1) but answers no on the second,
/// because its ground is the layer's own and the surface's markers do not belong on it.
bool SharesSurfaceGround(const FloorEntry& floor);

Classification RankVotes(std::vector<FloorVote> votes, int minimumMatches, double margin, double minimumOwnShare);

/// Votes every floor against the query descriptors and returns the winner. `identified` is
/// false when the winner has too few matches or does not lead the runner-up by `margin`,
/// which is the common case out in the open; callers must treat that as "unknown", never as
/// a reason to guess.
///
/// The defaults are calibrated against real frames (2026-09-23, jinzhou, via
/// IMaoLayeredFloorProbe): two in-layer captures vote 22 for the correct floor with a
/// runner-up of 3, while nine surface captures peak at 6 and never lead by 2x. 10 sits
/// between the two populations - below 8 the classifier started accepting surface frames.
/// `useSamples` votes against each floor's capped `sampleFeatures` instead of the full set, which
/// is what the cold start does: it compares every floor in the game and only needs enough to
/// scope a search.
///
/// `minimumOwnShare` is the veto that keeps a surface frame out. The floor the total vote names has
/// to have got at least this fraction of its matches from art IT draws; out in the open the matches
/// are the shared base plate and the fraction sits at 0.00-0.14, inside a cave at 0.24-0.90.
///
/// This replaced an earlier attempt that made the own-art vote the decision itself (own >= 8). That
/// was measured wrong twice over: the synthetic scan that blessed it used the map art as the query,
/// which is the best case and roughly an order of magnitude above what a rendered minimap yields, and
/// on real frames 眠龙庭·上层 scores 2-5. With the bar at 8 a floor could be adopted once and then
/// never corrected or cleared, because the right floor could not reach it either - the two symptoms
/// the user reported on 2026-09-26 evening.
Classification Classify(const ImageFeatureData& query, const std::vector<const FloorEntry*>& floors,
    int minimumMatches = 10, double margin = 2.0, float ratio = 0.75f, float maxDistance = 0.6f,
    bool useSamples = false, double minimumOwnShare = 0.20, const ImageFeatureData* sharedMap = nullptr);

/// Convenience overload for callers that hold the floors by value. The pointer form above is the
/// real one: a FloorEntry owns its descriptors, so passing a vector of them by value copies tens
/// of megabytes per call once every floor in the game is a candidate.
inline Classification Classify(const ImageFeatureData& query, const std::vector<FloorEntry>& floors,
    int minimumMatches = 10, double margin = 2.0, float ratio = 0.75f, float maxDistance = 0.6f,
    bool useSamples = false, double minimumOwnShare = 0.20) {
    std::vector<const FloorEntry*> pointers;
    pointers.reserve(floors.size());
    for (const auto& floor : floors) pointers.push_back(&floor);
    return Classify(query, pointers, minimumMatches, margin, ratio, maxDistance, useSamples,
        minimumOwnShare);
}

/// "-2/3" -> -2. The numerator orders the floors inside one layered map.
int FloorLevel(const std::string& floorId);

/// Whether a bigger level means a higher floor for this layered map: +1 normally (叩天关's
/// 上层(-1) above 下层(-3)), -1 where the names number the floors the other way round
/// (下层金库's 1楼(-1) below 4楼(-4)). Derived from the names, not assumed.
int LayerHeightDirection(const std::vector<FloorEntry>& floors, int layerId);

/// Fills in both `heightDirection` and `heightRank` for every floor; Load calls this once. Ranks
/// are used in preference to the direction because not every layered map's heights follow its
/// levels: 虚妄摇篮's 入口 sits between 二层 and 一层, which no single direction can reproduce.
void AssignHeightRanks(std::vector<FloorEntry>& floors);

/// The rank `AssignHeightRanks` gave this floor, or 0 when the index has no such floor.
int HeightRank(const std::vector<FloorEntry>& floors, const std::string& floorId);

/// Where a marker on the second floor sits relative to a player on the first: -1 below, +1 above.
///
/// The ranks decide it while both are known, because a level does not always follow the height
/// (黯原's 虚妄摇篮 is 二层 at the bottom, 入口 in the middle, 一层 on top - the player on 入口 has
/// 一层 above and 二层 below, which no direction can express). `direction` is the fallback that the
/// whole game used before the names were read: +1 meaning a bigger level is higher.
int HeightComparison(int currentRank, int currentLevel, int markerRank, int markerLevel, int direction);
/// "-2/3" -> 3, the layered map the floor belongs to. 0 when the id is malformed.
int FloorLayerId(const std::string& floorId);

}
