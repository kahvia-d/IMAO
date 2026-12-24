#include "../Runtime/UiLanguage.h"
#include "MinimapPass.h"
#include "../Runtime/RuntimeStatus.h"
#include "../Runtime/OverlayPacing.h"
#include "../Diagnostics/ReproCapture.h"
#include "../Feature/Match/SceneMapFeatures.h"

namespace {
std::vector<const CoordinateCandidate*> OrderReadings(const CoordinateRecognitionResult& ocrResult) {
    std::vector<const CoordinateCandidate*> ordered;
    std::vector<const CoordinateCandidate*> repaired;
    for (const auto& candidate : ocrResult.candidates) {
        (candidate.correction.empty() ? ordered : repaired).push_back(&candidate);
    }
    std::sort(ordered.begin(), ordered.end(), [](const CoordinateCandidate* left, const CoordinateCandidate* right) {
        return left->modelScore > right->modelScore;
    });
    std::sort(repaired.begin(), repaired.end(), [](const CoordinateCandidate* left, const CoordinateCandidate* right) {
        return left->previousDistance < right->previousDistance;
    });
    ordered.insert(ordered.end(), repaired.begin(), repaired.end());
    return ordered;
}

std::string WorldText(const CoordinateCandidate& candidate) {
    return std::to_string(candidate.x) + "," + std::to_string(candidate.y);
}
} // namespace

bool App::MinimapPass::ConsumeReadout() {
    CoordinateRecognitionResult ocrResult;
    app.localizationLatency.SetStage("ocr-take", app.snapshotFrameId);
    if (!IdentifyWorldCoordinates::TryTakeLatestResult(ocrResult)) return false;
    app.localizationLatency.SetStage("ocr-consume", app.snapshotFrameId);
    ReproCapture::Scope reproResult({{"captureRun", ocrResult.sessionId}, {"frameId", ocrResult.frameId},
        {"requestId", ocrResult.requestId}, {"stage", "ocr-consume"}});
    const auto consumedAt = CoordinateHandoff::Clock::now();
    // Count stale deliveries separately. A long inference alone does not
    // make a result stale, and its work remains in the worker statistics.
    const bool activeOcrResult = app.ocrRequestInFlight.has_value() && ocrResult.requestId == *app.ocrRequestInFlight;
    // A visual fix can be newer than this OCR crop. Check its XY against that fix,
    // and never send a height-only result through region recovery or XY acceptance.
    if (activeOcrResult && ocrResult.requestId == app.heightOnlyRequest) {
        app.ocrRequestInFlight.reset();
        app.heightOnlyRequest = 0;
        if (ocrResult.sessionId == app.coordinateSessionId && ocrResult.uiGeneration == app.coordinateUiGeneration &&
            ocrResult.frameId <= app.snapshotFrameId && app.lastCoordinateVisible && HasDisplayLock() &&
            !ocrResult.candidates.empty() && ocrResult.capturedAt <= consumedAt &&
            consumedAt - ocrResult.capturedAt <= std::chrono::milliseconds(400)) {
            const auto& c = ocrResult.candidates.front();
            const int scene = app.playerLocationLock.sceneId;
            const auto prior = app.ImgMapToWorldCoordinate(app.playerLocationLock.mapCoordinate, scene);
            if (c.hasHeight && c.correction.empty() && std::hypot(prior.x - c.x, prior.y - c.y) <= 16)
                app.navigationHeight.Observe(scene, ocrResult.uiGeneration, ocrResult.frameId, ocrResult.capturedAt,
                    c.x, c.y, c.z, c.modelScore);
        }
        return false;
    }
    const bool eligible = activeOcrResult && ocrResult.sessionId == app.coordinateSessionId &&
        ocrResult.uiGeneration == app.coordinateUiGeneration && ocrResult.frameId <= app.snapshotFrameId &&
        app.lastCoordinateVisible && ocrResult.capturedAt >= app.lastPositionCapturedAt &&
        app.coordinateHandoff.FreshReadout(ocrResult.frameId, ocrResult.capturedAt, consumedAt);
    app.RecordReadoutLatency(ocrResult, eligible, consumedAt);

    if (activeOcrResult) app.ocrRequestInFlight.reset();
    if (!eligible) {
        Diagnostics::Record("ocr-search-prior-stale",
            "request=" + std::to_string(ocrResult.requestId) + " frame=" + std::to_string(ocrResult.frameId));
        return false;
    }
    app.recoverySchedule.Readout(!ocrResult.candidates.empty(), consumedAt);
    bool offeredRegion = false;
    const auto terrain = UpdateReadoutHints(ocrResult);
    const auto selected = SelectReading(ocrResult, terrain, consumedAt, offeredRegion);
    const bool accepted = selected && ConfirmReading(ocrResult, *selected);
    if (!offeredRegion) app.regionRecovery.BreakSequence();
    if (app.coordinateHandoff.ReadoutActive()) {
        const bool retry = app.readoutRetry.Observe(accepted);
        app.retryReadoutCapture.store(retry);
    }
    return accepted;
}

ReadoutRegion::Verdict App::MinimapPass::UpdateReadoutHints(const CoordinateRecognitionResult& ocrResult) {
    std::vector<VisualMapHint> nextOcrHints;
    nextOcrHints.reserve(ocrResult.candidates.size() * Scene::sceneIds.size());
    if (ocrResult.candidates.empty()) {
        app.ocrCoordinateGate.Reset();
        app.coordinateHandoff.BreakReadoutStreak();
    }
    for (const auto& candidate : ocrResult.candidates) {
        // The number text is only a coarse search prior.  A score of 0.75
        // is sufficient to choose nearby tiles because any resulting player
        // position must still be independently confirmed from map features.
        if (!candidate.correction.empty() || !std::isfinite(candidate.modelScore) || candidate.modelScore < 0.75f)
            continue;
        for (const int sceneId : Scene::sceneIds) {
            if (!Scene::IsRuntimeApproved(sceneId)) continue;
            nextOcrHints.push_back({sceneId, MapCoordinate::IdentifyCoorToImgMapCoord(candidate.Position(), sceneId)});
        }
    }
    // Check this reading before coalescing hints for the global worker.
    const auto terrain = CorroborateRegion(ocrResult, nextOcrHints);
    if (!VisualRecoveryHints::SameSearchArea(app.latestOcrHints, nextOcrHints)) {
        app.latestOcrHints = std::move(nextOcrHints);
        ++app.visualHintVersion;
    }
    Diagnostics::Record("ocr-search-prior",
        "request=" + std::to_string(ocrResult.requestId) + " candidates=" +
            std::to_string(ocrResult.candidates.size()) + " mappedHints=" + std::to_string(app.latestOcrHints.size()) +
            " hintVersion=" + std::to_string(app.visualHintVersion));
    if (app.runLegacyLocalizationDiagnostics && minimapFeaturesReady) {
        for (const auto& candidate : ocrResult.candidates) {
            const int legacyScene = DiagnoseScene(candidate.Position());
            Diagnostics::Record("legacy-localization-result",
                "mode=" + app.localizationDiagnosticsMode + " ocr=" + std::to_string(candidate.x) + "," +
                    std::to_string(candidate.y) + " scene=" + std::to_string(legacyScene) + " published=false");
        }
    }
    return terrain;
}

ReadoutRegion::Verdict App::MinimapPass::CorroborateRegion(
    const CoordinateRecognitionResult& readout, const std::vector<VisualMapHint>& hints) {
    using namespace std::chrono_literals;
    ReadoutRegion::Verdict none;
    if (app.playerCurrentSceneId || CanUseReadoutLock() || readout.candidates.size() != 1 ||
        app.snapshotCapturedAt < readout.capturedAt || app.snapshotCapturedAt - readout.capturedAt > 250ms ||
        now - readout.capturedAt > 500ms) {
        app.readoutRegion = {};
        return none;
    }
    const auto& raw = readout.candidates.front();
    if (!ReadoutRegion::RawEligible(raw.modelScore, !raw.correction.empty(), readout.candidates.size())) {
        app.readoutRegion = {};
        return none;
    }
    PrepareVisualFrame();
    if (!minimapFeaturesReady) {
        app.readoutRegion = {};
        return none;
    }
    const auto start = CoordinateHandoff::Clock::now();
    const auto deadline = start + 20ms;
    regionWindows.reserve(hints.size());
    for (const auto& hint : hints) {
        if (CoordinateHandoff::Clock::now() >= deadline) break;
        auto fit = GlobalVisualLocalizer::ProbeRegion(normalizedMinimap, minMapFeatureData, hint, deadline);
        if (CoordinateHandoff::Clock::now() >= deadline) break;
        regionWindows.push_back({hint, std::move(fit)});
    }
    const auto end = CoordinateHandoff::Clock::now();
    const auto result = app.readoutRegion.Observe(app.coordinateUiGeneration, readout.frameId, readout.capturedAt,
        app.snapshotFrameId, app.snapshotCapturedAt, end, regionWindows, hints.size());
    Diagnostics::Record("readout-region-check",
        "frame=" + std::to_string(app.snapshotFrameId) + " readout=" + std::to_string(readout.frameId) +
            " tested=" + std::to_string(regionWindows.size()) + " approved=" + std::to_string(hints.size()) +
            " scene=" + std::to_string(result.scene) + " confirmed=" + std::to_string(result.confirmed) +
            " ms=" + std::to_string(std::chrono::duration<double, std::milli>(end - start).count()));
    return result;
}

bool App::MinimapPass::CanUseReadoutLock() const {
    return app.coordinateTrust.CanUseReadoutLock(app.playerLocationLock.valid, app.playerLocationLock.sceneId,
        app.playerLocationLock.generation, app.coordinateUiGeneration);
}

OcrCoordinateGate::Lock App::MinimapPass::MakeReadoutLock(Time capturedAt) const {
    OcrCoordinateGate::Lock lock;
    if (CanUseReadoutLock()) {
        lock.valid = true;
        lock.sceneId = app.playerLocationLock.sceneId;
        lock.mapCoordinate = app.playerLocationLock.mapCoordinate;
        lock.secondsSinceLock =
            std::max(0.0, std::chrono::duration<double>(capturedAt - app.playerLocationLock.confirmedAt).count());
        if (const auto* lockedScene = Scene::Find(app.playerLocationLock.sceneId)) {
            lock.sceneScale = lockedScene->scale;
        }
    }
    return lock;
}

std::optional<CoordinateTrust::Candidate> App::MinimapPass::ReachableReading(
    const CoordinateRecognitionResult& ocrResult) const {
    std::vector<CoordinateTrust::Candidate> trustCandidates;
    trustCandidates.reserve(ocrResult.candidates.size());
    for (const auto& item : ocrResult.candidates) {
        CoordinateTrust::Candidate entry;
        entry.mapCoordinate = MapCoordinate::IdentifyCoorToImgMapCoord(item.Position(), app.coordinateTrust.Scene());
        entry.score = item.modelScore;
        entry.repaired = !item.correction.empty();
        entry.sourceIndex = trustCandidates.size();
        trustCandidates.push_back(entry);
    }
    return app.coordinateTrust.Choose(app.coordinateTrust.Scene(), trustCandidates,
        std::chrono::duration<double>(ocrResult.capturedAt.time_since_epoch()).count());
}
// An unreachable, unambiguous raw reading may start a named-region probe.
// This does not confer any trust on the coordinates.
bool App::MinimapPass::OfferRegion(
    const CoordinateRecognitionResult& result, const CoordinateCandidate& candidate, Time consumedAt) {
    if (app.playerCurrentSceneId || !candidate.correction.empty() || !(candidate.modelScore >= 0.95f)) return false;
    const auto rawCount = std::count_if(result.candidates.begin(), result.candidates.end(),
        [](const auto& c) { return c.correction.empty() && c.modelScore >= 0.75f; });
    if (rawCount != 1) return false;
    const int plane = app.coordinateTrust.Scene();
    return app.regionRecovery.Offer({app.coordinateUiGeneration, result.frameId, result.capturedAt,
                                        {plane, MapCoordinate::IdentifyCoorToImgMapCoord(candidate.Position(), plane)}},
        consumedAt);
}

std::optional<App::MinimapPass::Reading> App::MinimapPass::SelectReading(const CoordinateRecognitionResult& ocrResult,
    ReadoutRegion::Verdict terrain, Time consumedAt, bool& offeredRegion) {
    auto lock = MakeReadoutLock(ocrResult.capturedAt);
    const bool currentLock = lock.valid;
    // Only a recent, independent visual fix can witness a lost minus sign.
    OcrCoordinateGate::VisualPrior visualPrior;
    if (app.playerCurrentSceneId > 0 && app.lastVisualFixAt != std::chrono::steady_clock::time_point{} &&
        now - app.lastVisualFixAt <= std::chrono::milliseconds(1500)) {
        visualPrior.valid = true;
        visualPrior.sceneId = app.playerCurrentSceneId;
        visualPrior.mapCoordinate = app.lastVisualFixMapCoordinate;
    }
    const auto ordered = OrderReadings(ocrResult);
    // Validate observed candidates directly; no extrapolated position may veto OCR.
    for (const auto* candidate : ordered) {
        OcrCoordinateGate::Reading reading;
        reading.valid = true;
        reading.score = candidate->modelScore;
        if (lock.valid) {
            reading.sceneId = lock.sceneId;
            reading.mapCoordinate = MapCoordinate::IdentifyCoorToImgMapCoord(candidate->Position(), reading.sceneId);
            double probeJump = 0.0;
            if (!OcrCoordinateGate::Acceptable(reading, lock, app.ocrCoordinateGate.Settings(), &probeJump)) {
                // Once the lock fails, choose among the entire frame using trusted history.
                lock.valid = false;
            }
        }
        const bool terrainReadout = !lock.valid && terrain.scene > 0;
        if (terrainReadout) {
            // A weak fit only selects the projection. Never use its
            // estimated center for the lock, motion or visual health.
            reading.sceneId = terrain.scene;
            reading.mapCoordinate = MapCoordinate::IdentifyCoorToImgMapCoord(candidate->Position(), reading.sceneId);
        } else if (!lock.valid) {
            if (!app.coordinateTrust.HasScene()) {
                Diagnostics::Record("coordinate-publish-rejected",
                    "reason=no-region world=" + WorldText(*candidate) + " (open the big map once)");
                break;
            }
            const auto chosen = ReachableReading(ocrResult);
            if (!chosen.has_value()) {
                if (!currentLock) offeredRegion = OfferRegion(ocrResult, *candidate, consumedAt);
                Diagnostics::Record("coordinate-publish-rejected",
                    "reason=not-reachable scene=" + std::to_string(app.coordinateTrust.Scene()) +
                        " world=" + WorldText(*candidate));
                break;
            }
            // The reachable candidate may be a repaired alternative. Use
            // that same observation for confidence, agreement and logging.
            candidate = &ocrResult.candidates.at(chosen->sourceIndex);
            reading.score = chosen->score;
            reading.sceneId = app.coordinateTrust.Scene();
            reading.mapCoordinate = chosen->mapCoordinate;
        }
        double jumpUnits = 0.0;
        const char* rejectReason = nullptr;
        if (!OcrCoordinateGate::Acceptable(
                reading, lock, app.ocrCoordinateGate.Settings(), &jumpUnits, &visualPrior, &rejectReason)) {
            if (rejectReason != nullptr && std::string(rejectReason) == "sign-mirror") {
                Diagnostics::Record("coordinate-publish-rejected",
                    "reason=sign-mirror scene=" + std::to_string(reading.sceneId) + " world=" + WorldText(*candidate) +
                        " visualPrior=" + std::to_string(visualPrior.mapCoordinate.x) + "," +
                        std::to_string(visualPrior.mapCoordinate.y) + " score=" + std::to_string(reading.score) +
                        " correction=" + (candidate->correction.empty() ? "none" : candidate->correction) +
                        " request=" + std::to_string(ocrResult.requestId));
            }
            // Without a lock Choose has already considered the entire frame.
            if (!lock.valid) break;
            continue;
        }
        return Reading{candidate, reading, lock, terrainReadout ? terrain : ReadoutRegion::Verdict{}};
    }
    return std::nullopt;
}

bool App::MinimapPass::ConfirmReading(const CoordinateRecognitionResult& ocrResult, const Reading& selected) {
    // The original lock remains an independent prior even when the movement
    // gate discarded it for this particular candidate.
    const bool currentLock = CanUseReadoutLock();
    const bool lockDoubtful = app.coordinateHandoff.NeedsReadout(now) || !currentLock || app.LocalTrackingStalled(now);
    const auto& lock = selected.lock;
    const auto* candidate = selected.candidate;
    const auto& reading = selected.projected;
    // Exactly one reading per frame: the gate counts frames, so feeding the
    // variants of a single read would fake an agreement.
    const auto decision = app.ocrCoordinateGate.Feed(reading, lock);
    CoordinateHandoff::ReadoutPrior prior;
    if (decision.Publishable() && currentLock && app.playerLocationLock.sceneId == reading.sceneId &&
        app.routeFixSequence != 0 && now >= app.playerLocationLock.confirmedAt &&
        now - app.playerLocationLock.confirmedAt <= std::chrono::milliseconds(1500)) {
        const auto worldPrior = app.ImgMapToWorldCoordinate(app.playerLocationLock.mapCoordinate, reading.sceneId);
        prior = {true, reading.sceneId, app.routeFixSequence, app.playerLocationLock.confirmedAt, worldPrior.x,
            worldPrior.y};
    }
    const bool confirmed = app.coordinateHandoff.ConfirmReadout(
        ocrResult.frameId, ocrResult.capturedAt, reading.sceneId, candidate->x, candidate->y, &prior, reading.score);
    if (!decision.Publishable() || !confirmed || !lockDoubtful ||
        (selected.terrain.scene > 0 && !selected.terrain.confirmed)) {
        Diagnostics::Record(decision.Publishable()
                ? (confirmed ? "coordinate-readout-standby" : "coordinate-readout-pending")
                : "coordinate-publish-rejected",
            "reason=" + decision.reason + " scene=" + std::to_string(reading.sceneId) +
                " world=" + WorldText(*candidate) + " score=" + std::to_string(reading.score) +
                " correction=" + (candidate->correction.empty() ? "none" : candidate->correction) + " jumpUnits=" +
                std::to_string(decision.jumpUnits) + " agreements=" + std::to_string(decision.agreementCount) +
                " request=" + std::to_string(ocrResult.requestId));
        return false;
    }
    const int conflictingScene =
        app.globalVisualConfirmation.ConflictingScene(app.coordinateUiGeneration, reading.sceneId, lock.valid, now);
    if (conflictingScene != 0) {
        Diagnostics::Record("coordinate-readout-deferred",
            "reason=visual-scene-pending scene=" + std::to_string(reading.sceneId) +
                " visualScene=" + std::to_string(conflictingScene) + " frame=" + std::to_string(ocrResult.frameId) +
                " request=" + std::to_string(ocrResult.requestId));
        return false; // Continue to the visual consumer. Never replay this read later.
    }
    return CommitReadout(ocrResult, selected, decision);
}

bool App::MinimapPass::CommitReadout(const CoordinateRecognitionResult& ocrResult, const Reading& selected,
    const OcrCoordinateGate::Decision& decision) {
    const auto& reading = selected.projected;
    const auto* candidate = selected.candidate;
    const auto world = WorldText(*candidate);
    VisualLocalizationCandidate published;
    published.sceneId = reading.sceneId;
    published.mapCenter = reading.mapCoordinate;
    published.quality = VisualLocalizationQuality::Marginal;
    Diagnostics::Record("coordinate-publish",
        "scene=" + std::to_string(reading.sceneId) + " map=" + std::to_string(reading.mapCoordinate.x) + "," +
            std::to_string(reading.mapCoordinate.y) + " world=" + world + " score=" + std::to_string(reading.score) +
            " correction=" + (candidate->correction.empty() ? "none" : candidate->correction) +
            " reason=" + decision.reason + " stalling=" + std::to_string(app.LocalTrackingStalled(now)) +
            " jumpUnits=" + std::to_string(decision.jumpUnits) +
            " agreements=" + std::to_string(decision.agreementCount) + " corroboration=" +
            std::string(app.coordinateHandoff.UsedReadoutPrior() ? "committed-position" : "consecutive-readouts") +
            " request=" + std::to_string(ocrResult.requestId));
    if (!Commit(published, {Source::Readout, ocrResult.capturedAt, ocrResult.frameId})) return false;
    if (selected.terrain.scene > 0) {
        app.coordinateTrust.NoteTerrainRegion(reading.sceneId);
        RuntimeStatus::SetLocalizationHint({});
        Diagnostics::Record("coordinate-region-confirmed",
            "source=minimap-terrain scene=" + std::to_string(reading.sceneId) +
                " position=readout frame=" + std::to_string(ocrResult.frameId));
    }
    app.coordinateTrust.NoteReadoutAccepted(reading.sceneId, reading.mapCoordinate,
        std::chrono::duration<double>(ocrResult.capturedAt.time_since_epoch()).count());
    app.lastReadoutAcceptedAt = CoordinateHandoff::Clock::now();
    if (candidate->hasHeight && candidate->correction.empty())
        app.navigationHeight.Observe(reading.sceneId, ocrResult.uiGeneration, ocrResult.frameId, ocrResult.capturedAt,
            candidate->x, candidate->y, candidate->z, candidate->modelScore);
    return true;
}

void App::MinimapPass::SubmitReadout(bool stalledTracker, bool heightOnly) {
    LocalizationLatencyTrace::Scope phase(app.localizationLatency, "ocr-submit", app.snapshotFrameId);
    if (!IdentifyWorldCoordinates::isLoaded.load() || app.ocrRequestInFlight.has_value()) return;
    if (app.snapshotFrameId == app.lastOcrSubmittedFrame) return;
    const auto submitNow = CoordinateHandoff::Clock::now();
    const auto pacing = app.LocalizationPacing();
    const auto ocrFrameMaxAge = OverlayPacing::CaptureFrameMaxAge(pacing.minimapReadoutCapturePeriod);
    if (submitNow < app.snapshotCapturedAt || submitNow - app.snapshotCapturedAt >= ocrFrameMaxAge) return;
    const auto cadence = app.coordinateHandoff.ReadoutActive()
        ? pacing.ocrSubmissionInterval
        : app.recoverySchedule.OcrPeriod(
              stalledTracker ? std::chrono::milliseconds(250) : app.coordinateHandoff.Cadence(submitNow), submitNow);
    if (heightOnly) {
        if (submitNow - app.lastHeightSubmitAt < std::chrono::milliseconds(150)) return;
    } else if (app.coordinateHandoff.ReadoutActive()) {
        if (!app.readoutWorkSchedule.SubmissionDue(submitNow, cadence) ||
            (app.ocrAttemptsForRecovery > 0 && submitNow - app.lastOcrSubmitAt < std::chrono::milliseconds(50)))
            return;
    } else if (app.ocrAttemptsForRecovery > 0 && submitNow - app.lastOcrSubmitAt < cadence)
        return;
    CoordinateRecognitionRequest ocrRequest;
    ocrRequest.sessionId = app.coordinateSessionId;
    ocrRequest.uiGeneration = app.coordinateUiGeneration;
    ocrRequest.frameId = app.snapshotFrameId;
    ocrRequest.requestId = app.nextOcrRequestId++;
    ocrRequest.capturedAt = app.snapshotCapturedAt;
    ocrRequest.completionSignal = app.localizationSignal;
    ocrRequest.deadlineScheduled = app.coordinateHandoff.ReadoutActive();
    if (!IdentifyWorldCoordinates::Submit(std::move(ocrRequest), snapshot)) return;
    if (heightOnly) {
        app.lastHeightSubmitAt = submitNow;
        app.heightOnlyRequest = app.nextOcrRequestId - 1;
        app.ocrRequestInFlight = app.heightOnlyRequest;
        return;
    }
    ++app.ocrAttemptsForRecovery;
    app.lastOcrSubmitAt = submitNow;
    app.lastOcrSubmittedFrame = app.snapshotFrameId;
    if (app.coordinateHandoff.ReadoutActive()) app.readoutWorkSchedule.Submitted(submitNow, cadence);
    app.ocrRequestInFlight = app.nextOcrRequestId - 1;
    Diagnostics::Record("ocr-search-prior-submit",
        "request=" + std::to_string(*app.ocrRequestInFlight) + " frame=" + std::to_string(app.snapshotFrameId) +
            " cadenceMs=" + std::to_string(cadence.count()) + " captureSteadyMs=" +
            std::to_string(
                std::chrono::duration_cast<std::chrono::milliseconds>(app.snapshotCapturedAt.time_since_epoch())
                    .count()) +
            " submitSteadyMs=" +
            std::to_string(
                std::chrono::duration_cast<std::chrono::milliseconds>(submitNow.time_since_epoch()).count()) +
            " trigger=" + std::string(stalledTracker ? "tracker-stalled" : "recovery"));
    if (app.coordinateRecovery.State() == CoordinateLockState::Recovering)
        RuntimeStatus::SetLocalization("recovering", {}, DisplayLanguage::Choose("正在参考坐标文字缩小图像搜索范围", "Using coordinates to narrow the search"));
}

int App::MinimapPass::DiagnoseScene(const Coordinate& identifyCoordinate) const {
    const auto preferredSceneId = app.playerCurrentSceneId;
    if (minMapFeatureData.imgDescriptors.empty()) {
        Diagnostics::Record("scene-identification", "minimap descriptors=empty");
        return 0;
    }

    std::vector<int> scenes;
    if (preferredSceneId > 0) scenes.push_back(preferredSceneId);
    for (const int sceneId : Scene::sceneIds) {
        if (sceneId != preferredSceneId) scenes.push_back(sceneId);
    }
    for (const int sceneId : scenes) {
        Coordinate mapCoord = MapCoordinate::IdentifyCoorToImgMapCoord(identifyCoordinate, sceneId);

        // Match the 160 px field-validation window used when Kuro tile packs are
        // built.  This method is only used for a post-failure, OCR-bounded visual
        // confirmation, so the wider window does not affect normal tracking cost.
        constexpr float kVisualConfirmationSearchRadius = 160.0f;
        const auto MapFeatureData =
            SceneMapFeaturesNear(*app.featureResources, sceneId, mapCoord, kVisualConfirmationSearchRadius);
        if (MapFeatureData.imgDescriptors.empty()) continue;
        std::vector<cv::DMatch> goodMatch =
            FeatureMatch::FindGoodMatchesBetweenMapAndMinMap(minMapFeatureData, MapFeatureData);

        Coordinate PlayerImgMapCoordinate;
        std::size_t supportingMatchCount = 0;
        bool isExistGoodCoordinate = MapCoordinate::GetGoodPlayerImgMapCoordinateFromMatches(normalizedMinimap,
            goodMatch, MapFeatureData.imgKeypoints, minMapFeatureData.imgKeypoints, 8.0f, mapCoord,
            PlayerImgMapCoordinate, &supportingMatchCount);
        Diagnostics::Record("scene-identification",
            "scene=" + std::to_string(sceneId) + " ocr=" + std::to_string(identifyCoordinate.x) + "," +
                std::to_string(identifyCoordinate.y) +
                " mapKeypoints=" + std::to_string(MapFeatureData.imgKeypoints.size()) +
                " minimapKeypoints=" + std::to_string(minMapFeatureData.imgKeypoints.size()) + " goodMatches=" +
                std::to_string(goodMatch.size()) + " supportingMatches=" + std::to_string(supportingMatchCount) +
                " accepted=" + std::to_string(isExistGoodCoordinate));

        if (isExistGoodCoordinate) return sceneId;
    }
    return 0;
}
