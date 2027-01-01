#include "../Runtime/UiLanguage.h"
#include "MinimapPass.h"
#include "../Runtime/RuntimeStatus.h"
#include "../Runtime/FrameStorageTrace.h"
#include "../Diagnostics/ThreadWorkTiming.h"

bool App::MinimapPass::Commit(VisualLocalizationCandidate candidate, MinimapFix fix) {
    LocalizationLatencyTrace::Scope phase(app.localizationLatency, "visual-commit", app.snapshotFrameId);
    if (fix.capturedAt == Time{}) fix.capturedAt = app.snapshotCapturedAt;
    if (fix.frame == 0) fix.frame = app.snapshotFrameId;
    if (fix.capturedAt > now || (fix.Relative() && app.coordinateHandoff.ReadoutActive())) return false;
    double jumpUnits = -1;
    if (!CheckGeometry(candidate, fix, jumpUnits) || !AcceptSource(candidate, fix)) return false;
    ApplyPosition(candidate, fix);
    RecordPosition(candidate, fix, jumpUnits);
    return true;
}

bool App::MinimapPass::CheckGeometry(
    const VisualLocalizationCandidate& candidate, const MinimapFix& fix, double& commitJumpUnits) {
    const auto visualSource =
        fix.Recognition() ? CoordinateHandoff::VisualSource::Global : CoordinateHandoff::VisualSource::Local;
    const auto capturedAt = fix.capturedAt;
    const auto sourceFrame = fix.frame;
    // The probe worker reports geometric fits, including short-baseline
    // ones. Only sustained, well-spread fits may displace an active OCR fix.
    if (fix.Visual() && app.coordinateHandoff.ReadoutActive() && !ReadoutRegion::CanTakeOver(candidate)) {
        app.coordinateHandoff.RejectVisual(sourceFrame, capturedAt, visualSource);
        Diagnostics::Record("readout-visual-deferred",
            "reason=weak-geometry frame=" + std::to_string(sourceFrame) + " inliers=" +
                std::to_string(candidate.inlierCount) + " quadrants=" + std::to_string(candidate.coveredQuadrants));
        return false;
    }
    // Only a mirror of a viable trend is a veto. Turns, flight and teleports
    // can legitimately leave the trajectory. Missing history is never a veto.
    if (fix.Visual() && candidate.sceneId > 0 && candidate.sceneId == app.coordinateTrust.Scene()) {
        Coordinate predicted{};
        double speed = 0.0;
        const double secondsAt = std::chrono::duration<double>(capturedAt.time_since_epoch()).count();
        if (app.coordinateTrust.FitAt(candidate.sceneId, secondsAt, predicted, speed)) {
            const double residual =
                std::hypot(candidate.mapCenter.x - predicted.x, candidate.mapCenter.y - predicted.y) / 1.205;
            const double tolerance =
                std::max(CoordinateTrust::kTrendToleranceUnits, CoordinateTrust::kTrendSpeedFactor * speed);
            if (residual > tolerance &&
                CoordinateTrust::IsMirrorOf(
                    candidate.sceneId, candidate.mapCenter, predicted, CoordinateTrust::kMirrorToleranceUnits)) {
                Diagnostics::Record("position-commit-rejected",
                    "reason=mirror scene=" + std::to_string(candidate.sceneId) +
                        " residual=" + std::to_string(residual) + " tolerance=" + std::to_string(tolerance) +
                        " speed=" + std::to_string(speed) + " map=" + std::to_string(candidate.mapCenter.x) + "," +
                        std::to_string(candidate.mapCenter.y) + " predicted=" + std::to_string(predicted.x) + "," +
                        std::to_string(predicted.y) + " source=" + fix.Name());
                if (!fix.Relative()) app.coordinateHandoff.RejectVisual(sourceFrame, capturedAt, visualSource);
                return false;
            }
        }
    }
    // A new UI generation invalidates the previous movement budget.
    if (app.playerLocationLock.valid && candidate.sceneId == app.playerLocationLock.sceneId &&
        app.playerLocationLock.generation == app.coordinateUiGeneration) {
        const auto budget = fix.CheckJump(
            candidate.mapCenter, app.playerLocationLock.mapCoordinate, app.playerLocationLock.confirmedAt);
        commitJumpUnits = budget.distance;
        if (!budget.Allowed()) {
            Diagnostics::Record("position-commit-rejected",
                "reason=jump scene=" + std::to_string(candidate.sceneId) + " jump=" + std::to_string(budget.distance) +
                    " allowed=" + std::to_string(budget.limit) + " source=" + fix.Name() +
                    " map=" + std::to_string(candidate.mapCenter.x) + "," + std::to_string(candidate.mapCenter.y) +
                    " lock=" + std::to_string(app.playerLocationLock.mapCoordinate.x) + "," +
                    std::to_string(app.playerLocationLock.mapCoordinate.y));
            if (fix.UpdatesReference()) app.coordinateHandoff.RejectVisual(sourceFrame, capturedAt, visualSource);
            return false;
        }
    }
    return true;
}

bool App::MinimapPass::AcceptSource(const VisualLocalizationCandidate& candidate, const MinimapFix& fix) {
    const auto visualSource =
        fix.Recognition() ? CoordinateHandoff::VisualSource::Global : CoordinateHandoff::VisualSource::Local;
    const auto capturedAt = fix.capturedAt;
    const auto sourceFrame = fix.frame;
    if (!fix.CanReplace(app.lastPositionCapturedAt)) {
        // Independently verified geometry still contributes recovery health,
        // but cannot switch source or overwrite a newer accepted position.
        if (fix.Visual() && app.coordinateHandoff.ReadoutActive())
            app.coordinateHandoff.ObserveVisual(sourceFrame, capturedAt, candidate.mapCenter.x, candidate.mapCenter.y,
                candidate.sceneId, visualSource, false);
        Diagnostics::Record("position-commit-rejected", "reason=older-capture");
        return false;
    }
    // Returning from readout requires sustained independent absolute image fixes.
    const bool wasReadoutActive = app.coordinateHandoff.ReadoutActive();
    if (fix.UpdatesReference() &&
        !app.coordinateHandoff.ObserveVisual(
            sourceFrame, capturedAt, candidate.mapCenter.x, candidate.mapCenter.y, candidate.sceneId, visualSource)) {
        Diagnostics::Record("coordinate-handoff",
            "action=await-surf-confirmation source=" +
                std::string(visualSource == CoordinateHandoff::VisualSource::Global ? "global" : "local") +
                " frame=" + std::to_string(sourceFrame) + " steadyMs=" +
                std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count()));
        return false;
    }
    if (!fix.Visual()) app.coordinateHandoff.ObserveReadout(capturedAt);
    if (wasReadoutActive != app.coordinateHandoff.ReadoutActive())
        Diagnostics::Record("coordinate-handoff",
            std::string(app.coordinateHandoff.ReadoutActive() ? "from=surf to=readout" : "from=readout to=surf") +
                " source=" + (visualSource == CoordinateHandoff::VisualSource::Global ? "global" : "local") +
                " frame=" + std::to_string(sourceFrame) + " steadyMs=" +
                std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count()));
    return true;
}

void App::MinimapPass::ApplyPosition(VisualLocalizationCandidate& candidate, const MinimapFix& fix) {
    const auto capturedAt = fix.capturedAt;
    app.readoutVisualAnchor.reset();
    if (!fix.Relative()) app.lastPositionCapturedAt = capturedAt;
    // Readout acceptance updates history separately after the region gate.
    if (fix.Visual() && candidate.sceneId > 0)
        app.coordinateTrust.NoteVisualMatch(candidate.sceneId, candidate.mapCenter,
            std::chrono::duration<double>(capturedAt.time_since_epoch()).count());
    // A visual match names the region, so the "open the big map" instruction is answered.
    if (app.coordinateTrust.HasScene()) RuntimeStatus::SetLocalizationHint({});
    if (fix.Recognition() || app.playerCurrentSceneId != candidate.sceneId) {
        app.minimapTerrainScale = Scene::MinimapScale(candidate.sceneId);
        ++app.routeFixContinuity;
    }
    app.routeFixSequence = fix.frame;
    app.routeFixCapturedAt = capturedAt;
    app.routeVisualFix = fix.Visual();
    app.minimapFixUsesReference = fix.UpdatesReference() || fix.matchedTrustedContour;
    if (fix.Recognition() && candidate.affineEstimated && std::isfinite(candidate.scale) &&
        candidate.scale >= Scene::MinimapScale(candidate.sceneId) * 0.85 &&
        candidate.scale <= Scene::MinimapScale(candidate.sceneId) * 1.15) {
        app.minimapTerrainScale = candidate.scale;
    }
    if (candidate.quality != VisualLocalizationQuality::Strong &&
        candidate.quality != VisualLocalizationQuality::Marginal) {
        // A locally verified geometry candidate may not carry a publication
        // grade. It is still a valid local match, never an indeterminate
        // "Unknown" status-bar result.
        candidate.quality = VisualLocalizationQuality::Marginal;
    }
    if (app.playerCurrentSceneId && app.playerCurrentSceneId != candidate.sceneId) FrameStorage::Mark("scene-change");
    app.regionRecovery = {};
    app.readoutRegion = {};
    app.readoutRetry = {};
    app.retryReadoutCapture.store(false);
    app.playerCurrentSceneId = candidate.sceneId;
    app.lastTrustedConfirmAt = now;
    if (fix.Independent()) {
        app.lastAbsoluteFixAt = now;
        // A misread coordinate must never replace the independent sign check.
        if (fix.Visual() && candidate.sceneId > 0) {
            app.lastVisualFixMapCoordinate = candidate.mapCenter;
            app.lastVisualFixAt = now;
        }
    }
    app.gameMapCenterPointImgMapCoord = app.lastPlayerImgMapCoordinate = candidate.mapCenter;
    // The floor the tool believes in is judged here too: the imagery is not always captured,
    // and a floor the player has walked out of must not keep hiding the surface's markers.
    LayeredMap::ObservePosition(candidate.sceneId, candidate.mapCenter.x, candidate.mapCenter.y);
    app.gameMapCenterCoordinateByMouseMonitoring = candidate.mapCenter;
    app.identifyCoordinate = app.ImgMapToWorldCoordinate(candidate.mapCenter, candidate.sceneId);
    app.globalVisualConfirmation.Reset();
    if (fix.UpdatesReference()) {
        app.trustedMinimapReference = normalizedMinimap.clone();
        app.trustedMinimapMapCenter = candidate.mapCenter;
        app.trustedMinimapSceneId = candidate.sceneId;
        app.trustedMinimapCapturedAt = capturedAt;
        app.trustedMinimapFrame = fix.frame;
        app.trustedMinimapGeneration = app.coordinateUiGeneration;
        app.latestOcrHints.clear();
    }
    app.playerLocationLock = {
        candidate.sceneId, candidate.mapCenter, capturedAt, candidate.quality, app.coordinateUiGeneration, true};
    app.UpdatePlanningPlayer();
    app.minimapResumePolicy.Reset();
    if (fix.Recognition())
        app.coordinateRecovery.OnRecognitionSuccess(now);
    else
        app.coordinateRecovery.OnContinuitySuccess(now);
    app.recoverySchedule.SetContext(app.coordinateSessionId, app.coordinateUiGeneration, false, now);
}

void App::MinimapPass::RecordPosition(
    const VisualLocalizationCandidate& candidate, const MinimapFix& fix, double commitJumpUnits) {
    if (app.coordinateRecoveryStartedAt.has_value()) {
        Diagnostics::Record("visual-localization-recovery",
            "durationMs=" +
                std::to_string(
                    std::chrono::duration_cast<std::chrono::milliseconds>(now - *app.coordinateRecoveryStartedAt)
                        .count()) +
                " session=" + std::to_string(app.coordinateSessionId) +
                " generation=" + std::to_string(app.coordinateUiGeneration) + ThreadWorkTiming::Stamp());
        app.coordinateRecoveryStartedAt.reset();
    }
    Diagnostics::Record(fix.Recognition() ? "visual-localization-accepted" : "visual-local-tracking",
        "scene=" + std::to_string(candidate.sceneId) + " map=" + std::to_string(candidate.mapCenter.x) + "," +
            std::to_string(candidate.mapCenter.y) +
            " quality=" + std::string(GlobalVisualLocalizer::QualityName(candidate.quality)) +
            " inliers=" + std::to_string(candidate.inlierCount) + " ratio=" + std::to_string(candidate.inlierRatio) +
            " error=" + std::to_string(candidate.medianReprojectionError) +
            " jumpUnits=" + std::to_string(commitJumpUnits) + " source=" + fix.Name());
    RuntimeStatus::SetLocalization("tracking",
        fix.Recognition() ? std::string(GlobalVisualLocalizer::QualityName(candidate.quality)) : "local-verified",
        fix.Relative() ? DisplayLanguage::Choose("小地图地形轮廓短时追踪", "Tracking terrain contours") : DisplayLanguage::Choose("小地图定位正常", "Minimap located"));
}
