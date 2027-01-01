#include "../Runtime/UiLanguage.h"
#include "MinimapPass.h"
#include "../Runtime/RuntimeStatus.h"
#include "../ImguiDraw/Items/DrawItemOnMinMap.h"
#include "../ImguiDraw/InteractiveInterface/Notification.h"
#include "../Coordinate/VisualLocalization/DenseMapConfirmer.h"
#include "../Coordinate/VisualLocalization/MinimapTerrainEvidence.h"
#include "../Coordinate/VisualLocalization/RecoveryPolicy.h"

void App::MinimapPass::ReportHeldPosition(const char* message) const {
    RuntimeStatus::SetLocalization("stale", "last-trusted", message);
    RuntimeStatus::SetLastGoodAgeMilliseconds(app.coordinateRecovery.TrustedAgeMilliseconds(now));
}

bool App::MinimapPass::RecoverPosition() {
    if (!app.coordinateRecoveryStartedAt.has_value()) app.coordinateRecoveryStartedAt = now;
    // OCR alone cannot identify the plane. Wait for a short automatic
    // terrain check before prompting the user to open the map.
    const bool acquiringRegion = now - *app.coordinateRecoveryStartedAt < std::chrono::milliseconds(1500);
    RuntimeStatus::SetLocalizationHint(
        app.coordinateTrust.HasScene() || acquiringRegion ? std::string{} : DisplayLanguage::Choose("请打开一次大地图以确定所在区域", "Open the map once to identify the region"));
    if (!minimapFeaturesReady) {
        RuntimeStatus::SetLocalization("recovering", {}, DisplayLanguage::Choose("小地图特征不足，等待清晰画面", "Waiting for clearer minimap features"));
    }
    if (ConsumeGlobalResult() || TryRegionHint()) return true;
    const auto resume = TryResumeHint();
    if (resume == Resume::Accepted) return true;
    if (resume == Resume::Pending) {
        // A nearby candidate still needs a second visual frame before it may
        // replace the lock. That pending confirmation is not a reason to
        // remove the already trusted markers.
        if (HasDisplayLock()) {
            ReportHeldPosition(DisplayLanguage::Choose("正在复核候选位置，使用上次可信定位", "Checking candidates. Using last confirmed position"));
            return true;
        }
        return false;
    }
    SubmitRecovery();
    if (HasDisplayLock()) {
        ReportHeldPosition(DisplayLanguage::Choose("正在使用上次可信定位", "Using last confirmed position"));
        return true;
    }
    if (app.coordinateRecovery.ShouldHideMarkers(now)) {
        DrawItemOnMinMap::ClearNearItemsData();
    }
    return false;
}

bool App::MinimapPass::TryRegionHint() {
    // Do not wait for a global page or consume its retry budget. A failed
    // named-plane check leaves the worker, hints and confirmations intact.
    if (minimapFeaturesReady && app.playerCurrentSceneId == 0 && !app.globalVisualConfirmation.Pending()) {
        const auto start = RegionRecovery::Clock::now();
        if (const auto hint = app.regionRecovery.Take(
                app.coordinateUiGeneration, app.snapshotFrameId, app.snapshotCapturedAt, start)) {
            const auto* completed = ReadoutRegion::FindWindow(regionWindows, *hint);
            const auto match = completed
                ? *completed
                : GlobalVisualLocalizer::ProbeRegion(normalizedMinimap, minMapFeatureData, *hint);
            const auto checkedAt = RegionRecovery::Clock::now();
            const bool confirmed = app.regionRecovery.Verify(match, checkedAt);
            const bool adopted = confirmed && Commit(match, CurrentFix(Source::Global));
            Diagnostics::Record("region-terrain-check",
                "frame=" + std::to_string(app.snapshotFrameId) + " scene=" + std::to_string(hint->sceneId) +
                    " inliers=" + std::to_string(match.inlierCount) +
                    " supported=" + std::to_string(RegionRecovery::Supported(match, *hint)) +
                    " confirmed=" + std::to_string(confirmed) + " adopted=" + std::to_string(adopted) + " ratio=" +
                    std::to_string(match.inlierRatio) + " quadrants=" + std::to_string(match.coveredQuadrants) +
                    " error=" + std::to_string(match.medianReprojectionError) + " hintDistance=" +
                    std::to_string(std::hypot(
                        match.mapCenter.x - hint->mapCoordinate.x, match.mapCenter.y - hint->mapCoordinate.y)) +
                    " ms=" + std::to_string(std::chrono::duration<double, std::milli>(checkedAt - start).count()));
            if (adopted) {
                GlobalVisualLocalizer::CancelPending();
                app.visualRequestInFlight.reset();
                app.activeVisualRequestId = 0;
                return true;
            }
        }
    }
    return false;
}

App::MinimapPass::Resume App::MinimapPass::TryResumeHint() {
    if (normalizedMinimap.empty()) return Resume::Miss;
    if (app.minimapResumePolicy.Generation() != app.coordinateUiGeneration) app.PrepareMinimapResumeHints(now);
    const auto attempt = app.minimapResumePolicy.NextAttempt(app.coordinateUiGeneration, app.snapshotFrameId, now);
    if (!attempt.has_value()) {
        return app.minimapResumePolicy.AwaitingConfirmation() ? Resume::Pending : Resume::Miss;
    }
    const auto& hint = attempt->hint;
    VisualLocalizationCandidate candidate;
    const auto start = std::chrono::steady_clock::now();
    const bool matched = GlobalVisualLocalizer::TrackNearby(normalizedMinimap, minMapFeatureData, hint.position.sceneId,
        {hint.position.x, hint.position.y}, 256.0, candidate);
    bool supported = matched &&
        HasReacquisitionSupport(
            candidate.affineEstimated, candidate.inlierCount, candidate.inlierRatio, candidate.coveredQuadrants);
    if (!supported) supported = VerifyResumeTerrain(hint, candidate);
    const auto verifiedAt = CoordinateRecoveryController::Clock::now();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(verifiedAt - start).count();
    const bool confirmed = app.minimapResumePolicy.Observe(
        *attempt, supported, {candidate.sceneId, candidate.mapCenter.x, candidate.mapCenter.y}, verifiedAt);
    Diagnostics::Record("visual-localization-resume",
        "attempt=" + std::to_string(attempt->ordinal) + " source=" + MinimapResumePolicy::SourceName(hint.source) +
            " scene=" + std::to_string(hint.position.sceneId) + " matched=" + std::to_string(matched) +
            " geometricSupport=" + std::to_string(supported) + " accepted=" + std::to_string(confirmed) +
            " hintAgeMs=" +
            std::to_string(
                std::chrono::duration_cast<std::chrono::milliseconds>(verifiedAt - hint.observedAt).count()) +
            " frame=" + std::to_string(app.snapshotFrameId) + " durationMs=" + std::to_string(elapsedMs));
    if (confirmed) {
        if (!candidate.affineEstimated) {
            app.minimapTerrainScale = Scene::MinimapScale(candidate.sceneId);
            app.viewportTerrainTrackingGeneration = app.coordinateUiGeneration;
        }
        const auto source = candidate.affineEstimated ? Source::Global : Source::ResumeTerrain;
        return Commit(candidate, CurrentFix(source)) ? Resume::Accepted : Resume::Miss;
    }
    const bool awaiting = app.minimapResumePolicy.AwaitingConfirmation();
    RuntimeStatus::SetLocalization("recovering", {},
        supported ? DisplayLanguage::Choose("小地图候选位置等待下一帧几何确认", "Waiting for next frame to confirm position") : DisplayLanguage::Choose("小地图最近位置校验失败，正在尝试其他区域线索", "Recent position unconfirmed. Checking other regions"));
    return awaiting ? Resume::Pending : Resume::Miss;
}

bool App::MinimapPass::VerifyResumeTerrain(const MinimapResumeHint& hint, VisualLocalizationCandidate& candidate) {
    // Flat terrain can leave the feature pack with almost nothing to match (a reported
    // frame carried 30 keypoints where ordinary ones carry 64-151). The hint itself is
    // trusted, so let the map's own pixels confirm it before the hint is given up on.
    const auto dense = DenseMapConfirmer::Confirm(normalizedMinimap, hint.position.sceneId,
        {hint.position.x, hint.position.y}, Scene::MinimapScale(hint.position.sceneId));
    Diagnostics::Record("dense-confirm",
        "where=resume source=" + std::string(MinimapResumePolicy::SourceName(hint.source)) +
            " scene=" + std::to_string(hint.position.sceneId) + " available=" + std::to_string(dense.available) +
            " accepted=" + std::to_string(dense.accepted) + " " + dense.detail);
    if (dense.accepted) {
        candidate = {};
        candidate.sceneId = hint.position.sceneId;
        candidate.mapCenter = {hint.position.x, hint.position.y};
        candidate.quality = VisualLocalizationQuality::Marginal;
        return true;
    }
    if (hint.source != MinimapResumeSource::MapViewport || app.viewportMinimapReference.empty()) return false;
    MinimapTerrainEvidence::Motion motion;
    const bool supported =
        MinimapTerrainEvidence::TrackContours(app.viewportMinimapReference, normalizedMinimap, motion, 24, true);
    Diagnostics::Record("map-minimap-contour",
        "accepted=" + std::to_string(supported) + " score=" + std::to_string(motion.score) +
            " separation=" + std::to_string(motion.separation));
    if (supported) {
        candidate = {};
        candidate.sceneId = hint.position.sceneId;
        candidate.mapCenter = {hint.position.x - motion.shift.x * Scene::MinimapScale(candidate.sceneId),
            hint.position.y - motion.shift.y * Scene::MinimapScale(candidate.sceneId)};
        candidate.quality = VisualLocalizationQuality::Marginal;
    }
    return supported;
}

bool App::MinimapPass::TrackPosition() {
    // A region's feature pack can be too thin for the local tracker (Tethys carries 7 291
    // keypoints where Jinzhou carries 207 205), and then every local frame fails.  Keep the
    // readout running at a steady cadence in that case: it refreshes the position without
    // entering the recovery state, so the markers stay on the terrain instead of being held
    // still for the whole escalation window.
    if (app.LocalTrackingStalled(now)) {
        // The readout can only refresh the position once the region is known, so a stall in an
        // unnamed region is the same "open the big map" situation as a recovery there.
        RuntimeStatus::SetLocalizationHint(
            app.coordinateTrust.HasScene() ? std::string{} : DisplayLanguage::Choose("请打开一次大地图以确定所在区域", "Open the map once to identify the region"));
        SubmitReadout(true);
    }
    if (!minimapFeaturesReady) {
        LocalMatchFailed();
        if (TryContourTracking()) return true;
    }
    if (app.coordinateRecovery.State() == CoordinateLockState::Uninitialized ||
        app.coordinateRecovery.State() == CoordinateLockState::Hidden || app.playerCurrentSceneId == 0) {
        if (!minimapFeaturesReady) RuntimeStatus::SetLocalization("recovering", {}, DisplayLanguage::Choose("小地图特征不足，等待清晰画面", "Waiting for clearer minimap features"));
        return false;
    }
    if (!minimapFeaturesReady) return HoldFeatureless();
    VisualLocalizationCandidate tracked;
    const bool surf = TrackLocal(tracked);
    if (!surf) LocalMatchFailed();
    if (surf || ConfirmRecentPosition(tracked)) {
        // A matched image can still fail the final position gate. In that case
        // keep displaying the unchanged lock, never the rejected coordinates.
        Commit(tracked, CurrentFix(surf ? Source::Local : Source::Relative));
    } else if (!TryContourTracking()) {
        return HandleTrackingLoss();
    }
    app.localTrackingStalledSince = {};
    return true;
}

void App::MinimapPass::LocalMatchFailed() {
    ObserveVisualFailure(CoordinateHandoff::VisualSource::Local, app.snapshotFrameId, app.snapshotCapturedAt);
    SubmitReadout(true);
}

void App::MinimapPass::ObserveContinuityLoss() {
    // Recent trusted fixes survive a brief loss of terrain detail.
    if (now - app.lastTrustedConfirmAt <= std::chrono::seconds(15))
        app.coordinateRecovery.OnContinuitySuccess(now);
    else
        app.coordinateRecovery.OnContinuityFailure(now);
}

bool App::MinimapPass::HoldFeatureless() {
    ObserveContinuityLoss();
    if (HasDisplayLock()) {
        ReportHeldPosition(DisplayLanguage::Choose("小地图特征不足，使用上次可信定位", "Too few features. Using last confirmed position"));
        return true;
    }
    if (app.coordinateRecovery.ShouldHideMarkers(now)) {
        DrawItemOnMinMap::ClearNearItemsData();
        Diagnostics::Record("minimap-continuity", "action=hide-trusted-expired reason=featureless");
    }
    // No tracker ran on this frame either, so the same clock applies: the position is
    // being held, and the readout is the only source that can still move it.
    if (app.localTrackingStalledSince == CoordinateRecoveryController::Clock::time_point{})
        app.localTrackingStalledSince = now;
    return false;
}

bool App::MinimapPass::TrackLocal(VisualLocalizationCandidate& tracked) {
    const auto trackingStart = std::chrono::steady_clock::now();
    bool continuityAccepted = GlobalVisualLocalizer::TrackLocal(normalizedMinimap, minMapFeatureData,
        app.playerCurrentSceneId, app.lastPlayerImgMapCoordinate, tracked, app.minimapTerrainScale);
    // A few translation votes can still guide scene recovery. They do
    // not independently refresh the precision tracking lock while OCR is available.
    if (continuityAccepted && IdentifyWorldCoordinates::isLoaded.load() && !ReadoutRegion::CanMaintain(tracked))
        continuityAccepted = false;
    Diagnostics::Record("visual-local-tracking-time",
        "durationMs=" +
            std::to_string(
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - trackingStart).count()) +
            " accepted=" + std::to_string(continuityAccepted));
    return continuityAccepted;
}

bool App::MinimapPass::ConfirmRecentPosition(VisualLocalizationCandidate& tracked) {
    if (now - app.lastDenseConfirmAt < std::chrono::milliseconds(250)) return false;
    app.lastDenseConfirmAt = now;
    const auto dense = DenseMapConfirmer::Confirm(normalizedMinimap, app.playerCurrentSceneId,
        {app.lastPlayerImgMapCoordinate.x, app.lastPlayerImgMapCoordinate.y},
        Scene::MinimapScale(app.playerCurrentSceneId));
    // Comparing pixels at the last believed position cannot independently
    // refresh that position. Limit this fallback while over flat terrain.
    const auto fixAge = now - app.lastAbsoluteFixAt;
    const bool independentRecently =
        app.lastAbsoluteFixAt != std::chrono::steady_clock::time_point{} && fixAge <= std::chrono::seconds(4);
    Diagnostics::Record("dense-confirm",
        "where=tracking scene=" + std::to_string(app.playerCurrentSceneId) + " available=" +
            std::to_string(dense.available) + " accepted=" + std::to_string(dense.accepted) + " independentAgeMs=" +
            std::to_string(app.lastAbsoluteFixAt == std::chrono::steady_clock::time_point{}
                    ? -1
                    : static_cast<long long>(std::chrono::duration<double, std::milli>(fixAge).count())) +
            " " + dense.detail);
    const int denseNumber = ++app.denseConfirmed;
    if (denseNumber <= 10 || denseNumber % 50 == 0) {
        Diagnostics::RecordMemory("dense-confirm-" + std::to_string(denseNumber) + " available" +
            std::to_string(dense.available) + " accepted" + std::to_string(dense.accepted));
    }
    if (dense.accepted && independentRecently) {
        tracked = {};
        tracked.sceneId = app.playerCurrentSceneId;
        tracked.mapCenter = app.lastPlayerImgMapCoordinate;
        tracked.quality = VisualLocalizationQuality::Marginal;
        return true;
    }
    return false;
}

bool App::MinimapPass::TryContourTracking() {
    // Once cross-view terrain has been confirmed on two minimap frames,
    // it is an absolute local image reference, not an ageing player hint.
    // Re-match that fixed image on every use; never move its map anchor.
    if (app.viewportTerrainTrackingGeneration == app.coordinateUiGeneration && app.viewportResumeHint.has_value() &&
        app.viewportResumeHint->position.sceneId == app.playerCurrentSceneId && !app.viewportMinimapReference.empty()) {
        MinimapTerrainEvidence::Motion motion;
        if (MinimapTerrainEvidence::TrackContours(app.viewportMinimapReference, normalizedMinimap, motion, 24, true)) {
            VisualLocalizationCandidate candidate;
            candidate.sceneId = app.viewportResumeHint->position.sceneId;
            candidate.mapCenter = {
                app.viewportResumeHint->position.x - motion.shift.x * Scene::MinimapScale(candidate.sceneId),
                app.viewportResumeHint->position.y - motion.shift.y * Scene::MinimapScale(candidate.sceneId)};
            candidate.quality = VisualLocalizationQuality::Marginal;
            Commit(candidate, CurrentFix(Source::Relative));
            Diagnostics::Record("minimap-contour-anchor", "accepted=true score=" + std::to_string(motion.score));
            return true;
        }
    }
    // Compare directly with the last absolute image/pose pair, never with
    // the last relative result. UI transitions and old anchors invalidate it.
    if (app.trustedMinimapReference.empty() || app.trustedMinimapGeneration != app.coordinateUiGeneration ||
        app.trustedMinimapSceneId != app.playerCurrentSceneId ||
        app.snapshotCapturedAt < app.trustedMinimapCapturedAt ||
        app.snapshotCapturedAt - app.trustedMinimapCapturedAt > std::chrono::seconds(2))
        return false;
    MinimapTerrainEvidence::Motion motion;
    const bool matched = MinimapTerrainEvidence::TrackContours(app.trustedMinimapReference, normalizedMinimap, motion);
    Diagnostics::Record("minimap-contour-tracking",
        "accepted=" + std::to_string(matched) + " score=" + std::to_string(motion.score) +
            " separation=" + std::to_string(motion.separation) + " support=" + std::to_string(motion.support));
    if (!matched) return false;
    VisualLocalizationCandidate candidate;
    candidate.sceneId = app.trustedMinimapSceneId;
    candidate.mapCenter = {app.trustedMinimapMapCenter.x - motion.shift.x * app.minimapTerrainScale,
        app.trustedMinimapMapCenter.y - motion.shift.y * app.minimapTerrainScale};
    candidate.quality = VisualLocalizationQuality::Marginal;
    auto fix = CurrentFix(Source::Relative);
    fix.matchedTrustedContour = true;
    Commit(candidate, fix);
    return true;
}

bool App::MinimapPass::HandleTrackingLoss() {
    // From here on the tracker could not follow this frame either: the clock that hands the
    // position to the readout starts on the first such frame.
    if (app.localTrackingStalledSince == CoordinateRecoveryController::Clock::time_point{})
        app.localTrackingStalledSince = now;

    const auto previousState = app.coordinateRecovery.State();
    ObserveContinuityLoss();
    Diagnostics::Record("minimap-continuity",
        "failed state=" + std::string(CoordinateRecoveryController::StateName(app.coordinateRecovery.State())) +
            " minimapKeypoints=" + std::to_string(minMapFeatureData.imgKeypoints.size()));
    if (app.coordinateRecovery.State() != CoordinateLockState::Recovering) {
        // A single sparse/blurred minimap frame is common.  Keep drawing from the
        // trusted lock while the recovery controller collects its three failures.
        if (HasDisplayLock()) {
            Diagnostics::Record("minimap-continuity",
                "action=hold-trusted previous=" + std::string(CoordinateRecoveryController::StateName(previousState)));
            ReportHeldPosition(DisplayLanguage::Choose("小地图短暂失配，使用上次可信定位", "Temporary mismatch. Using last confirmed position"));
            return true;
        }
        return false;
    }
    if (previousState != CoordinateLockState::Recovering) StartTrackingRecovery();
    if (HasDisplayLock()) {
        const int ageMs = app.coordinateRecovery.TrustedAgeMilliseconds(now);
        Diagnostics::Record("minimap-continuity", "action=hold-trusted-recovering ageMs=" + std::to_string(ageMs));
        RuntimeStatus::SetLocalization("stale", "last-trusted", DisplayLanguage::Choose("小地图正在恢复，使用上次可信定位", "Recovering. Using last confirmed position"));
        RuntimeStatus::SetLastGoodAgeMilliseconds(ageMs);
        return true;
    }
    if (app.coordinateRecovery.ShouldHideMarkers(now)) {
        DrawItemOnMinMap::ClearNearItemsData();
        Diagnostics::Record("minimap-continuity", "action=hide-trusted-expired");
    }
    return false;
}

void App::MinimapPass::StartTrackingRecovery() {
    // A third miss starts global recovery, but is not proof of teleporting.
    // A recovery attempt is not a new UI context. Keep the accepted position
    // and its generation until an actual scene/UI discontinuity invalidates it.
    app.globalVisualConfirmation.Reset();
    app.visualRequestInFlight.reset();
    app.activeVisualRequestId = 0;
    app.latestOcrHints.clear();
    ++app.visualHintVersion;
    app.ocrRequestInFlight.reset();
    app.ocrAttemptsForRecovery = 0;
    app.lastOcrSubmitAt = {};
    app.coordinateRecovery.StartRecoveryKeepingTrustedPosition();
    app.coordinateRecoveryStartedAt = now;
    Notification::AddInfo(
        NotificationDatas("Visual tracking paused; keeping the last trusted markers while recovering.", 3));
    Diagnostics::Record("coordinate-recovery", "reason=three-local-tracking-failures mode=global");
    ReportHeldPosition(DisplayLanguage::Choose("小地图正在恢复，保留上次可信标记", "Recovering. Keeping last confirmed markers"));
    SubmitRecovery();
}
