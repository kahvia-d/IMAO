// Test-only stream consumer. FFmpeg runs outside this process so decoding and
// player buffers are not charged to the recognition workers.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "App/MapUiStateController.h"
#include "App/MapUiVisualDetector.h"
#include "App/MapViewportLocalizer.h"
#include "App/MapViewportFreshness.h"
#include "App/ViewportSchedule.h"
#include "App/ViewportSearchWindow.h"
#include "ViewportPartitions.h"
#include "ViewportFeatures.h"
#include "App/MinimapHudEvidence.h"
#include "App/MinimapResumePolicy.h"
#include "App/MapPlayerReference.h"
#include "Coordinate/VisualLocalization/DenseMapConfirmer.h"
#include "Coordinate/VisualLocalization/GlobalVisualLocalizer.h"
#include "Coordinate/VisualLocalization/RecoveryPolicy.h"
#include "Coordinate/locationCalculator/ScreenCoordinate.h"
#include "Runtime/FrameStorageTrace.h"
#include "Runtime/LayeredMapState.h"
#include "Feature/Match/LayerMatchReuse.h"
#include "Coordinate/IdentifyWorldCoordinates/CtcCoordinateRecognizer.h"
#include "Coordinate/IdentifyWorldCoordinates/CoordinateHandoff.h"
#include "Coordinate/IdentifyWorldCoordinates/CoordinateTrust.h"
#include "Coordinate/IdentifyWorldCoordinates/OcrCoordinateGate.h"
#include "Runtime/ResourceSnapshotContext.h"
#include <psapi.h>
#include <zlib.h>
#include <fcntl.h>
#include <io.h>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <thread>

namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using Path = std::filesystem::path;

double Elapsed(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

Json Counters() {
    PROCESS_MEMORY_COUNTERS_EX memory{};
    FILETIME created{}, exited{}, kernel{}, user{};
    const auto process = GetCurrentProcess();
    if (!GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)) ||
        !GetProcessTimes(process, &created, &exited, &kernel, &user))
        throw std::runtime_error("process counters unavailable");
    const auto ticks = [](FILETIME t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    const auto mats = FrameStorage::ActiveAllocator()->Read();
    if (mats.trackingFailures) throw std::runtime_error("incomplete matrix accounting");
    uint64_t allocated = 0;
    for (const auto& activity : mats.activity) allocated += activity.allocatedBytes;
    return {{"cpuSeconds", (ticks(kernel) + ticks(user)) / 1e7},
        {"wsBytes", memory.WorkingSetSize}, {"peakWsBytes", memory.PeakWorkingSetSize},
        {"privateBytes", memory.PrivateUsage}, {"peakCommitBytes", memory.PeakPagefileUsage},
        {"pageFaults", memory.PageFaultCount},
        {"matAllocatedBytes", allocated}, {"matPeakBytes", mats.matPeakBytes}, {"matLiveBytes", mats.matLiveBytes}};
}

template<class Worker, class Request, class Result>
void Match(Request request, Result& result) {
    const auto id = request.requestId;
    if (!Worker::Submit(std::move(request))) throw std::runtime_error("localizer refused frame");
    const auto start = Clock::now();
    while (!Worker::TryTakeLatestResult(result)) {
        if (Elapsed(start) > 30) throw std::runtime_error("localizer timed out");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (result.requestId != id || result.frameId != id) throw std::runtime_error("stale localization result");
}

// At max speed compute each request once, then deliver it when its measured
// duration has elapsed on the video timeline. Paced playback uses the real
// asynchronous worker so visible cancellations can actually interrupt it.
class ViewportSession {
    using Time = Clock::time_point;
    using Scope = MapViewportSearchScope;
    using Result = MapViewportLocalizationResult;
    MapViewportPredictor predictor_;
    ViewportSearchWindow window_;
    MapViewportFreshness freshness_;
    MapViewportTrail trail_;
    WorldSearchPriorIndex priors_;
    std::optional<WorldSearchPrior> hint_;
    Time opened_{}, motion_{}, submitted_{}, deferred_{}, due_{};
    std::int64_t fixed_ = 0;
    uint64_t generation_ = 0, pending_ = 0;
    Scope scope_ = Scope::Global;
    MapViewportFrame source_, conflictFrame_;
    MapViewportPrediction conflict_;
    std::optional<Result> simulated_;
    bool visible_ = false, first_ = true;
    bool refreshOpening_ = false;
    Time hiddenSince_{};

    void Cancel(Json& event, const char* reason) {
        if (!pending_) return;
        event["cancel"] = reason;
        event["cancelId"] = pending_;
        if (window_.Open()) MapViewportLocalizer::CancelPending(); // Close already cancelled on exit.
        pending_ = 0;
        trail_ = {};
        source_ = {};
        simulated_.reset();
        submitted_ = {};
    }

    void Receive(const Result& result, const MapViewportFrame& frame, Time now, Json& event) {
        if (result.requestId != pending_ || result.frameId != pending_ ||
            result.viewportGeneration != generation_ || result.sessionId != 1 || result.uiGeneration != generation_)
            throw std::runtime_error("stale viewport session result");
        event["resultId"] = pending_;
        event["resultScope"] = MapViewportLocalizer::ScopeName(result.scope);
        event["latencyMs"] = ViewportSchedule::Millis(now) - ViewportSchedule::Millis(submitted_);
        event["computeMs"] = result.durationMilliseconds;
        event["builds"] = result.costs.builds;
        event["hits"] = result.costs.hits;
        event["groups"] = result.groupsTried;
        event["extractions"] = result.costs.extractions;
        event["prefixTiles"] = result.costs.prefixTiles;
        event["reusedQueryRows"] = result.costs.reusedQueryRows;
        event["openingTried"] = result.costs.openingTried;
        event["openingAccepted"] = result.costs.openingAccepted;
        event["scaleTried"] = result.costs.scaleTried;
        event["scaleAccepted"] = result.costs.scaleAccepted;
        event["plan"] = result.planMilliseconds;
        event["inliers"] = result.inlierCount;
        event["budgetExhausted"] = result.budgetExhausted;
        event["openingSlice"] = result.openingSlice;
        if (!result.accepted) {
            refreshOpening_ = result.refreshOpening;
            event["result"] = result.refreshOpening ? "refresh-opening" : "miss";
            return;
        }
        MapViewportPrediction pose{result.sceneId, result.centerMapCoordinate, result.captureCorners};
        MapViewportPrediction bridged, current;
        predictor_.GetPrediction(current);
        const bool compatible = source_.Compatible(frame);
        const bool direct = compatible && MapViewportPredictor::TryBridgePrediction(source_.tracking, frame.tracking, pose, bridged);
        if (!direct && (!compatible || now - submitted_ > ViewportSchedule::MaxBridgeAge ||
                       !trail_.TryBridge(source_.tracking, frame.tracking, pose, bridged))) {
            event["result"] = "bridge-rejected";
            submitted_ = {};
            conflictFrame_ = {};
            return;
        }
        event["viaMiddle"] = !direct;
        if (ViewportSchedule::Conflicts(current, bridged) &&
            (!conflictFrame_.Compatible(frame) || !MapViewportPredictor::CanConfirmAfterBridge(
                conflictFrame_.tracking, frame.tracking, conflict_, bridged, ViewportSchedule::CenterTolerance,
                ViewportSchedule::ScaleTolerance))) {
            conflict_ = bridged;
            conflictFrame_ = frame;
            event["result"] = "conflict";
            return;
        }
        if (!Scene::IsRuntimeApproved(bridged.sceneId) || bridged.captureCorners.size() != 4 ||
            !std::isfinite(bridged.centerMapCoordinate.x) || !std::isfinite(bridged.centerMapCoordinate.y) ||
            !(cv::norm(bridged.captureCorners[1]-bridged.captureCorners[0]) >= 1) ||
            !(cv::norm(bridged.captureCorners[3]-bridged.captureCorners[0]) >= 1))
            throw std::runtime_error("invalid viewport geometry");
        conflictFrame_ = {};
        predictor_.Confirm(bridged.sceneId, bridged.centerMapCoordinate, bridged.captureCorners);
        fixed_ = ViewportSchedule::Millis(now);
        event["result"] = "committed";
    }

public:
    Json Frame(const RuntimeFeatureResources& resources, const cv::Mat& crop, uint64_t id,
               Time now, bool simulated, const MapUiStateUpdate& ui, bool display, int sliderY, const VisualLocalizationCandidate* hint) {
        Json event = {{"visible", false}, {"active", !crop.empty()}};
        window_.Observe(ui.current, id);
        if (crop.empty()) {
            Cancel(event, "closed");
            conflictFrame_ = {};
            predictor_.Reset();
            return event;
        }
        const bool enter = ui.changed && window_.Open();
        if (enter) {
            Cancel(event, "transition");
            ++generation_;
            predictor_.Reset();
            motion_ = submitted_ = deferred_ = {};
            conflictFrame_ = {};
            fixed_ = 0;
            first_ = true;
            refreshOpening_ = false;
            visible_ = false;
            hiddenSince_ = opened_ = now;
            hint_.reset();
            if (hint) {
                auto prior = priors_.Build(resources, ViewportSchedule::Snap(hint->mapCenter), 512, hint->sceneId);
                if (prior.valid && prior.candidateTileCount) hint_ = prior;
            }
            event["enter"] = true;
            event["prior"] = hint_.has_value();
        }
        event["generation"] = generation_;
        event["sliderY"] = sliderY;
        MapViewportPrediction pose;
        double scale = 1;
        const bool moving = predictor_.ObserveFrame(crop, pose, nullptr, &scale);
        const MapViewportFrame frame{crop.size(), predictor_.TrackingFrame()};
        if (moving) motion_ = now;
        event["moving"] = moving;
        bool fallback = false;
        if (pending_) {
            Result result;
            const bool ready = simulated ? now >= due_ : MapViewportLocalizer::TryTakeLatestResult(result);
            if (ready) {
                if (simulated) result = std::move(simulated_.value());
                Receive(result, frame, now, event);
                fallback = !result.accepted && scope_ != Scope::Global;
                pending_ = 0;
                trail_ = {};
                simulated_.reset();
                source_ = {};
            } else {
                trail_.Record(predictor_.TrackingFrame());
                const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(now - submitted_).count();
                if (freshness_.Due(scope_ == Scope::Global, age, ViewportSchedule::Millis(now))) {
                    bool openingFade = false;
                    const bool bridgeable = source_.Compatible(frame) &&
                        MapViewportPredictor::CanRetainRequestFrame(source_.tracking, frame.tracking,
                            freshness_.AfterOpeningPreview() ? &openingFade : nullptr);
                    event["freshness"] = openingFade ? "terrain-appeared" : bridgeable ? "retained" : "bridge-lost";
                    if (freshness_.Observe(bridgeable, openingFade)) Cancel(event, "stale");
                }
                if (pending_ && age > 20000) Cancel(event, "timeout");
            }
        }
        predictor_.GetPrediction(pose);
        const bool anchored = predictor_.IsCurrentFrameAnchored();
        if (!pending_) {
            const auto d = ViewportSchedule::Decide({now, submitted_, motion_, fixed_, std::chrono::milliseconds(500),
                anchored, hint_.has_value(), true, moving ? scale : 1., predictor_.SmallVerifiedMotion(),
                refreshOpening_}, pose, deferred_);
            if (!fallback && d.minorDeferred) event["minorDeferred"] = true;
            if (fallback || d.submit) {
                MapViewportLocalizationRequest request;
                request.sessionId = 1;
                request.viewportGeneration = request.uiGeneration = generation_;
                request.viewportRevision = pose.revision;
                request.frameId = request.requestId = id;
                source_ = frame;
                request.mapCrop = crop.clone();
                request.afterOpeningPreview = refreshOpening_ && d.global();
                request.openingFrame = enter && !fallback && d.global();
                if (request.openingFrame) request.openingHint = hint_;
                if (!fallback && d.usePrediction)
                    request.prior = priors_.Build(resources, pose.centerMapCoordinate, 512, pose.sceneId);
                else if (!fallback && d.usePrior) request.prior = hint_;
                scope_ = request.scope = request.prior && request.prior->valid ? Scope::Local512 : Scope::Global;
                if (scope_ == Scope::Global) request.sliderY = sliderY;
                submitted_ = now;
                freshness_.Reset(refreshOpening_);
                refreshOpening_ = false;
                pending_ = id;
                event["submit"] = MapViewportLocalizer::ScopeName(scope_);
                event["requestId"] = id;
                if (simulated) {
                    Match<MapViewportLocalizer>(std::move(request), simulated_.emplace());
                    due_ = now + std::chrono::duration_cast<Clock::duration>(
                        std::chrono::duration<double, std::milli>(simulated_->durationMilliseconds));
                } else if (!window_.Submit(window_.FirstFrame(), std::move(request))) {
                    throw std::runtime_error("viewport request refused");
                }
            }
        }
        event["pending"] = pending_;
        const bool shown = display && anchored && pose.confidence >= 2 && pose.sceneId && pose.captureCorners.size() == 4;
        if (shown) {
            event.update(Json{{"visible", true}, {"scene", pose.sceneId}, {"x", pose.centerMapCoordinate.x},
                {"y", pose.centerMapCoordinate.y}, {"span", cv::norm(pose.captureCorners[1] - pose.captureCorners[0])}});
            if (!visible_) {
                event[first_ ? "firstMs" : "recoverMs"] = ViewportSchedule::Millis(now) -
                    ViewportSchedule::Millis(first_ ? opened_ : hiddenSince_);
                first_ = false;
            }
        } else if (visible_) hiddenSince_ = now;
        visible_ = shown;
        return event;
    }
};

// UI evidence and periodic matcher probes are sampled on the video timeline.
// Deliberately no synthetic keyboard input, remembered player position or OCR.
// Save only the small, already positioned minimaps in the requested windows.
// Each trial starts from a fresh index and its real lead-in. Synthetic time
// never reaches the regular OCR, tracking, or floor timeline.
class LayerTrials {
    struct Frame {
        int scene;
        Coordinate center;
        ImageFeatureData features;
        cv::Mat normalized;
    };
    struct Trial { int lead, first, last, extra; std::string floor; };
    std::vector<Trial> plan_;
    std::map<int, Frame> frames_;
    Path features_;
public:
    void Start(const Json& config, const Path& features) {
        if (!config.contains("layerTrials")) return;
        features_ = features;
        int64_t retained = 0, added = 0;
        for (const auto& item : config.at("layerTrials")) {
            Trial trial{item.at("lead"),item.at("first"),item.at("last"),item.at("extra"),item.at("floor")};
            if (trial.lead < 0 || trial.first < trial.lead || trial.last < trial.first ||
                trial.last >= config.at("count").get<int>() || trial.extra <= 0 ||
                (retained += int64_t(trial.last)-trial.lead+1) > 256 || (added += trial.extra) > 2400)
                throw std::runtime_error("invalid layer trial bounds");
            plan_.push_back(std::move(trial));
        }
    }
    void Capture(int index, int scene, Coordinate center, const ImageFeatureData& features, const cv::Mat& normalized) {
        for (const auto& trial : plan_) {
            if (index < trial.lead || index > trial.last) continue;
            frames_.emplace(index,Frame{scene,center,features,normalized});
            return;
        }
    }
    Json Run(int fps, const std::shared_ptr<const RuntimeFeatureResources>& resources) {
        Json rows = Json::array();
        for (const auto& trial : plan_) {
            LayeredMap::Reset();
            LayeredMap::Install(features_,LayeredMap::DescriptorStorage::FileBacked,[resources] { return resources; });
            const auto replay = [&](int tick, const Frame& frame) {
                return LayeredMap::ReplayMinimap(frame.features,frame.scene,frame.center.x,frame.center.y,
                    double(tick)/fps,*resources,frame.normalized);
            };
            Json anchor;
            for (int i=trial.lead; i<=trial.last; ++i) {
                auto it = frames_.find(i);
                if (it != frames_.end()) anchor = replay(i,it->second);
                else if (i >= trial.first)
                    throw std::runtime_error("no positioned minimap for layer trial sample " + std::to_string(i));
            }
            const bool initial = !anchor.at("uncertain").get<bool>() && anchor.at("floor") == trial.floor;
            int correct = 0, inactive = 0, uncertain = 0, wrong = 0, centerUsed = 0;
            const int span = trial.last-trial.first;
            for (int tick=1; tick<=trial.extra; ++tick) {
                // Start at the last image, walk back to the first and return.
                const int index = span ? trial.first + std::abs(tick%(2*span)-span) : trial.first;
                const auto result = replay(trial.last+tick,frames_.at(index));
                if (result.at("centerUsed").get<bool>()) ++centerUsed;
                if (result.at("uncertain").get<bool>()) ++uncertain;
                else if (result.at("floor") == trial.floor) ++correct;
                else if (result.at("floor") == "") ++inactive;
                else ++wrong;
            }
            rows.push_back({{"first",trial.first},{"last",trial.last},{"samples",trial.extra},{"initial",initial},
                {"correct",correct},{"inactive",inactive},{"uncertain",uncertain},{"wrong",wrong},{"centerUsed",centerUsed}});
        }
        return rows;
    }
};

class Probes {
    LayerTrials trials_;
    std::shared_ptr<const RuntimeFeatureResources> resources_;
    MinimapHudEvidence hud_;
    MapUiStateController state_;
    std::optional<VisualLocalizationCandidate> previous_;
    std::vector<int> viewportLimits_;
    bool mixed_ = false;
    bool completeMinimap_ = false;
    bool viewportSlider_ = false, referenceViewportWork_ = false;
    bool layers_ = false, reuseLayerMatches_ = false;
    std::unique_ptr<CtcCoordinateRecognizer> layerOcr_;
    CoordinateHandoff layerHandoff_;
    CoordinateTrust::Trust layerTrust_;
    OcrCoordinateGate::Lock layerAnchor_;
    double anchorAt_ = 0;
    MinimapResumePolicy resume_;
    std::optional<MinimapResumeHint> lastFix_, mapArrow_;
    cv::Mat arrowTerrain_;
    uint64_t mapSession_ = 0;
    bool mapOpen_ = false;
    bool solvedOnOpen_ = false;

    static Clock::time_point ReplayTime(double seconds) {
        return Clock::time_point{} + std::chrono::hours(1) +
            std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
    }

    // Visual recovery uses the same two-capture confirmation as the client.
    // Readout recovery below separately checks the first confirmed map solve.
    bool ResumeMinimap(uint64_t id, const cv::Mat& normalized, const ImageFeatureData& features,
                       VisualLocalizationCandidate& candidate, Json& probe) {
        const auto now = ReplayTime(double(id-1)/fps_);
        const auto attempt = resume_.NextAttempt(mapSession_, id, now);
        if (!attempt) return false;
        const auto& hint = attempt->hint;
        const auto& p = hint.position;
        const auto scale = Scene::MinimapScale(p.sceneId);
        bool ok = GlobalVisualLocalizer::TrackNearby(normalized, features, p.sceneId, {p.x,p.y}, 256., candidate)
            && HasReacquisitionSupport(candidate.affineEstimated, candidate.inlierCount,
                                       candidate.inlierRatio, candidate.coveredQuadrants);
        if (!ok) {
            candidate = {};
            candidate.sceneId = p.sceneId;
            candidate.mapCenter = {p.x,p.y};
            candidate.scale = scale;
            ok = DenseMapConfirmer::Confirm(normalized,p.sceneId,{p.x,p.y},scale).accepted;
            if (!ok && hint.source == MinimapResumeSource::MapViewport && !arrowTerrain_.empty()) {
                MinimapTerrainEvidence::Motion motion;
                ok = MinimapTerrainEvidence::TrackContours(arrowTerrain_, normalized, motion, 24, true);
                if (ok) candidate.mapCenter = {p.x - motion.shift.x * scale, p.y - motion.shift.y * scale};
            }
        }
        const bool confirmed = resume_.Observe(*attempt, ok,
            {candidate.sceneId,candidate.mapCenter.x,candidate.mapCenter.y},now);
        probe["resume"] = {{"source",MinimapResumePolicy::SourceName(hint.source)},
            {"supported",ok},{"confirmed",confirmed}};
        return confirmed;
    }

    // Offline layer probes have no asynchronous OCR queue. Use two distinct
    // readings and the visual scene, never infer a scene or floor from text.
    void ProbeLayers(Json& probe, const CapturePixels& image, uint64_t id, const ImageFeatureData& features,
                     const cv::Mat& normalized, const VisualLocalizationCandidate& candidate, bool accepted) {
        const double seconds = double(id-1) / fps_;
        if (accepted) {
            if (candidate.sceneId != layerAnchor_.sceneId) layerHandoff_.Reset();
            layerAnchor_ = {true, candidate.sceneId, candidate.mapCenter, Scene::Find(candidate.sceneId)->scale};
            layerTrust_.NoteVisualMatch(candidate.sceneId, candidate.mapCenter, seconds);
            solvedOnOpen_ = false;
            anchorAt_ = seconds;
        }
        const auto roi = CtcCoordinateRecognizer::Region(image.size());
        const auto read = layerOcr_->Recognize(image(roi), false);
        bool useReading = false;
        const bool recovering = !layerAnchor_.valid && solvedOnOpen_ && layerTrust_.HasScene();
        if (!read.is_null() && (recovering || (layerAnchor_.valid && seconds - anchorAt_ <= 1.5))) {
            const int sceneId = recovering ? layerTrust_.Scene() : layerAnchor_.sceneId;
            const auto* scene = Scene::Find(sceneId);
            const double x = read["xy"][0], y = read["xy"][1];
            const Coordinate map{x * scene->scale + scene->originX, y * scene->scale + scene->originY};
            probe["readout"] = {{"x",map.x},{"y",map.y},{"z",read["z"]}};
            layerAnchor_.secondsSinceLock = seconds - anchorAt_;
            const auto when = ReplayTime(seconds);
            const float score = read["xyScore"].get<float>();
            const bool reachable = !recovering || layerTrust_.Choose(sceneId, {{map, score}}, seconds).has_value();
            if (reachable && OcrCoordinateGate::Acceptable({true, sceneId, map, score},
                    layerAnchor_, OcrCoordinateGate::Config{})) {
                if (layerHandoff_.ConfirmReadout(id, when, sceneId, x, y) && !accepted) {
                    useReading = true;
                    if (recovering) {
                        probe["mapReadoutRecovery"] = true;
                        resume_.Reset();
                        solvedOnOpen_ = false;
                    }
                    layerAnchor_ = {true, sceneId, map, scene->scale};
                    layerTrust_.NoteReadoutAccepted(sceneId, map, seconds);
                    anchorAt_ = seconds;
                }
            } else layerHandoff_.BreakReadoutStreak();
        } else layerHandoff_.BreakReadoutStreak();
        if (!accepted && !useReading) return;
        const auto& center = layerAnchor_.mapCoordinate;
        lastFix_ = MinimapResumeHint{MinimapResumeSource::TrustedMinimap,
            {layerAnchor_.sceneId,center.x,center.y},ReplayTime(seconds)};
        auto layer = LayeredMap::ReplayMinimap(features, layerAnchor_.sceneId, center.x, center.y, seconds, *resources_, normalized);
        trials_.Capture(static_cast<int>(id-1),layerAnchor_.sceneId,center,features,normalized);
        layer.update(Json{{"source",useReading ? "ocr" : "visual"},{"scene",layerAnchor_.sceneId},{"x",center.x},{"y",center.y}});
        probe["layer"] = std::move(layer);
    }
    bool session_ = false, simulated_ = false;
    int fps_ = 0;
    std::optional<VisualLocalizationCandidate> lastMini_;
    int lastMiniIndex_ = 0;
    ViewportSession viewport_;
    std::optional<ViewportPartitions> partitions_;
    std::optional<ViewportFeatures> features_;

    bool MinimapVisible(const CapturePixels& image, RECT rect, bool map) {
        return hud_.ObserveFast(image, ScreenCoordinate::ScreenRect(rect, hud::kTaskIcon), true, map, [&] {
            auto icon = ImageProcessing::increaseImageResolution(ImageProcessing::CropToRegion_IconTask(image, rect), 2.5);
            auto detector = cv::xfeatures2d::SURF::create(80, 6, 4, true, true);
            auto features = FeatureMatch::ExtractSurfFeatures(detector, icon);
            return !features.imgDescriptors.empty() && FeatureMatch::FindGoodMatches(resources_->iconTask, features,
                0.7f, 0.6f, cv::DescriptorMatcher::BRUTEFORCE_SL2).size() >= 4;
        }).visible;
    }

    Json Minimap(const CapturePixels& image, RECT rect, uint64_t id) {
        replayMinimapPairs = 0;
        Coordinate bottom;
        auto crop = ImageProcessing::CropToMinMapAreaImg(image, rect, bottom);
        cv::Mat normalized;
        ImageFeatureData features;
        VisualLocalizationCandidate candidate;
        const auto supported = [&] {
            return HasReacquisitionSupport(candidate.affineEstimated, candidate.inlierCount,
                candidate.inlierRatio, candidate.coveredQuadrants);
        };
        const bool prepared = GlobalVisualLocalizer::PrepareMinimap(crop, normalized, features);
        LayerMatchReuse reuse(prepared && reuseLayerMatches_ &&
            LayeredMap::ReplayVoteDue(double(id-1)/fps_));
        const bool tracked = prepared && previous_ && GlobalVisualLocalizer::TrackLocal(normalized, features,
            previous_->sceneId, previous_->mapCenter, candidate, previous_->scale) && supported();
        bool accepted = tracked;
        Json probe = {{"kind", "minimap"}, {"tracked", tracked}, {"prepared", prepared}};
        if (layers_ && prepared && !tracked && resume_.Size()) {
            accepted = ResumeMinimap(id, normalized, features, candidate, probe);
            if (!accepted) candidate = {};
        }
        if (prepared && !accepted && !resume_.AwaitingConfirmation()) {
            VisualLocalizationRequest request;
            if (completeMinimap_) request.completePageAt = ReplayTime(double(id-1) / fps_);
            request.sessionId = request.uiGeneration = 1;
            request.frameId = request.requestId = id;
            request.normalizedMinimap = normalized;
            request.minimapFeatures = features;
            VisualLocalizationResult result;
            Match<GlobalVisualLocalizer>(std::move(request), result);
            if (completeMinimap_ && !result.replayCompleted) throw std::runtime_error("incomplete minimap recovery page");
            probe["recoveryPairs"] = result.recoveryPairs;
            if (result.recoveryCycles) probe["recoveryCycles"] = *result.recoveryCycles;
            else probe["recoveryCyclesUnavailable"] = true;
            probe["scoreMs"] = result.replayScoringMs;
            probe["groupMs"] = result.replayGroupingMs;
            probe["attemptedAngle"] = result.attemptedRecoveryAngle;
            probe.update(Json{{"searchIncomplete", result.searchIncomplete}, {"ambiguous", result.ambiguous},
                {"globalMs", result.totalMilliseconds}, {"usedCandidateHint", result.usedCandidateHint},
                {"coarseMs", result.coarseMilliseconds}, {"verificationMs", result.verificationMilliseconds},
                {"offset", result.coarseSearchOffset}, {"verified", result.verifiedCoarseCandidates},
                {"total", result.totalCoarseCandidates}, {"quality", GlobalVisualLocalizer::QualityName(result.quality)}});
            if (!result.ambiguous && result.quality != VisualLocalizationQuality::Rejected && !result.candidates.empty()) {
                const auto& hint = result.candidates.front();
                accepted = GlobalVisualLocalizer::TrackNearby(normalized, features, hint.sceneId,
                    hint.mapCenter, 64.0, candidate) && supported();
            }
        }
        if (accepted) {
            previous_ = candidate;
            resume_.Reset();
        }
        else previous_.reset();
        if (completeMinimap_) probe["trackingPairs"] = replayMinimapPairs;
        if (layers_) ProbeLayers(probe, image, id, features, normalized, candidate, accepted);
        if (reuseLayerMatches_) probe["reuse"] = {{"savedRows",reuse.savedRows},
            {"capturedRows",reuse.capturedRows},{"bytes",reuse.peakBytes}};
        probe.update(Json{{"accepted", accepted},
            {"scene", candidate.sceneId}, {"x", candidate.mapCenter.x}, {"y", candidate.mapCenter.y},
            {"inliers", candidate.inlierCount}});
        return probe;
    }

    Json Viewport(const CapturePixels& image, RECT rect, uint64_t id, int sliderY) {
        MapViewportLocalizationRequest request;
        if (viewportSlider_) request.sliderY = sliderY;
        request.referenceViewportWork = referenceViewportWork_;
        request.frameId = request.requestId = id;
        if (!viewportLimits_.empty()) request.replayGroupLimit = viewportLimits_.at(id - 1);
        // The input Mat is reused after each synchronous result.
        request.mapCrop = ImageProcessing::CropToMapCenterArea(image, rect).clone();
        if (partitions_) request.experiment = std::make_shared<ViewportExperimentSample>();
        const auto sample = request.experiment;
        MapViewportLocalizationResult result;
        Match<MapViewportLocalizer>(std::move(request), result);
        const auto& cost = result.costs;
        Json row = {{"kind", "viewport"}, {"accepted", result.accepted}, {"scene", result.sceneId},
            {"x", result.centerMapCoordinate.x}, {"y", result.centerMapCoordinate.y},
            {"inliers", result.inlierCount}, {"cacheBytes", result.matcherCacheBytes},
            {"transformMs", cost.transformMs}, {"detectMs", cost.detectMs}, {"describeMs", cost.describeMs},
            {"rankMs", result.retrievalMilliseconds}, {"candidatesMs", cost.candidatesMs},
            {"buildMs", cost.buildMs}, {"searchMs", cost.searchMs}, {"geometryMs", cost.geometryMs},
            {"extractions", cost.extractions}, {"keypoints", cost.keypoints}, {"queryRows", cost.queryRows},
            {"sliderY", viewportSlider_ ? sliderY : -1}, {"prefixTiles", cost.prefixTiles}, {"reusedQueryRows", cost.reusedQueryRows},
            {"builds", cost.builds}, {"cacheHits", cost.hits}, {"groups", result.groupsTried},
            {"acceptedPlan", result.acceptedPlan}, {"plan", result.planMilliseconds},
            {"budgetExhausted", result.budgetExhausted}, {"plansRun", result.plansRun}};
        if (layers_ && result.accepted && Scene::IsRuntimeApproved(result.sceneId)) {
            mapArrow_.reset();
            cv::Point2f player;
            if (MapPlayerReference(image.Storage(),result.captureCorners,Scene::MinimapScale(result.sceneId),
                                   player,arrowTerrain_)) {
                mapArrow_ = MinimapResumeHint{MinimapResumeSource::MapViewport,
                    {result.sceneId,player.x,player.y},ReplayTime(double(id-1)/fps_),mapSession_,id};
                row["playerArrow"] = true;
            }
            // Later solves may show somewhere the user panned to. The
            // viewport centre is never a player coordinate.
            if (!solvedOnOpen_) {
                solvedOnOpen_ = true;
                if (mapArrow_) {
                    layerTrust_.NoteBigMapSolve(result.sceneId, {player.x, player.y}, double(id-1)/fps_);
                } else layerTrust_.NoteBigMapRegion(result.sceneId);
            }
        }
        if (sample && result.accepted) row["partitions"] = partitions_->Compare(*resources_,
            ImageProcessing::CropToMapCenterArea(image, rect), *sample, result);
        if (features_ && result.accepted) row["features"] = features_->Compare(
            ImageProcessing::CropToMapCenterArea(image, rect), result.sceneId);
        return row;
    }

public:
    Json RunLayerTrials() { return trials_.Run(fps_,resources_); }
    void Start(const Path& root, const Json& config) {
        const auto profile = config.at("profile").get<std::string>();
        viewportSlider_ = config.value("viewportSlider", false);
        referenceViewportWork_ = config.value("referenceViewportWork", false);
        if ((viewportSlider_ || referenceViewportWork_) && profile != "map")
            throw std::runtime_error("viewport controls require map replay");
        completeMinimap_ = config.value("completeMinimapSearch", false);
        if (completeMinimap_ && (profile != "mixed" || config.at("speed").get<double>() != 0))
            throw std::runtime_error("complete minimap search requires full-speed mixed replay");
        if (config.contains("viewportLimits")) {
            viewportLimits_ = config.at("viewportLimits").get<std::vector<int>>();
            if (viewportLimits_.size() != config.at("count").get<size_t>())
                throw std::runtime_error("incomplete viewport limits");
        }
        if (profile == "ui") return;
        session_ = profile == "session";
        if (session_ && !viewportLimits_.empty())
            throw std::runtime_error("session replay requires live search budgets");
        fps_ = config.at("fps");
        simulated_ = config.at("speed").get<double>() == 0;
        layers_ = profile == "layers";
        reuseLayerMatches_ = layers_ && config.value("reuseLayerMatches", false);
        mixed_ = profile == "mixed" || session_ || layers_;
        if (profile == "partitions") partitions_.emplace();
        if (profile == "features") features_.emplace();
        if (!mixed_ && !partitions_ && !features_ && profile != "map") throw std::runtime_error("unknown replay profile");
        std::string error;
        auto assets = root / "Assets";
        if (config.contains("resourceSnapshot")) {
            Json snapshot;
            if (!ResourceSnapshotValidation::ReadAndValidate(
                ResourceSnapshotContext::Path(config.at("resourceSnapshot").get<std::string>()), snapshot, error))
                throw std::runtime_error("invalid replay snapshot: " + error);
            ResourceSnapshotContext::Initialize(std::move(snapshot));
            assets = ResourceSnapshotContext::BaselineRoot();
        }
        RuntimeFeatureRepository::Instance().BeginPreload(assets);
        resources_ = RuntimeFeatureRepository::Instance().AwaitReady(error);
        if (layers_) {
            trials_.Start(config, assets / "FeaturesDatas");
            LayeredMap::Install(assets / "FeaturesDatas", LayeredMap::DescriptorStorage::FileBacked,
                [this] { return resources_; });
            layerOcr_ = std::make_unique<CtcCoordinateRecognizer>(assets / "models" / "coordinate-ctc");
        }
        if (!resources_ || !MapViewportLocalizer::Initialize(resources_, error) ||
            (mixed_ && !GlobalVisualLocalizer::Initialize(resources_, error)))
            throw std::runtime_error("replay initialization failed: " + error);
    }

    ~Probes() {
        if (layers_) LayeredMap::Reset();
        partitions_.reset();
        features_.reset();
        if (mixed_) GlobalVisualLocalizer::Shutdown();
        if (resources_) MapViewportLocalizer::Shutdown();
        resources_.reset();
        RuntimeFeatureRepository::Instance().Shutdown();
    }

    Json Process(const CapturePixels& image, int index, int interval) {
        const auto start = Clock::now();
        const RECT rect{0, 0, image.cols, image.rows};
        const auto compass = MapUiVisualDetector::DetectBigMapCompass(image, rect);
        const auto controls = MapUiVisualDetector::DetectBigMapControlLayout(image, rect);
        const bool map = controls.visible || compass.templateVerified;
        const bool mini = mixed_ && MinimapVisible(image, rect, map);
        const auto update = state_.Update({map, mini, compass.templateVerified && controls.visible});
        if (mixed_ && update.changed && update.current == MapUiState::BigMap)
            GlobalVisualLocalizer::CancelPending(); // Drop recovery hints from before the map opened.
        const bool panel = (map || compass.visible || MapUiStateController::IsStableBigMap(update.current)) &&
            MapUiVisualDetector::DetectMapPanel(image, rect).visible;
        if (layers_ && map && !mapOpen_) {
            ++mapSession_;
            mapOpen_ = true;
            solvedOnOpen_ = false;
            resume_.Reset();
            mapArrow_.reset();
            arrowTerrain_.release();
        }
        if (layers_ && mapOpen_ && !map && mini) {
            mapOpen_ = false;
            resume_.Begin(mapSession_,lastFix_,mapArrow_,mapSession_,index+1,ReplayTime(double(index)/fps_));
            lastFix_.reset();
        }
        if (!mini || (layers_ && map)) previous_.reset();
        if ((!mini || map) && layers_) { layerHandoff_.Reset(); layerAnchor_ = {}; }
        Json row = {{"controls", controls.visible}, {"compass", compass.templateVerified},
            {"panel", panel}, {"minimap", mini}, {"state", MapUiStateController::StateName(update.current)},
            {"uiMs", Elapsed(start) * 1000}};
        if (session_) {
            const auto now = simulated_ ? Clock::time_point{} + std::chrono::hours(1) +
                std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(double(index) / fps_)) : start;
            const bool active = MapUiStateController::IsStableBigMap(update.current);
            MapFrameEvidence evidence;
            evidence.controlsVisible = controls.visible;
            evidence.compassVerified = compass.templateVerified;
            evidence.minimapVisible = mini;
            evidence.panelVisible = panel;
            row["viewport"] = viewport_.Frame(*resources_,
                active ? ImageProcessing::CropToMapCenterArea(image, rect) : cv::Mat{}, index + 1, now, simulated_,
                update, BigMapMarkersVisible(evidence), controls.sliderY,
                lastMini_ && (index - lastMiniIndex_) * 2 <= fps_ * 3 ? &*lastMini_ : nullptr);
            if (active && update.changed) lastMini_.reset();
        }
        if (resources_ && index % interval == 0 && (session_ ?
            mini && MapUiStateController::IsStableGameplay(update.current) : map || mini)) {
            const auto matchStart = Clock::now();
            row["match"] = map ? Viewport(image, rect, index + 1, controls.sliderY) : Minimap(image, rect, index + 1);
            row["match"]["ms"] = Elapsed(matchStart) * 1000;
            if (session_ && previous_) {
                lastMini_ = previous_;
                lastMiniIndex_ = index;
            }
        }
        row["recognitionMs"] = Elapsed(start) * 1000;
        return row;
    }
};
}

int RunVideoReplay(const Path& root, const Path& configPath, const Path& events) {
    try {
        std::ifstream input(configPath);
        const auto config = Json::parse(input);
        const int width = config.at("width"), height = config.at("height"), count = config.at("count");
        const int fps = config.at("fps"), interval = config.at("matchEvery");
        const double speed = config.at("speed");
        const double duration = config.value("duration", double(count) / std::max(fps, 1));
        if (width < 320 || height < 240 || width > 8192 || height > 8192 || count < 1 ||
            fps < 1 || fps > 120 || interval < 1 || !std::isfinite(speed) ||
            (speed != 0 && (speed < 0.1 || speed > 100)) ||
            !std::isfinite(duration) || std::ceil(duration * fps - 1e-8) != count ||
            _setmode(_fileno(stdin), _O_BINARY) == -1) throw std::runtime_error("invalid replay parameters");
        if (std::filesystem::exists(events)) throw std::runtime_error("event file exists");
        std::ofstream output(events);
        output.exceptions(std::ios::failbit | std::ios::badbit);
        // Static OpenCV caches may outlive main.
        auto* allocator = new FrameStorage::Allocator(cv::Mat::getDefaultAllocator(), nullptr, true);
        FrameStorage::ActiveAllocator() = allocator;
        cv::Mat::setDefaultAllocator(allocator);
        {
            Probes probes;
            probes.Start(root, config);
            const auto baseline = Counters();
            output << Json{{"event", "ready"}, {"memory", baseline}, {"threads", cv::getNumThreads()},
                {"fixedViewportWork", config.contains("viewportLimits")},
                {"completeMinimapSearch", config.value("completeMinimapSearch", false)},
                {"viewportSlider", config.value("viewportSlider", false)},
                {"referenceViewportWork", config.value("referenceViewportWork", false)},
                {"reuseLayerMatches",config.value("reuseLayerMatches",false)},
                {"snapshot", ResourceSnapshotContext::Id()}}.dump() << '\n';
            cv::Mat frame(height, width, CV_8UC3);
            const size_t bytes = frame.total() * frame.elemSize();
            Clock::time_point start;
            const auto pace = [&](int index) {
                if (!speed) return 0.0;
                // A partial final sample does not extend the requested window.
                const double target = (index == count ? duration : double(index) / fps) / speed;
                std::this_thread::sleep_until(start + std::chrono::duration<double>(target));
                return std::max(0.0, Elapsed(start) - target) * 1000;
            };
            for (int i = 0; i < count; ++i) {
                if (std::fread(frame.data, 1, bytes, stdin) != bytes)
                    throw std::runtime_error("incomplete frame " + std::to_string(i));
                if (!i) start = Clock::now();
                const double lag = pace(i);
                const auto digest = crc32(0, frame.data, static_cast<uInt>(bytes));
                auto row = probes.Process(frame, i, interval);
                row.update(Json{{"event", "sample"}, {"index", i}, {"lagMs", lag}, {"digest", digest},
                    {"memory", Counters()}});
                output << row.dump() << '\n';
            }
            pace(count);
            if (std::fgetc(stdin) != EOF || std::ferror(stdin)) throw std::runtime_error("unexpected pipe data");
            Json end{{"event", "end"}, {"seconds", Elapsed(start)}, {"memory", Counters()}};
            if (config.contains("layerTrials")) end["layerTrials"] = probes.RunLayerTrials();
            output << end.dump() << '\n';
        }
        output << Json{{"event", "released"}, {"memory", Counters()}}.dump() << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Video replay failed: " << error.what() << '\n';
        return 1;
    }
}
