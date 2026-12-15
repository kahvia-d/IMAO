#include <atomic>
#include <functional>
#include "../Feature/Match/ExactDescriptorMatcher.h"
#include "MapViewportLocalizer.h"
#include "../Diagnostics/ThreadRole.h"
#include "MapViewportWorkBudget.h"
#include "ViewportRanking.h"
#include "ViewportCacheBudget.h"
#include "ViewportWorkerWait.h"
#include "../Feature/Match/OwnedFlannMatcher.h"
#include "../Feature/Match/ScopedFeatureRows.h"
#include "../Feature/Match/ViewportVocabulary.h"
#include "../Feature/Match/StreamingSurf.h"
#include "../Feature/Match/ViewportQueryImage.h"
#include "MapViewportGeometry.h"
#include "MapViewportCandidates.h"
#include "MapViewportMatch.h"
#include "../Feature/Match/UniqueMapFeatures.h"
#include "../Feature/VisualIndex/VisualIndexRetrieval.h"
#include "../Runtime/ThreadPriority.h"
#include "../Diagnostics/Diagnostics.h"
#include "../Diagnostics/ReproCapture.h"
#include "../Runtime/FrameStorageAccounting.h"

#include <opencv2/calib3d.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/xfeatures2d.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {
// Row and candidate selection lives in one shared header so the offline comparison of the two matchers
// drives the same code this file ships. Bringing the names in here keeps every call site unchanged.
using namespace MapViewportCandidates;

bool UseCompactViewportIndex() {
    static const bool enabled = [] {
        char value[8]{}; size_t length = 0;
        return getenv_s(&length, value, sizeof(value), "IMAO_FLOAT_VIEWPORT_INDEX") != 0 || value[0] != '1';
    }();
    return enabled;
}

double ElapsedMilliseconds(const std::chrono::steady_clock::time_point& start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// The visual index's ranking is only allowed to narrow a cold start, never to decide for it. These
// bound how far it may narrow, and every one of them is deliberately on the side of searching more:
// the cost of a ranking that guessed wrong is the sweep that follows anyway, while the cost of a
// ranking trusted too far is a localisation the sweep would have found and this path did not.
//
// The winner has to lead by this factor before a cold start searches only it. Below the lead, the
// runner-up is kept as a second scene and the existing ambiguity check gets to see both - which is
// the honest answer when two coordinate planes look alike.
constexpr double kRetrievalSceneLead = 1.5;
// How much map data one cold-start window may carry, and how many tiles it may span.
//
// The window is chosen by RANK, not by radius. The minimap verifies its best-ranked tiles one at a
// time and that is what makes it fast; this path instead grew a radius until it covered every tile
// the ranking liked, which produced 92-98 MB candidates - twice what the matcher cache can hold, so
// such an entry could never survive to the next search and every cold start rebuilt it from scratch
// (the build log says "Entries1" for each one, against "Entries2" for the warm local-512 windows).
//
// The byte target is what a warm local-512 window costs - measured at 15-28 MB - which the cache
// demonstrably holds two of inside its 48 MB budget. A cold start keeps up to two scenes, so this
// is per scene. The tile cap only binds where tiles are sparse: it bounds how far apart candidates
// may sit when 20 MB is hundreds of them.
// 第一档 narrow 候选集字节上限收紧到 8 MB（约 1.5 万个去重特征点），显著压低冷启动 FLANN 建树耗时；
// 若 narrow 未覆盖到目标位置，紧随其后的 wide（40 MB）与 sweep 仍会兜底保证召回。
constexpr std::size_t kRetrievalHintBytes = 8 * 1024 * 1024;
constexpr std::size_t kRetrievalHintTiles = 64;
constexpr std::size_t kRetrievalWideBytes = 40 * 1024 * 1024;
constexpr std::size_t kRetrievalWideTiles = 4 * kRetrievalHintTiles;
// Both bounds are four times the narrow rung's, in tiles and in keypoints. Preparation costs about
// 16 microseconds per distinct keypoint, measured on the real index (5,037 keypoints -> 80 ms,
// 23,611 -> 375 ms, 596,694 -> 9,282 ms), so the wide rung costs roughly 375 ms to build where the
// narrow one costs 82 ms - and that is the whole difference between them.
//
// The sweep's own budget is smaller, and for a different reason: it keeps one window per scene, and
// all nine have to survive in the matcher cache at once. A window that does not fit evicts one that
// does, and the sweep then rebuilds all nine on each of its eight crops and zooms. The cache
// budgets 48 MB, so a window may spend a ninth of it and leave room over.
//
// Measured from the field log: with the narrow rung's budget the sweep's nine windows came to about
// 90 MB, and the one sweep that had to run took 13,058 ms - almost exactly the 72 rebuilds at
// 185 ms each that thrashing implies. At a ninth of the cache the nine come to 36 MB, they all
// stay, and the sweep is nine preparations instead of seventy-two.
constexpr std::size_t kSweepBytes = 4 * 1024 * 1024;
constexpr std::size_t kSweepTiles = 64;
// The zooms a full-screen search tries, in the order it tries them. The ranking uses the same list:
// it ranks the map-centre crop at each of them and carries the one it was ranked at into the plan,
// because a crop rendered at one zoom is a different picture to the index than the same crop at
// another, and ranking it at the wrong one picks the wrong scene.
constexpr std::array<double, 4> kFactors = { 1.0, 1.5, 2.0, 0.75 };
// How many of those rankings become plans. Every one of them is a scene that led at some zoom, and
// the field evidence is a ranking that named the game's largest scene whenever the zoom was not the
// one the index was built at - so the plan list carries the leaders rather than betting on one.
constexpr std::size_t kRankedPlans = 3;


// The decision half of a match - fit, inliers, reprojection error, support - lives in a shared header so
// an alternative matcher can be judged by exactly the same gate as the shipped one. Bringing the names in
// keeps the call sites below unchanged.
using MapViewportMatch::TryMatch;


class MapViewportRuntime {
public:
    bool Initialize(std::shared_ptr<const RuntimeFeatureResources> resources, std::string& error) {
        std::scoped_lock lock(mutex_);
        if (ready_) return true;
        if (!resources || resources->map.imgDescriptors.empty() ||
            !resources->visualIndexReady || resources->visualIndex.tiles.empty()) {
            error = "map feature resources or scene index are unavailable";
            return false;
        }
        resources_ = std::move(resources);
        // Scene indices can be large. Construct them lazily on the
        // viewport worker when the user actually opens the map rather than
        // competing with capture/OCR/resource startup immediately after the
        // Start button is pressed.
        try {
            worker_ = std::jthread([this](std::stop_token token) { Worker(token); });
            ThreadPriority::MakeBackground(worker_);
            ready_ = true;
            error.clear();
            return true;
        } catch (const std::exception& exception) {
            ready_ = false;
            resources_.reset();
            error = exception.what();
            return false;
        }
    }

    void Shutdown() {
        std::jthread worker;
        {
            std::scoped_lock lock(mutex_);
            ready_ = false;
            ++epoch_;
            if (worker_.joinable()) worker_.request_stop();
            condition_.notify_all();
            worker = std::move(worker_);
        }
        if (worker.joinable()) worker.join();
        std::scoped_lock lock(mutex_);
        ready_ = false;
        request_.reset();
        result_.reset();
        localMatchers_.clear();
        transientMatcher_.reset();
        localMatcherBytes_ = localMatcherWeight_ = 0;
        FrameStorage::viewportCacheBytes.store(0, std::memory_order_relaxed);
        localMatcherEvictions_ = 0;
        localMatcherUseCounter_ = 0;
        workBudget_.Reset();
        vocabularyIndex_.reset();
        resources_.reset();
    }

    bool Ready() const {
        std::scoped_lock lock(mutex_);
        return ready_;
    }

    bool Submit(MapViewportLocalizationRequest request) {
        std::scoped_lock lock(mutex_);
        if (!ready_) return false;
        // Checkpoints bound work after cancellation. Epoch still guards
        // publication if cancellation races with the last checkpoint.
        ++epoch_;
        result_.reset();
        request_ = std::move(request);
        condition_.notify_one();
        return true;
    }

    void CancelPending() {
        std::scoped_lock lock(mutex_);
        ++epoch_; request_.reset(); result_.reset();
    }

    bool Take(MapViewportLocalizationResult& result) {
        std::scoped_lock lock(mutex_);
        if (!result_) return false;
        result = std::move(*result_);
        result_.reset();
        return true;
    }

private:
    // One thing a request tries: what it may compare against, and who chose it.
    struct SearchPlan {
        std::vector<int> scenes;
        // The tiles to compare against, per scene, best-ranked first. A scene with no entry here is
        // searched whole; a scene with an EMPTY entry is searched not at all, which is how a prior
        // that covers no tiles keeps meaning "nothing to look at" rather than "look everywhere".
        std::map<int, std::vector<std::uint32_t>> candidates;
        // Whether this plan compares one scale, and which. A plan whose candidates were ranked from
        // descriptors taken at one scale compares that scale; the sweep keeps looking for the scale
        // too, because "the crop is zoomed" is a failure the ranking cannot see.
        bool singleScale = true;
        double factor = 1.0;
        // Which of the request's rankings produced this plan, or -1 for a plan that was not built
        // from one. It travels with the plan so the result can report the ranking of the plan that
        // ANSWERED: the four rankings disagree - that is the whole reason each zoom gets its own -
        // so reporting the one that separated its winner most sharply, as this did, describes a plan
        // that may never have run.
        int rankingIndex = -1;
        // What this rung is, for the timing the result carries. A search that runs 14 seconds and
        // answers nothing is the one the player feels, and `plansRun=5` alone does not say which of
        // the five spent it.
        const char* kind = "ranked";
    };

    // What the visual index said about a cold start's viewport before anything was compared.
    struct SceneRanking {
        bool valid = false;
        int sceneId = 0;
        int runnerUpSceneId = 0;
        std::vector<int> scenes;
        // Each kept scene's scored tiles in rank order, best first. The plans slice this at
        // different budgets, which is what makes the ladder a matter of arithmetic rather than a
        // second ranking pass.
        std::map<int, std::vector<std::uint32_t>> rankedTiles;
        // Every scene that scored at all, in rank order. The sweep compares against the best of each
        // of them, which is what lets it stay cheap without giving up on a scene the ranking rejected.
        std::vector<int> scoredScenes;
        int rankedSceneCount = 0;
        double topScore = 0.0;
        double runnerUpScore = 0.0;
        int topCandidateCount = 0;
        double milliseconds = 0.0;
        // Which zoom this ranking was taken at, and how decisively it separated its winner. A crop
        // rendered at the zoom the index was built at ranks its own scene far ahead of the rest; at
        // any other zoom the scores bunch up and the largest scene wins on the number of tiles it
        // owns. The ratio is that separation, and it orders the plans.
        double factor = 1.0;
        double ratio = 0.0;
    };

    // Built on the viewport worker the first time a cold start asks for a ranking, for the same
    // reason the scene indices themselves are lazy: it must not compete with capture, OCR and
    // resource startup right after the Start button is pressed.
    ViewportFlann::Vocabulary* VocabularyIndex() {
        if (!vocabularyIndex_ && resources_) {
            FrameStorage::Scope owner(FrameStorage::Origin::ViewportVocabulary);
            const auto& words = resources_->visualIndex.vocabulary;
            if (VisualIndexRetrieval::ValidVocabulary(words))
                vocabularyIndex_ = std::make_unique<ViewportFlann::Vocabulary>(words, UseCompactViewportIndex());
        }
        return vocabularyIndex_.get();
    }

    // Rank the index's tiles against one viewport crop.
    //
    // A cold start has no prior, so this is the only thing that can say which scene the player is
    // looking at without comparing against every scene in the game. It is the same ranking the
    // minimap runs (VisualIndexRetrieval); what differs is what this path does with it.
    SceneRanking RankScenes(const ImageFeatureData& features, const std::function<void()>& checkpoint,
                            ViewportWorkerPool& workers) {
        SceneRanking ranking;
        auto* vocabulary = VocabularyIndex();
        if (!vocabulary || !resources_) return ranking;
        const auto start = std::chrono::steady_clock::now();
        std::vector<double> scores;
        const bool scored = VisualIndexRetrieval::ScoreTilesWithLookup(*resources_,
            [&](const cv::Mat& query, cv::Mat& ids, cv::Mat& errors, int checks) {
                vocabulary->Lookup(query, ids, errors, checks, &workers);
            }, features.imgDescriptors, scores, checkpoint);
        ranking.milliseconds = ElapsedMilliseconds(start);
        if (!scored) return ranking;

        // One score per scene: the best tile it owns. Copies of the same region are alternate
        // observations rather than independent evidence, so the maximum is the same policy the
        // minimap applies inside a single grid cell. Taking the maximum rather than a sum is also
        // what keeps a large region from outranking a small one purely by having more tiles.
        ranking.rankedTiles = ViewportRanking::Group(scores, [&](std::uint32_t tile) {
            const int scene = TileScene(*resources_, tile);
            return Scene::IsRuntimeApproved(scene) ? scene : 0;
        }, checkpoint);
        if (ranking.rankedTiles.empty()) return ranking;
        std::vector<std::pair<double, int>> ranked;
        ranked.reserve(ranking.rankedTiles.size());
        for (const auto& [scene, tiles] : ranking.rankedTiles) ranked.emplace_back(scores[tiles.front()], scene);
        std::sort(ranked.begin(), ranked.end(), [](const auto& left, const auto& right) {
            if (left.first != right.first) return left.first > right.first;
            return left.second < right.second;
        });
        ranking.valid = true;
        ranking.rankedSceneCount = static_cast<int>(ranked.size());
        ranking.sceneId = ranked.front().second;
        ranking.topScore = ranked.front().first;
        ranking.runnerUpSceneId = ranked.size() > 1 ? ranked[1].second : 0;
        ranking.runnerUpScore = ranked.size() > 1 ? ranked[1].first : 0.0;
        ranking.ratio = ranking.runnerUpScore > 0.0 ? ranking.topScore / ranking.runnerUpScore : 0.0;

        // Keep the runner-up only when it cannot be separated from the winner. Two coordinate
        // planes this close are exactly the ambiguity the caller already knows how to reject, so
        // let that check see both - and either way each kept scene gets its own candidates below.
        ranking.scenes.push_back(ranking.sceneId);
        if (ranked.size() > 1 && ranking.runnerUpScore * kRetrievalSceneLead > ranking.topScore) {
            ranking.scenes.push_back(ranking.runnerUpSceneId);
        }

        for (const auto& entry : ranked) ranking.scoredScenes.push_back(entry.second);
        return ranking;
    }

    // What one ranking contributes to the result.
    //
    // One function rather than scattered assignments because these fields have to describe a single
    // ranking. Assembled piecemeal they are the kind of measurement that reads as a finding and is
    // not: the log's `retrievalScene` disagreed with its `scene` often enough to look like a ranking
    // error, when what it actually held was the most decisive zoom's winner while a different zoom's
    // plan answered. With `retrievalFactor` beside it the field says which question it answered.
    static void ReportRanking(const SceneRanking& ranking, MapViewportLocalizationResult& result) {
        result.retrievalSceneCount = static_cast<int>(ranking.scenes.size());
        result.retrievalSceneId = ranking.sceneId;
        result.retrievalFactor = ranking.factor;
        result.retrievalRunnerUpSceneId = ranking.runnerUpSceneId;
        result.retrievalTopScore = ranking.ratio;
        result.retrievalRunnerUpScore = ranking.runnerUpScore;
        result.retrievalTileCount = ranking.topCandidateCount;
    }

    void ReportCandidateDistances(const std::vector<std::uint32_t>& narrowCandidates,
                                  MapViewportLocalizationResult& result) const {
        // How far plan 0's own candidates sat from the position this search accepted. It is the
        // measurement that separates "the candidates never reached the answer" from "they
        // reached it and the match failed anyway", and it can only be taken once the answer is
        // known - which is why it lives here rather than in the ranking.
        if (result.accepted && !narrowCandidates.empty()) {
            double nearest = std::numeric_limits<double>::infinity();
            double reach = 0.0;
            for (const auto tileIndex : narrowCandidates) {
                if (tileIndex >= resources_->visualIndex.tiles.size()) continue;
                const auto& tile = resources_->visualIndex.tiles[tileIndex];
                const double dx = std::max(0.0, std::max(static_cast<double>(tile.minX) - result.centerMapCoordinate.x,
                    result.centerMapCoordinate.x - static_cast<double>(tile.maxX)));
                const double dy = std::max(0.0, std::max(static_cast<double>(tile.minY) - result.centerMapCoordinate.y,
                    result.centerMapCoordinate.y - static_cast<double>(tile.maxY)));
                const double distance = std::hypot(dx, dy);
                nearest = std::min(nearest, distance);
                reach = std::max(reach, distance);
            }
            if (std::isfinite(nearest)) {
                result.candidateNearestM = nearest;
                result.candidateReachM = reach;
            }
        }
    }

    // The plans a request tries, in order.
    //
    // Every request except a cold start gets exactly one plan: itself. A cold start gets up to
    // three, because the ranking is a hint and not an answer:
    //
    //   0. the ranking's own best tiles, for the scenes it kept,
    //   1. the same ranking sliced four times wider,
    //   2. every scene that scored, each against its own best tiles, at every zoom.
    //
    // Rung 2 used to compare against whole scenes - 3,967 tiles and 596,694 keypoints for World,
    // measured at 9.2 seconds to prepare one matcher. Nine scenes against a cache that holds eight
    // meant it prepared them all again on every one of its eight crops and zooms, so a single
    // search could still be running after a minute. Ranking each scene's own tiles costs 0.08 s to
    // prepare instead of 9.2, and nine of those fit the budget at once, so the churn disappears with
    // the cost. It keeps all four zooms, because a crop that is scaled is a failure the ranking
    // cannot see.
    std::vector<SearchPlan> BuildPlans(const MapViewportLocalizationRequest& request,
        const std::vector<int>& allScenes, std::vector<SceneRanking>& rankings,
        const std::function<void()>& checkpoint, MapViewportCosts& costs, bool previewOnly = false) {
        std::vector<SearchPlan> plans;
        // Most decisive zoom first. Each ranking carries the zoom it was taken at, and its plan
        // compares at that zoom - a window is a set of tiles the query matched at one scale, and
        // comparing it at another is asking a question it was not built to answer.
        //
        // Held as indices rather than pointers so each plan can name the ranking it came from and
        // the result can report that one when the plan answers.
        std::vector<std::size_t> ordered;
        for (std::size_t index = 0; index < rankings.size(); ++index) {
            if (rankings[index].valid && !rankings[index].scenes.empty()) ordered.push_back(index);
        }
        std::sort(ordered.begin(), ordered.end(), [&rankings](std::size_t left, std::size_t right) {
            const auto& leftRanking = rankings[left];
            const auto& rightRanking = rankings[right];
            if (leftRanking.ratio != rightRanking.ratio) return leftRanking.ratio > rightRanking.ratio;
            // 单场景下没有第二名，ratio 恒为 0，此时按最高得分优先把最匹配的缩放倍率排在前面。
            if (leftRanking.topScore != rightRanking.topScore) return leftRanking.topScore > rightRanking.topScore;
            return leftRanking.factor < rightRanking.factor;
        });
        if (ordered.size() > kRankedPlans) ordered.resize(kRankedPlans);

        // One distinct-row bitset for this request. Count a scene only up
        // to its largest required window, then reuse its tile boundaries.
        ViewportRowSet rows(ordered.empty() ? 0 : resources_->map.imgKeypoints.size());
        const auto measure = [&](const auto& tiles, size_t bytes, size_t cap) {
            constexpr size_t cost = MapVisualIndex::DescriptorColumns * sizeof(float) + sizeof(cv::KeyPoint);
            return ViewportRanking::CountPrefixes(tiles, rows, cost, bytes, cap,
                [&](auto tile, auto visit) {
                    ++costs.prefixTiles;
                    resources_->VisitTileRows(tile, visit, true);
                }, checkpoint);
        };
        std::map<int, ViewportRanking::Prefix> extended;
        for (const auto index : ordered) {
            const auto& ranking = rankings[index];
            SearchPlan narrow;
            narrow.rankingIndex = static_cast<int>(index);
            narrow.factor = ranking.factor;
            narrow.scenes = ranking.scenes;
            for (const int sceneId : ranking.scenes) {
                const auto& tiles = ranking.rankedTiles.at(sceneId);
                const bool widest = !previewOnly && index == ordered.front();
                auto prefix = widest ? measure(tiles, kRetrievalWideBytes, kRetrievalWideTiles)
                                     : measure(tiles, kRetrievalHintBytes, kRetrievalHintTiles);
                auto selected = prefix.Slice(tiles, kRetrievalHintBytes, kRetrievalHintTiles);
                if (sceneId == ranking.sceneId) rankings[index].topCandidateCount = static_cast<int>(selected.size());
                narrow.candidates.emplace(sceneId, std::move(selected));
                if (widest) extended.emplace(sceneId, std::move(prefix));
            }
            plans.push_back(std::move(narrow));
            // The slider/opening probe consumes only the first narrow plan.
            // Additional scales can reorder every plan if it falls back.
            if (previewOnly) return plans;
        }
        // Unplanned factors can still supply the diagnostic ranking when
        // scores tie and the observed order differs from the plan order.
        for (auto& ranking : rankings) {
            if (!ranking.valid || ranking.topCandidateCount) continue;
            const auto& tiles = ranking.rankedTiles.at(ranking.sceneId);
            ranking.topCandidateCount = static_cast<int>(
                measure(tiles, kRetrievalHintBytes, kRetrievalHintTiles).bytes.size());
        }
        // One wider rung, at the most decisive zoom: the ranking can be right about the scene and
        // still not have reached the answer, and widening that one costs a build where the sweep
        // costs nine.
        if (!ordered.empty()) {
            const auto& best = rankings[ordered.front()];
            SearchPlan wide;
            wide.kind = "wide";
            wide.rankingIndex = static_cast<int>(ordered.front());
            wide.factor = best.factor;
            wide.scenes = best.scenes;
            bool reachesFurther = false;
            for (const int sceneId : best.scenes) {
                const auto& rankedTiles = best.rankedTiles.at(sceneId);
                auto wider = extended.at(sceneId).Slice(rankedTiles, kRetrievalWideBytes, kRetrievalWideTiles);
                reachesFurther = reachesFurther || wider.size() > plans.front().candidates.at(sceneId).size();
                wide.candidates.emplace(sceneId, std::move(wider));
            }
            // A rung that reaches no further than the one below it is not a rung.
            if (reachesFurther) plans.push_back(std::move(wide));
        }
        // The sweep compares every scene that scored, against its own best tiles, at every zoom.
        // Nine windows of a ninth of the cache each: 26 MB resident and 729 ms to prepare all of
        // them, measured, against the 9.2 seconds one whole World matcher takes. It used to compare
        // whole scenes, which is why a search could still be running after a minute.
        if (!ordered.empty()) {
            const auto& best = rankings[ordered.front()];
            SearchPlan sweep;
            sweep.kind = "sweep";
            sweep.rankingIndex = static_cast<int>(ordered.front());
            sweep.singleScale = false;
            for (const int sceneId : best.scoredScenes) {
                const auto ranked = best.rankedTiles.find(sceneId);
                if (ranked == best.rankedTiles.end()) continue;
                auto found = extended.find(sceneId);
                if (found == extended.end()) found = extended.emplace(sceneId,
                    measure(ranked->second, kSweepBytes, kSweepTiles)).first;
                sweep.candidates.emplace(sceneId, found->second.Slice(ranked->second, kSweepBytes, kSweepTiles));
            }
            sweep.scenes = best.scoredScenes;
            if (!sweep.scenes.empty()) plans.push_back(std::move(sweep));
        }
        // A global request stops here. The windowed sweep above is already its last rung, and
        // appending the exhaustive whole-scene search after it puts back exactly the cost this
        // change removed: the field log shows one request running the windowed sweep and then
        // 563 MB of whole-scene matchers, twice through World alone, until the watchdog cancelled it
        // at twenty seconds. A global request only reaches for whole scenes when the ranking cannot
        // run at all - an index with no usable vocabulary, which can never rank anything - and then
        // the exhaustive search is the only way to answer rather than a slower way to answer.
        if (request.scope == MapViewportSearchScope::Global) {
            if (!plans.empty()) return plans;
            if (VocabularyIndex() != nullptr) {
                // The ranking could have run and did not, which means the map-centre crop was not
                // usable: the player was panning, or the map was mid-transition. Reporting no answer
                // costs a quarter of a second and the next frame ranks normally; grinding through
                // whole scenes costs twenty.
                Diagnostics::Record("map-viewport-noranking",
                    "frame=" + std::to_string(request.frameId) + " scenes=" + std::to_string(allScenes.size()));
                return plans;
            }
        }
        SearchPlan requested;
        requested.kind = "whole";
        requested.factor = lastAcceptedFactor_;
        requested.singleScale = (request.scope != MapViewportSearchScope::Global);
        requested.scenes = allScenes;
        if (request.prior.has_value() && request.prior->valid) {
            // An empty selection stays empty on purpose: a prior that covers no tiles has always
            // meant "there is nothing here", and turning that into "search the whole scene" would
            // be a different search wearing the same name.
            requested.candidates.emplace(request.prior->sceneId,
                SelectSceneTileIndices(*resources_, request.prior->sceneId, *request.prior));
        }
        if (request.scope == MapViewportSearchScope::Global) {
            // 无词典兜底时的 Global 搜索保留全倍率扫描，不与 Local512 的双倍率快速路径混用。
            plans.push_back(std::move(requested));
            return plans;
        }
        // Local512 优先复用上次命中的缩放倍率（如黑海岸缩小态的 0.75），若未命中再顺手试 1.0 / 0.75，
        // 避免只试 1.0 失败后被迫回退到耗时数秒的 Global 全局搜索。
        const double secondaryFactor = (lastAcceptedFactor_ == 1.0) ? 0.75 : 1.0;
        SearchPlan fallback = requested;
        fallback.factor = secondaryFactor;
        plans.push_back(std::move(requested));
        plans.push_back(std::move(fallback));
        return plans;
    }

    MapViewportLocalizationResult Locate(const MapViewportLocalizationRequest& request,
        const std::function<bool()>& interrupted, ViewportWorkerPool& workers) {
        MapViewportLocalizationResult result;
        MapViewportCosts costs;
        result.sessionId = request.sessionId;
        result.uiGeneration = request.uiGeneration;
        result.viewportGeneration = request.viewportGeneration;
        result.frameId = request.frameId;
        result.requestId = request.requestId;
        result.viewportRevision = request.viewportRevision;
        result.scope = request.scope;
        const auto start = std::chrono::steady_clock::now();
        if (!resources_ || request.mapCrop.empty()) {
            result.durationMilliseconds = ElapsedMilliseconds(start);
            return result;
        }

        try {
            if (interrupted()) throw SearchInterrupted{};
            // Independent coordinate systems must never share one geometry fit.
            // Test each installed, approved scene and reject ambiguous scenes.
            std::vector<int> scenes;
            for (std::size_t i = 0; i < resources_->visualIndex.tiles.size(); ++i) {
                if (i % 1024 == 0 && interrupted()) throw SearchInterrupted{};
                const int id = TileScene(*resources_, i);
                if (!Scene::IsRuntimeApproved(id)) continue;
                if (request.scope != MapViewportSearchScope::Global &&
                    (!request.prior || !request.prior->valid || request.prior->sceneId != id)) continue;
                if (std::find(scenes.begin(), scenes.end(), id) == scenes.end()) scenes.push_back(id);
            }
            const auto fullSize = request.mapCrop.size();
            const int centralWidth = std::max(1, cvRound(fullSize.width * 350.0 / 1280.0));
            const int centralHeight = std::max(1, cvRound(fullSize.height * 350.0 / 630.0));
            const std::array<cv::Rect, 2> regions = {
                cv::Rect((fullSize.width - centralWidth) / 2, (fullSize.height - centralHeight) / 2,
                    centralWidth, centralHeight), cv::Rect(0, 0, fullSize.width, fullSize.height)
            };
            // The map-centre crop at native scale is both the ranking's query and the first region
            // the search compares, so it is extracted once and shared. Nothing else is extracted
            // early: a local scope, which is the common case, must not pay for a ranking it will
            // never use.
            //
            // The ranking runs at every zoom the search will use, not just the native one. A crop
            // rendered at one zoom is a different picture to the index than the same crop at
            // another, and the field log shows what ranking it at the wrong one costs: a World
            // screenshot ranked Lahai first at factor 2.0 and 0.25 while ranking World first at
            // 1.0, 1.5, 0.75 and 0.5. Lahai is the largest scene in the game, so at any zoom the
            // index was not built at, the scene with the most tiles wins.
            // 仅对超过 2K 高度（如 4K 屏 cropHeight=1512）按高度等比归一化到 1080 基准，
            // 保留 2K/1080P 原生尺度以免缩小后的孤岛（如黑海岸）丧失高倍率匹配细节，同时兼容带鱼屏。
            const double baseScale = fullSize.height > 1080 ? (1080.0 / static_cast<double>(fullSize.height)) : 1.0;
            // Global 冷启动搜索保留全量特征点以追求首轮一击必中；
            // Local512 仅在超高密度区域按 4000 点上限做网格瘦身，避免黑海岸这类海面多、陆地小的极端图被裁掉关键岛屿点。
            const int maxKeypoints = (request.scope == MapViewportSearchScope::Global) ? 0 : 4000;
            const auto checkpoint = [&] { if (interrupted()) throw SearchInterrupted{}; };
            std::vector<SceneRanking> rankings;
#ifdef IMAO_VISUAL_REGRESSION
            const bool reference = request.referenceViewportWork;
#else
            constexpr bool reference = false;
#endif
            std::array<std::array<std::optional<ImageFeatureData>, kFactors.size()>, 2> queryByFactor;
            const auto queryFeatures = [&](size_t regionIndex, size_t factorIndex) -> const ImageFeatureData& {
                auto& cached = queryByFactor[regionIndex][factorIndex];
                if (!cached) {
                    if (interrupted()) throw SearchInterrupted{};
                    const auto& region = regions[regionIndex];
                    const double factor = kFactors[factorIndex];
                    const double effectiveFactor = factor * baseScale;
                    const auto resizeStarted = std::chrono::steady_clock::now();
                    FrameStorage::Scope allocationOrigin(FrameStorage::Origin::ViewportScale);
                    const cv::Mat input = request.mapCrop(region);
                    cv::Mat gray;
                    double resizeMs = 0, grayMs = 0;
                    const bool tiled = ViewportQueryImage::TryGray(input, effectiveFactor, workers, gray);
                    if (!tiled) {
                        cv::Mat query = input;
                        if (std::abs(effectiveFactor - 1.0) > 1e-3) cv::resize(input, query, {},
                            effectiveFactor, effectiveFactor, effectiveFactor > 1.0 ? cv::INTER_CUBIC : cv::INTER_AREA);
                        resizeMs = ElapsedMilliseconds(resizeStarted);
                        const auto grayStarted = std::chrono::steady_clock::now();
                        gray = ImageProcessing::imgToGray(query);
                        grayMs = ElapsedMilliseconds(grayStarted);
                    }
                    const double transformMs = ElapsedMilliseconds(resizeStarted);
                    const auto querySize = gray.size();
                    const auto imageBytes = tiled ? 0 : gray.total() * input.elemSize();
                    if (interrupted()) throw SearchInterrupted{};
                    static std::atomic_uint32_t measuredExtractions{0};
                    const bool measure = request.scope == MapViewportSearchScope::Global ||
                        measuredExtractions.fetch_add(1) < 16;
                    const std::string sample = "viewport-surf-r" + std::to_string(regionIndex) +
                        "-f" + std::to_string(factorIndex);
                    if (measure) Diagnostics::RecordMemory(sample + "-before");
                    ImageFeatureData features;
                    ViewportSurfStatistics statistics;
                    FrameStorage::Scope surfOrigin(FrameStorage::Origin::ViewportSurf);
                    ExtractViewportSurf(gray, features.imgKeypoints, features.imgDescriptors,
                        interrupted, &statistics, maxKeypoints, &workers);
                    ++costs.extractions;
                    costs.keypoints += features.imgKeypoints.size();
                    costs.transformMs += transformMs;
                    costs.detectMs += statistics.detectMilliseconds;
                    costs.describeMs += statistics.describeMilliseconds;
                    if (measure) {
                        Diagnostics::Record("viewport-query-storage", "region=" + std::to_string(regionIndex) +
                            " factor=" + std::to_string(factor) + " width=" + std::to_string(querySize.width) +
                            " height=" + std::to_string(querySize.height) + " imageBytes=" +
                            std::to_string(imageBytes) + " descriptorBytes=" +
                            std::to_string(features.imgDescriptors.total() * features.imgDescriptors.elemSize()) +
                            " request=" + std::to_string(request.requestId) +
                            " grayBytes=" + std::to_string(gray.total() * gray.elemSize()) +
                            " detectorScratchBytes=" + std::to_string(statistics.detectorScratchBytes) +
                            " transformMs=" + std::to_string(transformMs) +
                            (tiled ? " tiled=1" : " tiled=0 resizeMs=" + std::to_string(resizeMs) +
                                " grayMs=" + std::to_string(grayMs)) +
                            " detectMs=" + std::to_string(statistics.detectMilliseconds) +
                            " describeMs=" + std::to_string(statistics.describeMilliseconds) +
                            " detectorWorkers=" + std::to_string(statistics.detectorWorkers) +
                            " descriptorWorkers=" + std::to_string(statistics.descriptorWorkers) +
                            " descriptorWindowPixels=" + std::to_string(statistics.descriptorWindowPixels) +
                            " descriptorMaxWindow=" + std::to_string(statistics.descriptorMaxWindow));
                        Diagnostics::RecordMemory(sample + "-after");
                    }
                    if (interrupted()) throw SearchInterrupted{};
                    const double sx = static_cast<double>(querySize.width) / region.width;
                    const double sy = static_cast<double>(querySize.height) / region.height;
                    for (auto& point : features.imgKeypoints) {
                        if (std::abs(effectiveFactor - 1.0) <= 1e-3) point.pt += cv::Point2f(region.x, region.y);
                        else {
                            point.pt.x = static_cast<float>((point.pt.x + 0.5) / sx - 0.5 + region.x);
                            point.pt.y = static_cast<float>((point.pt.y + 0.5) / sy - 0.5 + region.y);
                        }
                    }
                    cached = std::move(features);
                }
                return *cached;
            };
            // A failed slider preview often repeats the same centre query on
            // the same trees in the full plan. Preserve just the filtered
            // pairs within this request. A rebuild changes the tree identity,
            // even when the selected tiles are identical.
            struct PreviewPairs {
                std::uint64_t tree;
                std::vector<cv::DMatch> matches;
            };
            std::vector<PreviewPairs> previewPairs;
            const ImageFeatureData* previewQuery = nullptr;
            // Always verify every competing scene before accepting a group.
            const auto verify = [&](const SearchPlan& plan, const ImageFeatureData& features,
                                    MapViewportLocalizationResult& out, int& comparisons,
                                    bool& sceneAmbiguity, std::vector<std::uint32_t>* narrow) {
                if (!features.imgDescriptors.empty()) {
                    int acceptedScenes = 0;
                    for (const int sceneId : plan.scenes) {
                        if (interrupted()) throw SearchInterrupted{};
                        ++comparisons;
                        // A scene the plan named is compared against exactly the tiles the plan chose.
                        // No entry means the whole of it, which is what the sweep does.
                        const auto chosen = plan.candidates.find(sceneId);
                        std::vector<std::uint32_t> whole;
                        const std::vector<std::uint32_t>* tiles = nullptr;
                        if (chosen == plan.candidates.end()) {
                            whole = SelectSceneTileIndices(*resources_, sceneId, std::nullopt);
                            tiles = &whole;
                        }
                        else {
                            tiles = &chosen->second;
                        }
                        auto* cache = GetLocalMatcher(*tiles, interrupted, costs, request);
                        if (!cache || !cache->matcher) continue;
                        if (interrupted()) throw SearchInterrupted{};
                        const auto prior = previewQuery == &features
                            ? std::find_if(previewPairs.begin(), previewPairs.end(),
                                [&](const auto& entry) { return entry.tree == cache->builtAt; })
                            : previewPairs.end();
                        std::vector<cv::DMatch> matched;
                        const auto* good = &matched;
                        if (prior != previewPairs.end()) {
                            good = &prior->matches;
                            costs.reusedQueryRows += features.imgDescriptors.rows;
                        } else {
                            std::vector<std::vector<cv::DMatch>> pairs;
                            const auto searchStart = std::chrono::steady_clock::now();
                            cache->matcher->knnMatch(features.imgDescriptors, pairs, 2, &workers, checkpoint);
                            costs.searchMs += ElapsedMilliseconds(searchStart);
                            costs.queryRows += features.imgDescriptors.rows;
                            matched = FilterGoodMatches(pairs);
                        }
                        if (interrupted()) throw SearchInterrupted{};
                        auto attempt = out;
                        attempt.accepted = false;
                        attempt.sceneId = sceneId;
                        attempt.goodMatchCount = attempt.inlierCount = attempt.coveredQuadrants = 0;
                        attempt.inlierRatio = attempt.medianReprojectionError = 0.0;
                        attempt.cropKeypointCount = static_cast<int>(features.imgKeypoints.size());
                        attempt.captureCorners.clear();
                        const auto geometryStart = std::chrono::steady_clock::now();
                        attempt.accepted = TryMatch(features, request.mapCrop, cache->candidates, *good, attempt);
                        if (previewQuery == &features && prior == previewPairs.end())
                            previewPairs.push_back({cache->builtAt, std::move(matched)});
                        costs.geometryMs += ElapsedMilliseconds(geometryStart);
                        if (interrupted()) throw SearchInterrupted{};
                        if (attempt.accepted) ++acceptedScenes;
#ifdef IMAO_VISUAL_REGRESSION
                        if (attempt.accepted && request.experiment) {
                            request.experiment->query = features;
                            request.experiment->tiles = *tiles;
                        }
#endif
                        const bool keep = attempt.accepted || (!out.accepted &&
                            (attempt.inlierCount > out.inlierCount ||
                            (attempt.inlierCount == out.inlierCount && attempt.goodMatchCount > out.goodMatchCount)));
                        if (keep) {
                            if (narrow) *narrow = *tiles;
                            out = std::move(attempt);
                        }
                    }
                    if (acceptedScenes > 1) {
                        sceneAmbiguity = true;
                        out.accepted = false;
                        out.sceneId = 0;
                        out.captureCorners.clear();
                    }
                }
            };
            // The slider supplies a coarse search order, never a map transform.
            // Span at the ends of the observed track was about 990..3290 units.
            // Other scenes, HUD transitions and missing widgets need the full fallback.
            const bool hasSlider = request.sliderY >= 60 && request.sliderY <= 350;
            const double estimate = hasSlider ? 987.0 / (1.0 - 0.70 * (request.sliderY - 60) / 290) : 0.0;
            bool previewAmbiguous = false;
            const auto tryFirstScale = [&](size_t factorIndex) {
                const auto* hint = request.openingHint ? &*request.openingHint : nullptr;
                const auto& ranking = rankings.front();
                if (hint && (!hint->valid || !hint->candidateTileCount || !(hint->radius > 0 && hint->radius <= 512) ||
                    std::find(ranking.scenes.begin(), ranking.scenes.end(), hint->sceneId) == ranking.scenes.end()))
                    return false;
                auto preview = BuildPlans(request, scenes, rankings, checkpoint, costs, !reference);
                if (preview.empty()) return false;
                if (hint) {
                    auto& candidates = preview.front().candidates.at(hint->sceneId);
                    const auto inWindow = [&](auto tile) {
                        return IntersectsPrior(resources_->visualIndex.tiles[tile], *hint);
                    };
                    if (std::none_of(candidates.begin(), candidates.begin() +
                        std::min<size_t>(4, candidates.size()), inWindow)) return false;
                    std::erase_if(candidates, [&](auto tile) { return !inWindow(tile); });
                    costs.openingTried = true;
                } else costs.scaleTried = true;
                auto trial = result;
                int comparisons = 0;
                const auto started = std::chrono::steady_clock::now();
                const auto& query = queryFeatures(0, factorIndex);
                if (!reference) previewQuery = &query;
                verify(preview.front(), query, trial, comparisons, previewAmbiguous, nullptr);
                result.planMilliseconds = (hint ? "opening@" : "slider@") + std::to_string(ranking.factor) + ":" +
                    std::to_string(comparisons) + ":" + std::to_string(int(ElapsedMilliseconds(started)));
                if (previewAmbiguous || !trial.accepted || trial.medianReprojectionError > 1.5 ||
                    trial.inlierCount < (hint ? 32 : 64) || trial.inlierRatio < (hint ? 0.65 : 0.75) ||
                    trial.coveredQuadrants < (hint ? 3 : 4))
                    return false;
                if (hint) {
                    if (trial.sceneId != hint->sceneId ||
                        std::hypot(trial.centerMapCoordinate.x - hint->centerMapCoordinate.x,
                                   trial.centerMapCoordinate.y - hint->centerMapCoordinate.y) > hint->radius)
                        return false;
                } else {
                    const auto span = cv::norm(trial.captureCorners[1] - trial.captureCorners[0]);
                    if (!(span >= estimate * 0.75 && span <= estimate * 1.35)) return false;
                }
                ReportRanking(ranking, trial);
                trial.retrievalRankedSceneCount = ranking.rankedSceneCount;
                trial.retrievalTileCount = static_cast<int>(preview.front().candidates.at(trial.sceneId).size());
                ReportCandidateDistances(preview.front().candidates.at(trial.sceneId), trial);
                trial.plansRun = trial.groupsTried = 1;
                trial.acceptedPlan = 0;
                trial.planMilliseconds = std::move(result.planMilliseconds);
                costs.openingAccepted = hint != nullptr;
                costs.scaleAccepted = !hint;
                result = std::move(trial);
                lastAcceptedFactor_ = ranking.factor;
                workBudget_.Reset();
                return true;
            };
            if (request.scope == MapViewportSearchScope::Global && !scenes.empty() && !regions[0].empty()) {
                // 优先按“上次成功倍率 -> 另一档低开销常用倍率(1.0/0.75) -> 1.5 -> 2.0”的顺序做视觉词典粗搜；
                // 与单场景领先门槛 kRetrievalSceneLead(1.5) 对齐：只要某档已给出单一场景明显领先，
                // 立即早停并跳过高开销的 1.5x / 2.0x 特征提取与打分；若 narrow 未命中仍有 wide/sweep 兜底。
                constexpr double kRetrievalEarlyStopRatio = kRetrievalSceneLead;
                std::vector<std::size_t> factorOrder;
                factorOrder.reserve(kFactors.size());
                const auto pushFactor = [&](double targetFactor) {
                    for (std::size_t idx = 0; idx < kFactors.size(); ++idx) {
                        if (std::abs(kFactors[idx] - targetFactor) <= 1e-6 &&
                            std::find(factorOrder.begin(), factorOrder.end(), idx) == factorOrder.end()) {
                            factorOrder.push_back(idx);
                            break;
                        }
                    }
                };
                pushFactor(lastAcceptedFactor_);
                pushFactor(std::abs(lastAcceptedFactor_ - 1.0) <= 1e-6 ? 0.75 : 1.0);
                for (std::size_t idx = 0; idx < kFactors.size(); ++idx) {
                    if (std::find(factorOrder.begin(), factorOrder.end(), idx) == factorOrder.end()) {
                        factorOrder.push_back(idx);
                    }
                }
                // Try one center crop first. On failure restore the original
                // ranking order and reuse this scale's features and scores.
                std::optional<SceneRanking> measured;
                if ((request.openingHint || hasSlider) &&
                    !workBudget_.Resuming(request.sessionId, request.uiGeneration, request.viewportGeneration)) {
                    const double density = estimate / (baseScale * fullSize.width);
                    const double preferred = !hasSlider ? lastAcceptedFactor_ :
                        density < 0.95 ? 1.0 : density < 1.75 ? 1.5 : 2.0;
                    const auto index = std::find(kFactors.begin(), kFactors.end(), preferred) - kFactors.begin();
                    auto first = RankScenes(queryFeatures(0, index), checkpoint, workers);
                    result.retrievalMilliseconds += first.milliseconds;
                    first.factor = preferred;
                    rankings.push_back(std::move(first));
                    const bool found = rankings.front().valid && tryFirstScale(index);
                    // The controls can appear before the terrain finishes fading
                    // in. Yield once to the opening retry gate. The next frame
                    // always retains the full fallback, even if nothing changed.
                    result.refreshOpening = !found && request.openingFrame && costs.scaleTried && !previewAmbiguous;
                    if (result.refreshOpening) {
                        ReportRanking(rankings.front(), result);
                        result.retrievalRankedSceneCount = rankings.front().rankedSceneCount;
                        result.plansRun = result.groupsTried = 1;
                    }
                    if (found || result.refreshOpening) {
                        result.matcherCacheBytes = localMatcherBytes_;
                        result.costs = costs;
                        result.durationMilliseconds = ElapsedMilliseconds(start);
                        return result;
                    }
                    measured = std::move(rankings.front());
                    rankings.clear();
                }
                for (const std::size_t factorIndex : factorOrder) {
                    const double factor = kFactors[factorIndex];
                    const bool reused = measured && measured->factor == factor;
                    auto ranking = reused ? std::move(*measured) :
                        RankScenes(queryFeatures(0, factorIndex), checkpoint, workers);
                    if (!reused) result.retrievalMilliseconds += ranking.milliseconds;
                    ranking.factor = factor;
                    const bool decisive = ranking.valid && ranking.scenes.size() == 1 &&
                        ranking.ratio >= kRetrievalEarlyStopRatio;
                    rankings.push_back(std::move(ranking));
                    if (decisive) break;
                }
            }
            const auto plans = BuildPlans(request, scenes, rankings, checkpoint, costs);
            {
                // The result carries the most decisive of the four rankings until a plan answers,
                // and the plan that answered replaces it below. That order is deliberate: with no
                // answer, what the ranking believed is the whole of what there is to report, and
                // the most decisive zoom is what the ladder led with.
                const SceneRanking* mostDecisive = nullptr;
                for (const auto& ranking : rankings) {
                    if (!ranking.valid) continue;
                    result.retrievalRankedSceneCount =
                        std::max(result.retrievalRankedSceneCount, ranking.rankedSceneCount);
                    if (!mostDecisive || ranking.ratio > mostDecisive->ratio ||
                        (ranking.ratio == mostDecisive->ratio && ranking.topScore > mostDecisive->topScore)) {
                        mostDecisive = &ranking;
                    }
                }
                if (mostDecisive) ReportRanking(*mostDecisive, result);
            }
            bool sceneAmbiguity = false;
            int acceptedPlan = -1;
            std::vector<std::uint32_t> narrowCandidates;
            // A failed preview is reported separately from resumable ladder groups.
            std::string planRungs = std::move(result.planMilliseconds);
            struct Group { size_t plan, region, factor; };
            std::vector<Group> groups;
            std::array<std::array<int, kFactors.size()>, 2> uses{};
            for (size_t p = 0; p < plans.size(); ++p) {
                if (plans[p].scenes.empty()) continue;
                for (size_t region = 0; region < regions.size(); ++region)
                    for (size_t factor = 0; factor < kFactors.size(); ++factor)
                        if (!plans[p].singleScale || plans[p].factor == kFactors[factor]) {
                            groups.push_back({p, region, factor});
                            ++uses[region][factor];
                        }
            }
            const bool global = request.scope == MapViewportSearchScope::Global;
            if (global) workBudget_.Reranked(result.retrievalSceneId);
            const size_t first = global ? workBudget_.Begin(request.sessionId, request.uiGeneration,
                request.viewportGeneration, groups.size()) : 0;
            std::vector<bool> visitedPlans(plans.size(), false);
            int plansRun = 0;
            for (size_t visited = 0; visited < groups.size(); ++visited) {
                const size_t groupIndex = (first + visited) % groups.size();
                const auto group = groups[groupIndex];
                const int planIndex = static_cast<int>(group.plan);
                const auto& plan = plans[group.plan];
                if (!visitedPlans[group.plan]) { visitedPlans[group.plan] = true; ++plansRun; }
                if (interrupted()) throw SearchInterrupted{};
                const auto groupStart = std::chrono::steady_clock::now();
                int comparisons = 0;
                const auto& features = queryFeatures(group.region, group.factor);
                verify(plan, features, result, comparisons, sceneAmbiguity,
                       planIndex == 0 ? &narrowCandidates : nullptr);
                // Traversal may start in the middle after a budget yield.
                // Count actual consumers instead of assuming the sweep is last.
                if (!reference && --uses[group.region][group.factor] == 0) {
                    if (previewQuery == &features) {
                        previewPairs.clear();
                        previewQuery = nullptr;
                    }
                    queryByFactor[group.region][group.factor].reset();
                }
                ++result.groupsTried;
                if (global) workBudget_.Completed(groupIndex);
                result.nextGroup = static_cast<int>((groupIndex + 1) % groups.size());
                if (!planRungs.empty()) planRungs += ',';
                planRungs += std::string(plan.kind);
                if (plan.singleScale) {
                    std::ostringstream factor; factor << plan.factor;
                    planRungs += "@" + factor.str();
                }
                planRungs += ":" + std::to_string(comparisons) + ":" +
                    std::to_string(static_cast<int64_t>(ElapsedMilliseconds(groupStart)));
                if (result.accepted) {
                    acceptedPlan = planIndex;
                    lastAcceptedFactor_ = kFactors[group.factor];
                }
                if (result.accepted || sceneAmbiguity) { if (global) workBudget_.Reset(); break; }
                // Never stop halfway through an ambiguity group, even if an indivisible
                // OpenCV call overruns the soft budget. Later requests rotate to later groups.
                const auto elapsed = ElapsedMilliseconds(start);
                const bool openingSlice = global && MapViewportWorkBudget::SliceOpening(request.afterOpeningPreview,
                    costs.scaleTried && !costs.scaleAccepted, result.retrievalSceneCount, result.groupsTried, elapsed);
                bool yield = openingSlice || MapViewportWorkBudget::ShouldYield(global, result.groupsTried, elapsed);
#ifdef IMAO_VISUAL_REGRESSION
                if (global && request.replayGroupLimit)
                    yield = *request.replayGroupLimit > 0 && result.groupsTried >= *request.replayGroupLimit;
#endif
                if (visited + 1 < groups.size() && yield) {
                    if (openingSlice) {
                        workBudget_.Sliced(result.retrievalSceneId);
                        result.openingSlice = true;
                    }
                    result.budgetExhausted = true;
                    break;
                }
            }
            result.plansRun = plansRun;
            result.planMilliseconds = planRungs;
            result.acceptedPlan = acceptedPlan;
            // Finally, the ranking of the plan that answered.
            //
            // The four rankings disagree by construction - each zoom ranks the same crop and they
            // do not agree on the winner, which is why every zoom got its own plan. So the ranking
            // worth reporting is the one whose plan produced this answer, and reporting any other
            // makes `retrievalScene` and `scene` disagree exactly when the ranking worked as
            // designed: the field log's scene=9 answer came from plan 1 while the line reported
            // scene=1, and read as a ranking error that had not happened.
            if (acceptedPlan >= 0 && acceptedPlan < static_cast<int>(plans.size())) {
                const int answered = plans[static_cast<std::size_t>(acceptedPlan)].rankingIndex;
                if (answered >= 0 && answered < static_cast<int>(rankings.size())) {
                    ReportRanking(rankings[static_cast<std::size_t>(answered)], result);
                }
            }
            ReportCandidateDistances(narrowCandidates, result);
        }
        catch (const SearchInterrupted&) {
            result.accepted = false;
            Diagnostics::Record("map-viewport-cancelled", "request=" + std::to_string(request.requestId) +
                " session=" + std::to_string(request.sessionId) + " builds=" + std::to_string(costs.builds) +
                " hits=" + std::to_string(costs.hits) + " extractions=" + std::to_string(costs.extractions) +
                " durationMs=" + std::to_string(ElapsedMilliseconds(start)));
        }
        catch (const std::exception& exception) {
            result.accepted = false;
            Diagnostics::Record("map-viewport-failed", "request=" + std::to_string(request.requestId) +
                " error=" + exception.what());
        }
        result.matcherCacheBytes = localMatcherBytes_;
        result.costs = costs;
        result.durationMilliseconds = ElapsedMilliseconds(start);
        return result;
    }

    struct LocalMatcherCache {
        ImageFeatureData candidates;
        std::unique_ptr<OwnedFlannMatcher> matcher;
        std::uint64_t lastUsed = 0;
        std::uint64_t builtAt = 0;
        std::size_t bytes = 0;
        std::size_t weight = 0;
    };

    LocalMatcherCache* GetLocalMatcher(const std::vector<std::uint32_t>& tileIndices,
        const std::function<bool()>& interrupted, MapViewportCosts& costs, const MapViewportLocalizationRequest& request) {
        if (interrupted()) throw SearchInterrupted{};
        // The previous scene has completed geometry verification before this call.
        transientMatcher_.reset();
        if (tileIndices.empty()) return nullptr;
        const std::string key = TileSetKey(tileIndices);
        const bool trace = Diagnostics::MemoryTraceEnabled();
        const auto found = localMatchers_.find(key);
        if (found != localMatchers_.end()) {
            ++costs.hits;
            found->second.lastUsed = ++localMatcherUseCounter_;
            // A hit means this map window was paid for on an earlier visit: the difference between a player
            // who stays in one place and one who teleports is exactly how often this branch is taken.
            if (trace) Diagnostics::Record("local-matcher-cache", "result=hit tiles=" + std::to_string(tileIndices.size()) +
                " keypoints=" + std::to_string(found->second.candidates.imgKeypoints.size()) +
                " entries=" + std::to_string(localMatchers_.size()));
            return &found->second;
        }
        // The cache is bounded by bytes, not by entry count. Counting entries read as "24 small things",
        // while each entry is a candidate set of 6k-36k keypoints plus its FLANN index, 5-19 MB and 12.7 MB
        // on average, so the old cap of 24 could hold 370 MB.
        //
        // The budget is deliberately small. Two measurements settled it (2026-10-02): with a 320 MB budget
        // the cache filled to 24 entries and a roaming session peaked at 1783 MB, while keeping a single
        // entry - every window rebuilt and discarded - held the working set flat around 700 MB through 151
        // rebuilds and 1.8 GB of allocation. So the resident pages came from how many sets were held at
        // once, not from rebuilding: the allocator reuses the freed slots when the same sizes come back.
        // A few entries keep the easy hits (the window the player is in and its neighbours) without turning
        // the cache into a second copy of the map.
        //
        // IMAO_LOCAL_MATCHER_CACHE=1 keeps a single entry, which is the experiment that established this.
        static const bool singleEntry = [] {
            char value[8]{}; std::size_t length = 0;
            return getenv_s(&length, value, sizeof(value), "IMAO_LOCAL_MATCHER_CACHE") == 0 && value[0] == '1';
        }();
        // The budget is the dial between two costs that pull against each other, measured on this machine
        // (2026-10-02): every search that misses rebuilds a candidate copy and trains a FLANN index over it,
        // while the shipped knnMatch itself costs 0.1-0.4 ms. A larger budget means fewer rebuilds and more
        // memory held; a smaller one means the reverse. IMAO_LOCAL_MATCHER_BYTES_MB overrides it, so the
        // settings can be compared one session each without a rebuild - the choice is seconds of latency
        // against hundreds of megabytes, and that is not a choice to make by estimate.
        const std::size_t configuredBudgetMb = [] {
            char value[16]{}; std::size_t length = 0;
            if (getenv_s(&length, value, sizeof(value), "IMAO_LOCAL_MATCHER_BYTES_MB") != 0 || value[0] == '\0') return std::size_t{0};
            return static_cast<std::size_t>(std::strtoul(value, nullptr, 10));
        }();
        const std::size_t configuredEntries = [] {
            char value[16]{}; std::size_t length = 0;
            if (getenv_s(&length, value, sizeof(value), "IMAO_LOCAL_MATCHER_ENTRIES") != 0 || value[0] == '\0') return std::size_t{0};
            return static_cast<std::size_t>(std::strtoul(value, nullptr, 10));
        }();
        const std::size_t byteBudget = singleEntry ? 0
            : (configuredBudgetMb > 0 ? configuredBudgetMb * 1024 * 1024 : 48 * 1024 * 1024);
        // Sixteen entries, not eight. The count bound exists so the cache cannot grow into a second
        // copy of the map, and the byte budget is what actually enforces that; but eight was below
        // the nine scenes a sweep compares, so the sweep's ninth matcher evicted its first and every
        // pass rebuilt all nine. At the sizes a window now has - about 3 MB each - nine of them fit
        // inside the byte budget with room to spare, and the count bound was the only thing left
        // making the sweep churn.
        const std::size_t entryBudget = singleEntry ? 1 : (configuredEntries > 0 ? configuredEntries : 16);
        const auto makeRoom = [&](size_t bytes) {
            const auto evicted = ViewportCacheBudget::MakeRoom(localMatchers_, localMatcherWeight_,
                bytes, byteBudget, entryBudget, [](const auto& entry) { return entry.weight; });
            localMatcherEvictions_ += evicted;
            if (evicted) {
                localMatcherBytes_ = 0;
                for (const auto& entry : localMatchers_) localMatcherBytes_ += entry.second.bytes;
                FrameStorage::viewportCacheBytes.store(localMatcherBytes_, std::memory_order_relaxed);
            }
        };
        const auto selectionStart = std::chrono::steady_clock::now();
        const size_t before = localMatcherBytes_;
        LocalMatcherCache cache;
        cache.candidates = [&] {
            FrameStorage::Scope owner(FrameStorage::Origin::ViewportCandidates);
            const auto rows = SelectCandidateRows(*resources_, tileIndices, interrupted);
            if (rows.empty()) return ImageFeatureData{};
            const ScopedFeatureRows source(resources_->map, ScopedFeatureRows::Reader::Viewport);
            const auto view = source.Rows();
            const auto unique = UniqueFeatureRows(view, rows, interrupted);
            const auto reservation = ViewportCacheBudget::Reservation(unique.size(),
                resources_->map.imgDescriptors.cols, sizeof(cv::KeyPoint), byteBudget, OwnedFlannMatcher::TreeCount);
            if (reservation || (singleEntry && !unique.empty())) makeRoom(reservation);
            if (UseCompactViewportIndex() && resources_->map.imgDescriptors.cols == ViewportFlann::PackedIndex::Width &&
                unique.size() <= ViewportFlann::PackedIndex::MaxRows)
                return MaterializeEncodedRows(view, unique, interrupted);
            return MaterializeUniqueRows(view, unique, interrupted);
        }();
        const double prepareMs = ElapsedMilliseconds(selectionStart);
        costs.candidatesMs += prepareMs;
        const auto buildStart = std::chrono::steady_clock::now();
        if (cache.candidates.imgDescriptors.empty()) return nullptr;
        if (interrupted()) throw SearchInterrupted{};
        const bool packed = cache.candidates.imgDescriptors.type() == CV_8UC1;
        const auto count = cache.candidates.imgDescriptors.rows;
        {
            FrameStorage::Scope owner(FrameStorage::Origin::ViewportMatcher);
            std::vector<ViewportFlann::PackedIndex::Encoding> encodings;
            if (packed)
                encodings = ViewportFlann::PackedIndex::Encodings(count, cache.candidates.descriptorEncoding);
            cache.matcher = std::make_unique<OwnedFlannMatcher>(cache.candidates.imgDescriptors, [&] {
                if (interrupted()) throw SearchInterrupted{};
            }, std::move(encodings));
        }
        ++costs.builds;
        costs.buildMs += ElapsedMilliseconds(buildStart);
        if (interrupted()) throw SearchInterrupted{};
        cache.builtAt = cache.lastUsed = ++localMatcherUseCounter_;
        const size_t descriptorBytes = cache.matcher->DescriptorBytes();
        const size_t indexBytes = cache.matcher->IndexBytes();
        const size_t pointBytes = cache.candidates.imgKeypoints.capacity() * sizeof(cv::KeyPoint);
        cache.bytes = descriptorBytes + indexBytes + pointBytes +
            cache.candidates.descriptorEncoding.capacity() * sizeof(ImageFeatureData::DescriptorEncoding);
        cache.weight = packed ? pointBytes + size_t(count) * 128 * sizeof(float) +
            ViewportCacheBudget::FloatTreeWeight(count) : cache.bytes;
        if (trace) Diagnostics::Record("local-matcher-build", "candidateMs=" +
            std::to_string(prepareMs) + " indexMs=" + std::to_string(ElapsedMilliseconds(buildStart)) +
            " heldBeforeBytes=" + std::to_string(before) + " heldAtBuildBytes=" +
            std::to_string(localMatcherBytes_) + " buildingBytes=" + std::to_string(cache.bytes));
        // Correlate repeats within a run without inferring tile identity from byte counts.
        const auto source = " session=" + std::to_string(request.sessionId) +
            " request=" + std::to_string(request.requestId) + " tileSetHash=" + std::to_string(std::hash<std::string>{}(key)) +
            " packed=" + std::to_string(packed) + " admissionBytes=" + std::to_string(cache.weight);
        if (!singleEntry && cache.weight > byteBudget) {
            // Use oversized candidates for this request without discarding warm
            // entries or retaining a wide search beyond the request's lifetime.
            Diagnostics::Record("local-matcher-storage", "cacheable=0 descriptorBytes=" +
                std::to_string(descriptorBytes) + " indexBytes=" + std::to_string(indexBytes) +
                " entryBytes=" + std::to_string(cache.bytes) + " heldBytes=" +
                std::to_string(localMatcherBytes_) + " budgetBytes=" + std::to_string(byteBudget) + source);
            transientMatcher_.emplace(std::move(cache));
            return &*transientMatcher_;
        }
        makeRoom(cache.weight);
        Diagnostics::Record("local-matcher-storage", "descriptorBytes=" + std::to_string(descriptorBytes) +
            " indexBytes=" + std::to_string(indexBytes) + " entryBytes=" + std::to_string(cache.bytes) +
            " heldBytes=" + std::to_string(localMatcherBytes_) + " budgetBytes=" + std::to_string(byteBudget) + source);
        if (trace) Diagnostics::Record("local-matcher-cache", "result=miss tiles=" + std::to_string(tileIndices.size()) +
            " keypoints=" + std::to_string(cache.candidates.imgKeypoints.size()) + " bytes=" +
            std::to_string(cache.bytes) + " entries=" + std::to_string(localMatchers_.size()) +
            " held=" + std::to_string(localMatcherBytes_) + " budget=" + std::to_string(byteBudget) +
            " evictions=" + std::to_string(localMatcherEvictions_) +
            (singleEntry ? " mode=single-entry" : ""));
        const auto inserted = localMatchers_.emplace(key, std::move(cache));
        localMatcherBytes_ += inserted.first->second.bytes;
        localMatcherWeight_ += inserted.first->second.weight;
        if (FrameStorage::stageSink) {
            FrameStorage::viewportCacheBytes.store(localMatcherBytes_, std::memory_order_relaxed);
            if (localMatchers_.size() == 1) FrameStorage::Mark("matcher-built");
        }
        // A memory reading on every rebuild, not on a timer: the question is whether the pages a rebuild
        // allocates go back to the system when the entry is evicted, and only a reading taken here can
        // answer it. Misses are rare enough (tens a session) that this stays cheap.
        Diagnostics::RecordMemory(std::string("local-matcher-built") + (singleEntry ? "-single" : "") +
            "Mb" + std::to_string(inserted.first->second.bytes / (1024 * 1024)) +
            "Entries" + std::to_string(localMatchers_.size()));
        return &inserted.first->second;
    }

    void Worker(std::stop_token token) {
        const Diagnostics::ThreadRole threadRole(L"IMao.viewport");
        FrameStorage::Scope workerOrigin(FrameStorage::Origin::ViewportWork);
        ViewportWorkerPool workers;
        while (!token.stop_requested()) {
            MapViewportLocalizationRequest request;
            uint64_t epoch = 0;
            {
                std::unique_lock lock(mutex_);
                WaitForViewportWork(condition_, lock,
                    [&] { return token.stop_requested() || request_.has_value(); },
                    !localMatchers_.empty() || workers.HasHelpers(), [&] {
                        workers.Trim();
                        const auto bytes = localMatcherBytes_;
                        const auto entries = localMatchers_.size();
                        localMatchers_.clear();
                        localMatcherBytes_ = localMatcherWeight_ = 0;
                        FrameStorage::viewportCacheBytes.store(0, std::memory_order_relaxed);
                        FrameStorage::Mark("matcher-trim");
                        Diagnostics::Record("map-viewport-cache-trim", "reason=idle entries=" +
                            std::to_string(entries) + " releasedBytes=" + std::to_string(bytes));
                    });
                if (token.stop_requested()) return;
                epoch = epoch_.load();
                request = std::move(*request_);
                request_.reset();
            }
            ReproCapture::Scope reproViewport({{"captureRun", request.sessionId}, {"frameId", request.frameId},
                {"requestId", request.requestId}, {"stage", "map-viewport-worker"}});
            auto result = Locate(request, [&] { return token.stop_requested() || epoch_.load() != epoch; }, workers);
            transientMatcher_.reset();
            {
                std::scoped_lock lock(mutex_);
                if (!token.stop_requested() && epoch_.load() == epoch) result_ = std::move(result);
            }
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::jthread worker_;
    std::atomic_uint64_t epoch_{0};
    bool ready_ = false;
    MapViewportWorkBudget workBudget_;
    std::shared_ptr<const RuntimeFeatureResources> resources_;
    std::optional<LocalMatcherCache> transientMatcher_;
    std::unordered_map<std::string, LocalMatcherCache> localMatchers_;
    std::size_t localMatcherBytes_ = 0;
    std::size_t localMatcherWeight_ = 0;
    std::uint64_t localMatcherEvictions_ = 0;
    std::uint64_t localMatcherUseCounter_ = 0;
    std::optional<MapViewportLocalizationRequest> request_;
    std::optional<MapViewportLocalizationResult> result_;
    // The worker owns the vocabulary. Helpers only read its index during
    // synchronous batches, and finish before the worker resumes ranking.
    std::unique_ptr<ViewportFlann::Vocabulary> vocabularyIndex_;
    // 记录最近一次成功定位命中的缩放倍率，供 Local512 优先复用。
    double lastAcceptedFactor_ = 1.0;
};

MapViewportRuntime& Runtime() {
    static MapViewportRuntime runtime;
    return runtime;
}
}

bool MapViewportLocalizer::Initialize(std::shared_ptr<const RuntimeFeatureResources> resources, std::string& error) {
    return Runtime().Initialize(std::move(resources), error);
}

void MapViewportLocalizer::Shutdown() {
    Runtime().Shutdown();
}

bool MapViewportLocalizer::IsReady() {
    return Runtime().Ready();
}

bool MapViewportLocalizer::Submit(MapViewportLocalizationRequest request) {
    return Runtime().Submit(std::move(request));
}

bool MapViewportLocalizer::TryTakeLatestResult(MapViewportLocalizationResult& result) {
    return Runtime().Take(result);
}

const char* MapViewportLocalizer::ScopeName(MapViewportSearchScope scope) {
    switch (scope) {
    case MapViewportSearchScope::Local512: return "local-512";
    case MapViewportSearchScope::Global: return "global";
    }
    return "unknown";
}

void MapViewportLocalizer::CancelPending() { Runtime().CancelPending(); }
