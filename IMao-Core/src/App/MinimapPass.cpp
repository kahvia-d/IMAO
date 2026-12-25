#include "../Runtime/UiLanguage.h"
#include "MinimapPass.h"
#include "../Runtime/PositionDisplayPolicy.h"
#include "../Coordinate/IdentifyWorldCoordinates/AnchorOcr.h"
#include "../Runtime/RuntimeStatus.h"
#include "../Runtime/DirectionMode.h"
#include "../Runtime/MinimapCoordinateLayout.h"
#include "../Coordinate/locationCalculator/ScreenCoordinate.h"
#include "../Coordinate/locationCalculator/RelativeCoordinates.h"
#include "../Diagnostics/ReproCapture.h"
#include "../ImguiDraw/Items/DrawItemOnMinMap.h"

// This pass does no asynchronous waiting. Workers only exchange inputs and
// results with the localization thread at the explicit points below.
bool App::GetMinMapPlayerROC(const CapturePixels& snapshot, Coordinate& outPlayerROC, float& outMinMapRadius) {
    LayeredMap::ConsumeMinimap(playerCurrentSceneId, lastPlayerImgMapCoordinate.x, lastPlayerImgMapCoordinate.y,
        coordinateSessionId, coordinateUiGeneration);
    LocalizationLatencyTrace::Scope positionPhase(localizationLatency, "minimap-crop", snapshotFrameId);
    const auto minimapArea = ScreenCoordinate::ScreenRect(rect, hud::kMinimap);
    MinimapCrop minimapCrop(snapshot, minimapArea, minimapCircleMask);
    if (minimapCrop.Radius() > 0)
        minMapBottomPoint = Coordinate(minimapArea.x + minimapArea.width / 2, minimapArea.y + minimapArea.height);
    if (ReproCapture::Active())
        ReproCapture::Image("minimap-crop", minimapCrop.Pixels(), {{"clientSize", {snapshot.cols, snapshot.rows}}});
    localizationLatency.SetStage("position-setup", snapshotFrameId);
    MinimapPass pass(*this, snapshot, minimapCrop);
    if (!pass.Run()) return false;
    outPlayerROC = RelativeCoordinates::ImgMapCoordToROC(lastPlayerImgMapCoordinate, playerCurrentSceneId);
    outMinMapRadius = minimapCrop.Radius();
    return true;
}

bool App::MinimapPass::Run() {
    if (app.runLegacyLocalizationDiagnostics && !app.localizationServiceOnly) PrepareVisualFrame();
    const bool accepted = ConsumeReadout();
    app.localizationLatency.SetStage("post-ocr", app.snapshotFrameId);
    // Publish the newly committed readout before any synchronous visual
    // revalidation/resume work below. Continue that work afterwards so SURF
    // recovery cannot starve while OCR remains active.
    if (accepted) PublishReadout();
    // Normally started by Init. Delayed startup is only needed when isolation ends.
    if (!app.ocrPreloadStarted) {
        app.StartCoordinateReader("minimap-recovery-bootstrap");
        RuntimeStatus::SetLocalization("recovering", {}, DisplayLanguage::Choose("正在加载小地图坐标文本识别", "Loading minimap OCR"));
    }
    const bool needsReadout = app.coordinateHandoff.NeedsReadout(now);
    if (app.coordinateHandoff.ReadoutActive() || needsReadout) {
        SubmitReadout(needsReadout);
    } else if (app.lastCoordinateVisible && HasDisplayLock() && !app.localizationServiceOnly &&
               DirectionHud::CurrentMode()!=DirectionHud::Mode::Off) {
        // During visual tracking there may be no regular coordinate readouts.
        const auto frame = app.ReadOverlayFrame();
        if (frame && frame->minimapVisible && frame->focused && frame->playerScene == app.playerCurrentSceneId &&
            frame->direction.target.Usable()) {
            // The fast reader owns only the display path. Recovery and
            // readout takeover above always retain their normal priority.
            const bool independent = frame->direction.visualWorld && frame->Fresh(now) &&
                frame->minimapMotion.generation == app.coordinateUiGeneration &&
                frame->geometryRevision == app.snapshotGeometryRevision &&
                DirectionHud::anchorReadoutSession.load(std::memory_order_relaxed)==app.coordinateSessionId;
            if (!independent)
                SubmitReadout(false, true);
        }
    }
    if (app.coordinateHandoff.ReadoutActive()) {
        // A probe can switch back to SURF. Wait until the next pass to
        // run foreground tracking, even if the handoff succeeded.
        ConsumeGlobalResult();
        ConsumeProbe();
        ScheduleProbe();
        return HasDisplayLock();
    }
    if (app.localizationServiceOnly) return HasDisplayLock();
    app.readoutWorkSchedule.VisualDue(false, CoordinateHandoff::Clock::now());
    app.localizationLatency.SetStage("surf-work", app.snapshotFrameId);
    PrepareVisualFrame();
    return app.coordinateRecovery.ShouldRequestRecognition() ? RecoverPosition() : TrackPosition();
}

bool App::MinimapPass::HasDisplayLock() const {
    return HasDisplayPosition(app.playerLocationLock.valid, app.playerLocationLock.sceneId, app.playerCurrentSceneId,
               app.playerLocationLock.generation, app.coordinateUiGeneration, app.playerLocationLock.confirmedAt,
               now) &&
        app.coordinateRecovery.State() != CoordinateLockState::Hidden;
}

void App::MinimapPass::PublishReadout() {
    if (app.coordinateHandoff.ReadoutActive() && app.lastCoordinateVisible && app.enabledMinMapShowItem.load() &&
        app.isExistMinMap.load() && !app.viewportWindow.Open()) {
        LocalizationLatencyTrace::Scope phase(app.localizationLatency, "readout-publish", app.snapshotFrameId);
        auto center = RelativeCoordinates::ImgMapCoordToROC(app.lastPlayerImgMapCoordinate, app.playerCurrentSceneId);
        DrawItemOnMinMap::UpdatePlayerNearItemsData(
            app.rect, center, minimapCrop.Radius(), app.playerCurrentSceneId, app.minimapTerrainScale);
        app.PublishOverlayFrame({app.snapshotFrameId, snapshot, app.rect, app.snapshotCapturedAt,
                                    std::chrono::milliseconds(250), app.snapshotGeometryRevision},
            {});
    }
}

void App::MinimapPass::PrepareVisualFrame() {
    // Deferred until after OCR consumption/submission. Most active readout passes
    // need no SURF extraction, layered classification or synchronous recovery.
    if (visualPrepared) return;
    visualPrepared = true;
    LocalizationLatencyTrace::Scope phase(app.localizationLatency, "visual-prepare", app.snapshotFrameId);
    minimapFeaturesReady =
        GlobalVisualLocalizer::PrepareMinimap(minimapCrop.Pixels(), normalizedMinimap, minMapFeatureData,
            app.trustedMinimapReference.empty() ? nullptr : &app.trustedMinimapReference, &minimapDiagnostics);
    if (!normalizedMinimap.empty()) ReproCapture::Image("minimap-normalized", normalizedMinimap);
    if (!minimapDiagnostics.featureMask.empty()) ReproCapture::Image("minimap-mask", minimapDiagnostics.featureMask);
    if (ReproCapture::Active()) {
        nlohmann::json points = nlohmann::json::array();
        for (const auto& point : minMapFeatureData.imgKeypoints)
            points.push_back({point.pt.x, point.pt.y, point.size, point.angle, point.response, point.octave});
        ReproCapture::Record("minimap-features",
            {{"prepared", minimapFeaturesReady}, {"keypoints", points},
                {"rawKeypoints", minimapDiagnostics.rawKeypointCount},
                {"retainedKeypoints", minimapDiagnostics.retainedKeypointCount}});
    }
    ReportFeatures();
    ObserveLayers(app.lastPlayerImgMapCoordinate, app.snapshotCapturedAt);
    if (std::chrono::steady_clock::now() - app.lastMinimapFeatureReportAt >= std::chrono::seconds(2)) {
        app.lastMinimapFeatureReportAt = std::chrono::steady_clock::now();
        Diagnostics::Record("minimap-feature-mask",
            "raw=" + std::to_string(minimapDiagnostics.rawKeypointCount) +
                " retained=" + std::to_string(minimapDiagnostics.retainedKeypointCount) +
                " dynamicPercent=" + std::to_string(minimapDiagnostics.dynamicMaskPercent) +
                " temporal=" + std::to_string(minimapDiagnostics.temporalMaskApplied) +
                " adaptive=" + std::to_string(minimapDiagnostics.adaptivePlayerMaskApplied));
        if (Diagnostics::Enabled()) {
            if (minimapCrop.Prepared()) Diagnostics::SaveImage("minimap-feature-source", minimapCrop.Pixels());
            if (!minimapDiagnostics.featureMask.empty())
                Diagnostics::SaveImage("minimap-feature-mask", minimapDiagnostics.featureMask);
        }
    }
}

void App::MinimapPass::ReportFeatures() const {
    RuntimeStatus::SetMinimapFeatureStats(minimapDiagnostics.rawKeypointCount, minimapDiagnostics.retainedKeypointCount,
        minimapDiagnostics.dynamicMaskPercent);
}

void App::MinimapPass::ObserveLayers(const Coordinate& center, Time capturedAt) {
    // Queue the floor classification off the localization thread. The worker is bounded and
    // rate-limits itself; an unknown answer must never disturb the marker display, so all
    // debouncing lives in LayeredMapState. The last accepted position tells it whether the
    // player is still standing in the known floor's cave.
    LocalizationLatencyTrace::Scope phase(app.localizationLatency, "layered-observe", app.snapshotFrameId);
    LayeredMap::QueueMinimapIfNeeded(minMapFeatureData, app.playerCurrentSceneId, app.coordinateSessionId,
        app.coordinateUiGeneration, center.x, center.y, app.featureResources, capturedAt, normalizedMinimap);
}

void App::MinimapPass::ObserveVisualFailure(
    CoordinateHandoff::VisualSource source, std::uint64_t frame, Time capturedAt) {
    const bool neededBefore = app.coordinateHandoff.NeedsReadout(now);
    const bool applied = app.coordinateHandoff.ObserveFailure(source, capturedAt);
    Diagnostics::Record("coordinate-source-health",
        std::string("source=") + (source == CoordinateHandoff::VisualSource::Global ? "global" : "local") +
            " action=failure applied=" + std::to_string(applied) + " frame=" + std::to_string(frame) +
            " needsBefore=" + std::to_string(neededBefore) +
            " needsAfter=" + std::to_string(app.coordinateHandoff.NeedsReadout(now)) + " captureSteadyMs=" +
            std::to_string(
                std::chrono::duration_cast<std::chrono::milliseconds>(capturedAt.time_since_epoch()).count()) +
            " steadyMs=" +
            std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count()));
}
