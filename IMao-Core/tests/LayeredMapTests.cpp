// Pins the marker-role mapping, which is easy to get backwards: a point's `floorId` names
// the layered map ("1" = 叩天关) while its `level` names the floor inside it ("-2/1"), and
// `layer::stateId` is the Kuro state (8) rather than the runtime scene id (1). Two earlier
// revisions mixed those up and silently drew every marker as if no floor were known.

#include "Runtime/LayeredMapState.h"
#include "Runtime/RouteLayerPolicy.h"
#include "Runtime/LayerTransition.h"
#include "Feature/LocalFloorEvidence.h"
#include "Feature/Match/LayerMatchReuse.h"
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

void VerifyLayeredRouteMarkers() {
    using LayeredMap::MarkerRole;
    LayeredMap::Snapshot floor;
    floor.active=true; floor.sceneId=1; floor.kuroStateId=8;
    floor.layerId=78; floor.floorId="-3/78"; floor.level=-3;
    auto surface=Marker(8,"",""), later=Marker(8,"12","-1/12");
    auto done=surface, skipped=surface, unrelated=surface;
    later.itemId="later"; done.itemId="done"; skipped.itemId="skipped"; unrelated.itemId="outside";
    RoutePlanningView view;
    view.profileId="local"; view.navigationStatus="navigating"; view.navigating=true;
    auto& plan=view.active.emplace();
    plan.id="active"; plan.profileId="local"; plan.sceneId=1;
    plan.stops={done,surface,skipped,later};
    view.completed.insert(AutoRoute::Key(done)); plan.skipped.insert(AutoRoute::Key(skipped));
    AutoRoute::DrawVisibility visibility;
    visibility.profileId="local"; visibility.activeId=plan.id; visibility.navigating=true;
    const auto display=[&](bool mini=false, int scene=1, const std::string& profile="local"){
        return AutoRoute::RouteMarkerDisplay(floor,view,visibility,scene,profile,mini);
    };
    for(bool mini : {false,true}) {
        const auto markers=display(mini);
        Require(markers.RoleFor(surface)==MarkerRole::Normal && markers.RoleFor(later)==MarkerRole::Normal,
            "both maps keep the next and later remaining route stops across layers");
        Require(markers.RoleFor(done)==MarkerRole::Hidden && markers.RoleFor(skipped)==MarkerRole::Hidden &&
            markers.RoleFor(unrelated)==MarkerRole::Hidden,"completed, skipped and unrelated points get no exception");
        Require(markers.RoleFor(Marker(8,"78","-2/78"))==MarkerRole::Above,
            "a route exception must not remove other-floor directions");
    }
    Require(!LayeredMap::CanComplete(LayeredMap::RoleFor(surface,floor)) &&
        !LayeredMap::CanComplete(LayeredMap::RoleFor(Marker(8,"78","-2/78"),floor)) &&
        LayeredMap::CanComplete(LayeredMap::RoleFor(Marker(8,"78","-3/78"),floor)),
        "rendering an overlapping route point must not allow cross-floor completion");
    Require(display(false,2).RoleFor(surface)==MarkerRole::Hidden &&
        display(false,1,"other").RoleFor(surface)==MarkerRole::Hidden,"isolate route markers by scene and profile");
    visibility.hideActiveOnMap=true;
    Require(display().RoleFor(surface)==MarkerRole::Hidden,"hand drawing hides the saved route");
    visibility.hideActiveOnMap=false;
    view.navigationStatus="waitingForLocation"; view.navigating=visibility.navigating=false;
    Require(display().RoleFor(surface)==MarkerRole::Normal && display(true).RoleFor(surface)==MarkerRole::Hidden,
        "opening the world map keeps a running route while localization waits");
    view.navigationStatus="paused";
    Require(display().RoleFor(surface)==MarkerRole::Hidden,"paused routes do not override the layer");
    const auto here=Marker(8,"78","-3/78");
    floor.openToSurface=true;
    const auto scope=AutoRoute::BulkScopeFor(floor,1);
    Require(display().RoleFor(unrelated)==MarkerRole::Normal && scope.Includes(here) &&
        !scope.Includes(surface) && !scope.Includes(later) && !scope.Includes(Marker(8,"78","-2/78")) &&
        !scope.Includes(Marker(9,"78","-3/78")) && !scope.Includes(Marker(8,"78","-1000000/78")),
        "open maps still display surface markers but select only the player's floor");
    Require(AutoRoute::BulkScopeFor(floor,2).Includes(surface),"a different scene retains surface selection");
    floor.uncertain=true;
    Require(AutoRoute::BulkScopeFor(floor,1).Includes(surface) && !AutoRoute::BulkScopeFor(floor,1).Includes(here),
        "a provisional floor does not switch bulk selection");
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

void TestEnvironmentTransitions() {
    using Transition = LayeredMap::LayerTransition;
    using Action = Transition::Action;
    using Phase = Transition::Phase;
    using namespace std::chrono_literals;
    auto t = Transition::Clock::time_point{} + 10s;
    Transition policy;
    Transition::Observation upper{"-1/3", true, false, false, false, false, 10, 8, 0, 0};
    auto ground = upper;
    ground.surface = 17;
    Require(policy.Observe(ground,t) == Action::Wait && policy.State() == Phase::Surface,
        "strong surface evidence prevents an apparent cave win");
    const auto stable = policy.Interval();
    Require(policy.Observe(upper,t+=750ms) == Action::Wait && policy.State() == Phase::Entering &&
        policy.Interval() < stable, "entry needs fresh corroboration at faster cadence");
    Require(policy.Observe(upper,t) == Action::Wait, "one capture cannot confirm itself");
    Require(policy.Observe(upper,t+=250ms) == Action::ConfirmFloor, "two strong upper frames enter");
    Require(policy.Interval(true) < policy.Interval(),
        "a provisional floor must continue checking promptly until resolved");
    auto lower = upper;
    lower.floor = "-2/3"; lower.active = true; lower.own = 3; lower.hits = 5;
    Transition::Observation weak;
    weak.active = true;
    Require(policy.Observe(lower,t+=500ms) == Action::Wait && policy.State() == Phase::Switching,
        "a weak candidate does not immediately switch");
    Require(policy.Observe(weak,t+=250ms) == Action::Wait &&
        policy.Observe(lower,t+=250ms) == Action::Wait &&
        policy.Observe(lower,t+=250ms) == Action::ConfirmFloor,
        "consistent observations survive one uninformative frame");
    upper.active = true;
    Require(policy.Observe(upper,t+=500ms) == Action::Wait &&
        policy.Observe(upper,t+=2s) == Action::Wait, "expired votes never combine");
    lower.same = true;
    Require(policy.Observe(lower,t+=250ms) == Action::ConfirmFloor &&
        policy.Observe(upper,t+=250ms) == Action::Wait, "returning to the held floor cancels a switch");
    ground.active = true; ground.eligible = false; ground.own = 0;
    Require(policy.Observe(ground,t+=250ms) == Action::Wait && policy.State() == Phase::Leaving &&
        policy.Observe(ground,t+=250ms) == Action::ConfirmSurface,
        "surface can win even inside a cave footprint");
    ground.sharedOrOpen = true;
    Require(policy.Observe(ground,t+=500ms) == Action::Wait &&
        policy.Observe(ground,t+=500ms) == Action::Wait && policy.State() == Phase::Unresolved,
        "shared ground cannot be evidence of a definite exit");
    Require(policy.Observe(weak,t+=1s) == Action::ShowAlternatives, "weak imagery releases suppression first");
    for (int i=0; i<3; ++i) policy.Observe(weak,t+=1s);
    Require(policy.Observe(weak,t+=1s) == Action::Forget && policy.State() == Phase::Nearby,
        "long uncertainty forgets the floor without claiming a surface fix");
    auto held = State(3,"-1/3",-1);
    held.uncertain = true;
    LayeredMap::SetForTest(held);
    Require(LayeredMap::RoleFor(Marker(8,"","")) == MarkerRole::Normal,
        "an uncertain floor cannot hide the surface");
    LayeredMap::Reset();
}

void TestConsistentFloorEvidence() {
    using T = LayeredMap::LayerTransition;
    using A = T::Action;
    using namespace std::chrono_literals;
    auto t = T::Clock::time_point{} + 10s;
    T entry;
    T::Observation hall{"-1/15", true, false, false, false, false, 14, 3, 3, 3};
    for (int i=0; i<6; ++i)
        Require(entry.Observe(hall,t+=250ms) == A::Wait, "repeated surface ties alone cannot hide markers");
    hall.surface = 2;
    const bool weakEntry = entry.Observe(hall,t+=250ms) == A::ConfirmFloor;

    T change;
    T::Observation next{"-4/15", true, false, true, false, false, 5, 5, 2, 0};
    const auto first = change.Observe(next,t+=250ms);
    next.eligible = false;
    next.hits = next.own = 3;
    next.runner = 0;
    const auto second = change.Observe(next,t+=250ms);
    next.hits = next.own = 2;
    const auto third = change.Observe(next,t+=250ms);

    T sparse;
    next.active = false;
    for (int i=0;i<6;++i)
        Require(sparse.Observe(next,t+=250ms) != A::ConfirmFloor, "sparse frames cannot enter from the surface");
    next.active = true;
    next.supported = true;
    for (int i=0;i<6;++i)
        Require(sparse.Observe(next,t+=250ms) != A::ConfirmFloor, "sparse frames cannot override a supported floor");

    Require(weakEntry, "consistent enclosed floor beats shared art once a distinct lead arrives");
    Require(first == A::ShowAlternatives && second != A::ConfirmFloor && third == A::ConfirmFloor,
        "release the unsupported old filter, then confirm consistent sparse observations");

    T stairs;
    T::Observation step{"-1/15", true, false, true, false, false, 6, 3, 1, 1};
    Require(stairs.Observe(step,t+=250ms) != A::ConfirmFloor,
        "one stair landing observation cannot switch floors");
    step.hits = 8; step.own = 4;
    Require(stairs.Observe(step,t+=250ms) == A::ConfirmFloor,
        "two independent clear leads can switch within the same building when the old floor loses support");

    // 2 Hz sampling can leave two thin observations between independent
    // leads. Neither the first lead nor a single landmark is a decision.
    auto landing = next;
    landing.active = true;
    landing.supported = false;
    landing.hits = landing.own = 3;
    landing.runner = landing.surface = 0;
    landing.alignedLead = true;
    T isolated;
    auto pair = landing;
    pair.hits = pair.own = 2;
    pair.alignedLead = false;
    Require(isolated.Observe(landing,t+=500ms)==A::Wait &&
            isolated.Observe(pair,t+=500ms)==A::Wait &&
            isolated.Observe(pair,t+=250ms)==A::Wait,
        "alignment of one sparse cluster cannot turn a later pair into a deciding vote");
    Require(isolated.Observe(landing,t+=250ms)==A::ConfirmFloor,
        "a separate exclusive cluster can finish a sparse switch");
    auto trace = landing;
    trace.hits = trace.own = 1;
    trace.alignedLead = false;
    for (int variant=0; variant<4; ++variant) {
        T lift;
        auto one = trace;
        if (variant==1) one.own = 0;
        if (variant==2) one.runner = 1;
        Require(lift.Observe(landing,t+=500ms) == A::Wait &&
                lift.Observe(one,t+=500ms) == A::Wait &&
                lift.Observe(one,t+=500ms) == A::Wait, "a lone landmark cannot complete a switch");
        auto end = landing;
        end.alignedLead = false;
        const auto action = lift.Observe(end,t+=(variant==3 ? 750ms : 500ms));
        Require((action == A::ConfirmFloor) == (variant==0),
            "only supporting art can bridge the original confirmation window");
    }
    T doorway;
    auto threshold = hall;
    threshold.surface = threshold.own;
    threshold.alignedEntrance = true;
    Require(doorway.Observe(threshold,t+=500ms) == A::Wait, "even a coherent tie cannot enter");
    Require(doorway.Observe(hall,t+=1s) == A::ConfirmFloor,
        "a separate strict floor win can confirm a coherent doorway pattern");

    T freshDoorway;
    auto early = threshold;
    early.alignedEntrance = false;
    early.eligible = false;
    early.own = early.surface = 2;
    Require(freshDoorway.Observe(early,t+=500ms)==A::Wait &&
            freshDoorway.Observe(threshold,t+=1s)==A::Wait &&
            freshDoorway.Observe(hall,t+=1s)==A::ConfirmFloor,
        "an independent, recent doorway pattern must survive expiration of an older weak observation");
    T provisional;
    auto shortLead = landing;
    shortLead.hits = shortLead.own = 4;
    Require(provisional.Observe(shortLead,t+=500ms)==A::ShowAlternatives,
        "aligned evidence must retain the release of an unsupported filter on a short lead");
    T stalled;
    auto moving = landing;
    moving.own = 1;
    Require(stalled.Observe(moving,t+=500ms)==A::Wait &&
            stalled.Observe(T::Observation{"-4/15",false,false,true,false,false,1,0,0,0},t+=500ms)==A::ShowAlternatives,
        "an unconfirmed switch must stop hiding alternatives when the next capture is late and weak");
    T descent;
    T::Observation hint{"-1/15", false, false, true, true, false, 4, 0, 1, 1};
    hint.alignedHint = true;
    auto decisive = hint;
    decisive.alignedHint = false;
    decisive.alignedLead = true;
    decisive.own = 1;
    decisive.hits = 7;
    for (int i=0;i<5;++i)
        Require(descent.Observe(hint,t+=250ms)==A::Wait, "aligned background alone must not change floors");
    Require(descent.Observe(decisive,t+=500ms)==A::ConfirmFloor,
        "a recent supporting pattern may corroborate a clear lead for the same stairway");
    for (int variant = 0; variant < 4; ++variant) {
        T interrupted;
        auto prior = hint;
        if (variant==0) prior.floor = "-3/15";
        if (variant==1) prior.sharedOrOpen = true;
        if (variant==2) prior.sameBuilding = false;
        interrupted.Observe(prior,t+=250ms);
        Require(interrupted.Observe(decisive,t+=variant==3 ? 1s : 250ms)!=A::ConfirmFloor,
            "other floors, open ground, other buildings and stale hints cannot authorize a switch");
    }

    T boundary;
    step.sameBuilding = false;
    Require(boundary.Observe(step,t+=250ms) != A::ConfirmFloor, "one vote across buildings is insufficient");
    step.eligible = false;
    step.hits = step.own = 3;
    step.surface = 0;
    for (int i=0;i<3;++i)
        Require(boundary.Observe(step,t+=250ms) != A::ConfirmFloor,
            "sparse votes cannot complete a switch across buildings");

    T elevator;
    step.sameBuilding = true;
    step.runner = 0;
    Require(elevator.Observe(step,t+=330ms) != A::ConfirmFloor,
        "a single isolated cluster of three cannot switch a floor");
    step.hits = step.own = 2;
    step.runner = 1;
    Require(elevator.Observe(step,t+=330ms) != A::ConfirmFloor, "a weak pair is still provisional");
    step.hits = step.own = 3;
    step.runner = 0;
    Require(elevator.Observe(step,t+=330ms) == A::ConfirmFloor,
        "independent unanimous observations around a weak frame can finish an elevator switch");
}

void TestCenterTerrain() {
    using namespace LayeredFloors;
    auto outer = RankVotes({{15,"-4/15",1,1}},4,2.,.20);
    outer.local = true;
    auto inner = RankVotes({{15,"-4/15",5,4,0,7,5},{15,"-3/15",1,1,1,2,1}},4,2.,.20);
    inner.local = true;
    Require(Local::UseCenterVote(outer,inner,15), "distinct enclosed terrain can resolve a weak outer ring");
    Require(!Local::UseCenterVote(outer,inner,0) && !Local::UseCenterVote(outer,inner,16),
        "the center cannot enter a building or cross to another building");
    auto rival = inner;
    rival.votes[1].aligned = 4;
    Require(!Local::UseCenterVote(outer,rival,15), "another spatially plausible floor vetoes center evidence");
    rival = inner;
    rival.winnerOwnMatches = 2;
    Require(!Local::UseCenterVote(outer,rival,15), "center evidence needs three exclusive matches");
    auto same = RankVotes({{15,"-4/15",3,2,0,7,4},{15,"-3/15",1,1,1,1,1}},4,2.,.20);
    same.local = true;
    Require(Local::UseCenterVote(outer,same,15,"-4/15") && !Local::UseCenterVote(outer,same,15,"-3/15"),
        "a cluster straddling the mask edge can confirm only the existing floor with two exclusive anchors");
    auto competing = RankVotes({{15,"-3/15",2,2}},4,2.,.20);
    competing.local = true;
    Require(!Local::UseCenterVote(competing,inner,15,"-4/15"), "an exclusive rival in the ring vetoes recovery");
    rival = inner;
    rival.surfaceMatches = 2;
    Require(!Local::UseCenterVote(outer,rival,15), "inner ground support blocks the fallback");
    outer.surfaceMatches = 2;
    Require(!Local::UseCenterVote(outer,inner,15), "outer ground support must survive a retry");
    outer.surfaceMatches = 0;
    outer.winnerMatches = 3;
    Require(!Local::UseCenterVote(outer,inner,15), "preserve a possible three-point stair or elevator lead");
    outer.winnerMatches = 1;
    outer.local = false;
    Require(!Local::UseCenterVote(outer,inner,15), "full-scene comparisons never use the local retry");

    cv::Mat image(184,184,CV_8UC3,cv::Scalar(80,80,80));
    image.at<cv::Vec3b>(92,115) = {0,255,255};
    auto mask = Local::CenterMask(image);
    Require(mask.at<uchar>(92,92)==0 && mask.at<uchar>(92,116)==0 &&
            mask.at<uchar>(92,66)!=0 && mask.at<uchar>(92,42)==0,
        "only inner terrain outside the arrow and dilated HUD symbols is visible");
    Require(Local::CenterMask({}).empty() && Local::CenterMask(cv::Mat(184,184,CV_8U)).empty(),
        "color is required to reject HUD symbols");
}

void TestFloorContinuity() {
    using namespace std::chrono_literals;
    using LayeredFloors::Local::FloorReference;
    auto basis = QueryWithDescriptors(20);
    for (int i=0;i<20;++i) basis.imgKeypoints[i].pt = {45.f+(i%5)*20.f,45.f+(i/5)*20.f};
    const auto t = std::chrono::steady_clock::time_point{}+10s;
    FloorReference ref{basis,{500.,600.},t};
    auto move = basis;
    for (auto& k : move.imgKeypoints) k.pt.x -= 10;
    Require(ref.Follows(move,{510.,600.},1.f,t+2s), "distinct minimap features move with a walking player");
    Require(!ref.Follows(basis,{510.,600.},1.f,t+2s), "stationary HUD cannot support a moving floor");
    Require(!ref.Follows(basis,{500.,600.},1.f,t+2s), "a static view provides no proof of movement");
    Require(!ref.Follows(move,{490.,600.},1.f,t+2s), "motion opposite the position change is rejected");
    Require(!ref.Follows(move,{510.,600.},1.f,t+5s), "weak matches cannot extend a reference indefinitely");
    auto corridor = basis;
    for (auto& k : corridor.imgKeypoints) k.pt.x -= 36;
    Require(ref.Follows(corridor,{536.,600.},1.f,t+3750ms), "a moving corridor retains enough overlapping features");
    for (auto& k : corridor.imgKeypoints) k.pt.x -= 20;
    Require(!ref.Follows(corridor,{556.,600.},1.f,t+3750ms), "a jump over half the minimap radius invalidates support");
    for (int i=0;i<7;++i) move.imgKeypoints[i].pt.y += 25;
    Require(!ref.Follows(move,{510.,600.},1.f,t+2s), "a competing displacement vetoes continuity");
    for (auto& k : basis.imgKeypoints) k.pt = {92.f,92.f};
    for (auto& k : move.imgKeypoints) k.pt = {82.f,92.f};
    FloorReference clustered{basis,{500.,600.},t};
    Require(!clustered.Follows(move,{510.,600.},1.f,t+2s), "a cluster on a single icon is insufficient");
}

void TestLocalEnvironment() {
    using namespace std::chrono_literals;
    auto floor = ClassifierFloor("-1/3",3,{0,1,2,3,4,5,6,7,8,9},{1,1,1,1,1,1,1,1,1,1});
    floor.level = -1;
    CoverTile(floor);
    LayeredFloors::Transform transform;
    const double x = 2.5 * transform.virtualMapSize * transform.scale + transform.originX;
    const double y = 0.5 * transform.virtualMapSize * transform.scale + transform.originY;
    const cv::Point2f center(static_cast<float>(x),static_cast<float>(y));
    auto query = QueryWithDescriptors(10);
    auto surface = QueryWithDescriptors(10);
    const auto index = std::make_shared<RuntimeFeatureResources>();
    index->visualIndexReady = true;
    index->map = QueryWithDescriptors(20);
    const auto scale = static_cast<float>(Scene::MinimapScale(1));
    std::vector<cv::Point2f> points;
    for (int i=0;i<10;++i) {
        const cv::Point2f offset(static_cast<float>(i*10-45), i%2 ? 23.f : -20.f);
        query.imgKeypoints[i].pt = cv::Point2f(92,92)+offset;
        points.push_back(center+offset*scale);
        floor.features.imgKeypoints[i].pt = points.back();
        index->map.imgKeypoints[i].pt = points.back(); // layered in the merged visual index
        surface.imgKeypoints[i].pt = cv::Point2f(92,92)-offset;
        index->map.imgKeypoints[10+i].pt = center-offset*scale;
    }
    surface.imgDescriptors = index->map.imgDescriptors.rowRange(10,20).clone();
    MapVisualTile tile;
    tile.sceneId = 1; tile.minX = center.x-120; tile.maxX = center.x+120;
    tile.minY = center.y-120; tile.maxY = center.y+120; tile.featureRowCount = 20;
    index->visualIndex.tiles.push_back(tile);
    for (int row=0;row<20;++row) index->visualIndex.featureRows.push_back(row);
    auto compare = [&](const ImageFeatureData& input) {
        LayeredFloors::Local::Neighborhood local(x,y,scale);
        local.AddFloor(input,floor,points,true,0);
        return local.Finish(input,*index,1);
    };
    const auto a = compare(query), b = compare(surface);
    Require(a.surfaceRows==10 && a.winnerOwnMatches==10 && a.surfaceMatches==0,
        "overlay rows cannot be counted as surface matches");
    Require(b.surfaceMatches==10 && !b.identified,"surface and cave at identical XY remain distinguishable");
    auto displaced = query;
    for (auto& point : displaced.imgKeypoints) point.pt.x += 55;
    Require(!compare(displaced).identified, "similar descriptors far from expected position must not vote");

    LayeredMap::SetEntriesForTest(1,{floor},transform);
    LayeredMap::ObservePosition(1,x,y);
    auto deliver = [&](const ImageFeatureData& input, int generation) {
        LayeredMap::CancelPending();
        Require(LayeredMap::QueueMinimapIfNeeded(input,1,1,generation,x,y,index),"local job queued");
        LayeredMap::WaitAsyncForTest();
        Require(LayeredMap::ConsumeMinimap(1,x,y,1,generation),"current local result consumed");
    };
    deliver(query,1);
    deliver(query,2);
    Require(!LayeredMap::Read().active, "a generation change clears entry evidence");
    deliver(query,2);
    Require(LayeredMap::Read().floorId=="-1/3", "worker forwards query geometry and surface data");
    deliver(surface,2);
    Require(LayeredMap::Read().active,"one ground observation cannot clear the cave");
    deliver(surface,2);
    Require(!LayeredMap::Read().active,"returning to the surface at the same XY clears the floor");
    deliver(query,2); deliver(query,2);
    LayeredMap::ObservePosition(2,x,y);
    Require(!LayeredMap::Read().active,"a confirmed change of scene ends the prior layer");
    LayeredMap::Reset();

    // Real SURF, with no useful keypoints in the ordinary query. Establish
    // the worker generation first, then exercise the color crop handoff.
    cv::Mat gray(184,184,CV_8U), color;
    cv::RNG rng(932);
    rng.fill(gray,cv::RNG::UNIFORM,0,255);
    cv::cvtColor(gray,color,cv::COLOR_GRAY2BGRA);
    auto room = floor;
    auto& pattern = room.features;
    auto detector = cv::xfeatures2d::SURF::create(60.,8,4,true,true);
    detector->detectAndCompute(gray,LayeredFloors::Local::CenterMask(color),
        pattern.imgKeypoints,pattern.imgDescriptors);
    Require(pattern.imgKeypoints.size() >= 6,"center terrain fixture contains a distributed pattern");
    room.ownArt.assign(pattern.imgKeypoints.size(),1);
    for (auto& point : pattern.imgKeypoints)
        point.pt = center + (point.pt-cv::Point2f(92,92))*scale;
    LayeredMap::SetEntriesForTest(1,{room},transform);
    LayeredMap::ObservePosition(1,x,y);
    auto uninformative = UnrelatedQuery();
    deliver(uninformative,3);
    auto recover = [&](const LayeredMap::Snapshot& before, const cv::Mat& pixels, int generation) {
        LayeredMap::SetForTest(before);
        LayeredMap::CancelPending();
        Require(LayeredMap::QueueMinimapIfNeeded(uninformative,1,1,generation,x,y,index,{},pixels),
            "weak outer ring submitted");
        LayeredMap::WaitAsyncForTest();
        Require(LayeredMap::ConsumeMinimap(1,x,y,1,generation),"center result consumed");
        return LayeredMap::Read();
    };
    auto unsure = State(3,"-1/3",-1);
    unsure.uncertain = true;
    Require(recover(unsure,{},3).uncertain, "an absent crop cannot authorize filtering");
    Require(!recover({},color,3).active && !recover({},color,3).active,
        "the center alone cannot activate an enclosed floor");
    auto plaza = unsure;
    plaza.openToSurface = true;
    Require(recover(plaza,color,3).uncertain, "an open plaza cannot borrow enclosed-floor recovery");
    Require(recover(unsure,color,4).uncertain,"a new generation cannot inherit a center retry");
    const auto recovered = recover(unsure,color,4);
    Require(recovered.active && !recovered.uncertain && recovered.floorId=="-1/3",
        "fresh geometry under the player mask restores the known floor");
    LayeredMap::Reset();

    // On a stairway only three strict pairs survive. Seven more have a
    // similar neighbour, but only the nearest one is in the right place.
    auto stairs = ClassifierFloor("-2/3",3,{0,1,2,3,4,5,6,7,8,9,3,4,5,6,7,8,9},
        {1,0,0,1,1,1,1,1,1,1,0,0,0,0,0,0,0});
    stairs.level = -2;
    CoverTile(stairs);
    auto& data = stairs.features;
    for (int i=0; i<17; ++i) {
        data.imgKeypoints[i].pt = i < 10 ? points[i] : points[i-7] + cv::Point2f(40.f,0.f);
        if (i >= 3) data.imgDescriptors.at<float>(i, 30) = i < 10 ? .40f : .45f;
    }
    auto checkStairs = [&](const LayeredMap::Snapshot& held, const ImageFeatureData& view,
                           const std::string& expected) {
        LayeredMap::Reset();
        LayeredMap::SetEntriesForTest(1,{stairs},transform);
        LayeredMap::ObservePosition(1,x,y);
        LayeredMap::SetForTest(held);
        deliver(view,6);
        Require(LayeredMap::Read().floorId == held.floorId, "one aligned frame never switches floors");
        deliver(view,6);
        Require(LayeredMap::Read().floorId == expected, "stairway evidence must respect building and geometry");
    };
    checkStairs({},query,"");
    checkStairs(State(9,"-1/9",-1),query,"-1/9");
    auto shifted = query;
    for (auto& pt : shifted.imgKeypoints) pt.pt.x += 22.f;
    checkStairs(State(3,"-1/3",-1),shifted,"-1/3");
    auto open = State(3,"-1/3",-1);
    open.openToSurface = true;
    checkStairs(open,query,"-1/3");
    checkStairs(State(3,"-1/3",-1),query,"-2/3");
    auto noArt = stairs.ownArt;
    stairs.ownArt.assign(noArt.size(), 0);
    checkStairs(State(3,"-1/3",-1),query,"-1/3");
    stairs.ownArt = std::move(noArt);
    for (int i=3;i<10;++i) data.imgKeypoints[i].pt.y += (i%2 ? 9.f : -9.f);
    checkStairs(State(3,"-1/3",-1),query,"-1/3");
    LayeredMap::Reset();


    // Same scene and descriptors, but the pack used different calibration from
    // the floor. A duplicate in the merged map must not vote for the surface.
    const auto root = std::filesystem::temp_directory_path() /
        ("imao-layer-projection-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto pack = root / "KuroTilePacks" / "offset";
    const auto dir = pack / "layered-floors";
    std::filesystem::create_directories(dir);
    std::string error;
    Require(FeatureBinaryCodec::Save(dir / "floor.imf", floor.features, {}, error), "write projected fixture");
    std::ofstream(pack / "manifest.json")
        << R"({"sceneId":1,"source":{"state":8},"coordinateTransform":{"originX":-12,"originY":4,"scale":1.01}})";
    std::ofstream(dir / "floor-index.json")
        << R"({"formatVersion":1,"regionId":"offset","frame":8,"gridSize":4,)"
        << R"("coordinateTransform":{"originX":0,"originY":0,"scale":1},)"
        << R"("floors":[{"layerId":3,"floorId":"-1/3","file":"floor.imf","keypointCount":10,)"
        << R"("ownMask":"ff3","ownMaskKeypoints":10,"tiles":[{"x":3,"y":0,"occupancy":"ffff"}]}]})";
    for (int i=0; i<10; ++i)
        index->map.imgKeypoints[i].pt = points[i]*1.01f + cv::Point2f(-12,4);
    LayeredMap::Install(root, LayeredMap::DescriptorStorage::HeapControl);
    LayeredMap::ObservePosition(1,x,y);
    deliver(query,3); deliver(query,3);
    const bool entered = LayeredMap::Read().floorId == "-1/3";
    deliver(surface,3); deliver(surface,3);
    const bool left = !LayeredMap::Read().active;
    LayeredMap::Reset();
    // A v2 sidecar references sorted rows of the pack. It must work with no
    // per-floor IMF, and may never reinterpret stale indices as a new floor.
    Require(FeatureBinaryCodec::Save(pack / "features.imf", index->map, {}, error), "write source fixture");
    auto writeSources = [&](const std::string& hash, std::string rows, std::string shared = "") {
        std::ofstream(dir / "floor-index.json")
            << R"({"formatVersion":2,"regionId":"offset","frame":8,"gridSize":4,)"
            << R"("sourceSha256":")" << hash << R"(","sourceCount":20,)"
            << R"("sharedSurfaceRows":[)" << shared << R"(],)"
            << R"("sourceTransform":{"originX":-12,"originY":4,"scale":1.01},)"
            << R"("coordinateTransform":{"originX":0,"originY":0,"scale":1},)"
            << R"("floors":[{"layerId":3,"floorId":"-1/3","sourceRows":[)" << rows
            << R"(],"keypointCount":10,"ownMask":"ff3","ownMaskKeypoints":10,)"
            << R"("tiles":[{"x":3,"y":0,"occupancy":"ffff"}]}]})";
    };
    const std::string valid = "0,1,2,3,4,5,6,7,8,9";
    writeSources(std::string(64,'0'), valid);
    LayeredFloors::Index linked;
    Require(LayeredFloors::Load(pack,linked,error,4) && linked.floors.size()==1 &&
            linked.floors[0].features.imgDescriptors.rows==10 &&
            cv::norm(linked.floors[0].features.imgKeypoints[0].pt-points[0])<0.001 &&
            linked.floors[0].sampleOwnArt.size()==4,"load reference-only index and preserve calibrated XY");
    {
        LayerMatchReuse reuse(true);
        const std::vector<uint32_t> subset{0,1,2,3,4,5,6,7};
        reuse.Begin(index->map,query,subset,8);
        cv::Mat distances;
        cv::batchDistance(index->map.imgDescriptors,query.imgDescriptors,distances,CV_32F,cv::noArray(),cv::NORM_L2);
        std::vector<std::vector<cv::DMatch>> pairs, baseline;
        const std::vector<int> target{0,2,3,4,5,7,9,10};
        for (int j=0;j<7;++j) reuse.Add(j,distances.ptr<float>(j));
        Require(!reuse.Neighbors(index->map,query,target,pairs),"an incomplete tracker comparison cannot be used");
        reuse.Add(7,distances.ptr<float>(7));
        Require(!reuse.Neighbors(index->map,surface,target,pairs),"distance reuse is bound to one capture");
        Require(reuse.Neighbors(index->map,query,target,pairs) && reuse.savedRows==6,
            "a partial tracker lookup must only skip rows actually covered");
        cv::Mat expected;
        for (int r:target) expected.push_back(index->map.imgDescriptors.row(r));
        cv::BFMatcher(cv::NORM_L2).knnMatch(query.imgDescriptors,expected,baseline,2);
        for (size_t i=0;i<baseline.size();++i) for (int k=0;k<2;++k)
            Require(pairs[i][k].trainIdx==baseline[i][k].trainIdx && pairs[i][k].distance==baseline[i][k].distance,
                "both neighbours and distances, including ties and missing tiles, agree with a fresh search");
    }
    Require(!LayerMatchReuse::current,"no capture state crosses frames");
    const auto resolver = [&] { return LayeredFloors::SourceView{&index->map,0,20,std::string(64,'0')}; };
    Require(LayeredFloors::Load(pack,linked,error,4,true,resolver) &&
            linked.floors[0].features.imgDescriptors.empty() && linked.floors[0].sourceRows.size()==10,
            "a linked floor must not retain any second descriptor matrix");
    const std::vector<const LayeredFloors::FloorEntry*> refs{&linked.floors[0]};
    Require(LayeredFloors::Classify(query,refs,4,1.5,.75f,.6f,false,.2,&index->map).winnerMatches==10 &&
            LayeredFloors::Classify(query,refs,4,1.5,.75f,.6f,true,.2,&index->map).winnerMatches==4,
            "reference-only full vote and cold-start stride");
    index->packRows.push_back({"offset",std::string(64,'0'),0,20,1});
    LayeredMap::Install(root, LayeredMap::DescriptorStorage::FileBacked, [&] { return index; });
    LayeredMap::ObservePosition(1,x,y);
    deliver(query,4); deliver(query,4);
    Require(LayeredMap::Read().floorId=="-1/3","live source rows support entry");
    deliver(surface,4); deliver(surface,4);
    Require(!LayeredMap::Read().active,"live source rows retain ground evidence");
    LayeredMap::Reset();
    writeSources(std::string(64,'0'),valid,"10,11,12,13,14,15,16,17,18,19");
    LayeredMap::Install(root,LayeredMap::DescriptorStorage::FileBacked,[&] { return index; });
    LayeredMap::ObservePosition(1,x,y);
    deliver(query,5); deliver(query,5);
    deliver(surface,5); deliver(surface,5);
    Require(LayeredMap::Read().active,"a shared surface pattern must not claim an exit");
    LayeredMap::Reset();
    writeSources(std::string(64,'0'),valid,"9,11");
    Require(!LayeredFloors::Load(pack,linked,error),"a source row cannot also be a surface row");
    writeSources(std::string(64,'1'), valid);
    Require(!LayeredFloors::Load(pack,linked,error),"reject stale feature source");
    for (const auto rows : {"0,1,2,3,4,5,6,7,8,8","0,1,2,3,4,5,6,7,8,20","0,1,2,3,4,5,6,7,9,8"}) {
        writeSources(std::string(64,'0'),rows);
        Require(!LayeredFloors::Load(pack,linked,error),"reject duplicate, foreign or reordered source rows");
    }
    std::filesystem::remove_all(root);
    Require(entered, "a projected duplicate in the merged pack must not block entry");
    Require(left, "real ground must still clear an offset floor");
}

} // namespace

int main() {
    try {
    TestEnvironmentTransitions();
    TestCenterTerrain();
    TestFloorContinuity();
    TestLocalEnvironment();
    TestConsistentFloorEvidence();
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

        VerifyLayeredRouteMarkers();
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
