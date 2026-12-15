#include "MinimapPass.h"
#include "../Runtime/GameCaptureTarget.h"
#include "../Runtime/RuntimeStatus.h"
#include "../Diagnostics/ReproCapture.h"

void App::MinimapPass::ConsumeProbe() {
    ReadoutVisualResult probe;
    std::string probeError;
    app.localizationLatency.SetStage("readout-probe-take", app.snapshotFrameId);
    if (!app.readoutVisualWorker.Take(probe, probeError)) return;
    LocalizationLatencyTrace::Scope phase(app.localizationLatency, "readout-probe-consume", app.snapshotFrameId);
    ReproCapture::Scope reproProbe({{"captureRun", probe.source.session}, {"frameId", probe.source.frame},
        {"requestId", probe.source.globalRequest}, {"stage", "readout-visual-consume"}});
    const auto consumedAt = CoordinateHandoff::Clock::now();
    if (!probeError.empty())
        Diagnostics::Record("readout-visual-probe", "error=" + probeError);
    else if (!probe.source.Fresh(app.coordinateSessionId, app.coordinateUiGeneration, app.snapshotFrameId,
                 app.snapshotCapturedAt, app.rect, consumedAt, GameCaptureTarget::Revision()) ||
        probe.source.scene != app.playerCurrentSceneId) {
        Diagnostics::Record("readout-visual-probe", "accepted=false reason=stale-envelope");
    } else {
        normalizedMinimap = probe.normalized;
        minMapFeatureData = std::move(probe.features);
        minimapDiagnostics = probe.diagnostics;
        minimapFeaturesReady = probe.prepared;
        ReportFeatures();
        // Layer state remains single-writer and retains its own rate limit.
        const auto layerStarted = CoordinateHandoff::Clock::now();
        ObserveLayers(probe.source.center, probe.source.capturedAt);
        const auto layerEnded = CoordinateHandoff::Clock::now();
        const bool committed = CommitProbe(probe);
        SubmitProbeSearch(probe, consumedAt);
        const auto consumeEnded = CoordinateHandoff::Clock::now();
        Diagnostics::Record("readout-visual-probe",
            "frame=" + std::to_string(probe.source.frame) + " local=" + std::to_string(probe.localMatched) +
                " global=" + std::to_string(probe.globalMatched) + " committed=" + std::to_string(committed) +
                " computeMs=" + std::to_string(probe.durationMs) + " layerObserveMs=" +
                std::to_string(std::chrono::duration<double, std::milli>(layerEnded - layerStarted).count()) +
                " consumeMs=" +
                std::to_string(std::chrono::duration<double, std::milli>(consumeEnded - consumedAt).count()) +
                " ageAtConsumeEndMs=" +
                std::to_string(
                    std::chrono::duration<double, std::milli>(consumeEnded - probe.source.capturedAt).count()) +
                " ageMs=" +
                std::to_string(
                    std::chrono::duration_cast<std::chrono::milliseconds>(consumedAt - probe.source.capturedAt)
                        .count()));
    }
}

bool App::MinimapPass::CommitProbe(const ReadoutVisualResult& probe) {
    bool committed = false;
    if (probe.source.globalHint && probe.source.globalRequest == app.latestReadoutGlobalRequest) {
        if (probe.globalMatched)
            committed = Commit(probe.global, {Source::Global, probe.source.capturedAt, probe.source.frame});
        else
            ObserveVisualFailure(CoordinateHandoff::VisualSource::Global, probe.source.frame, probe.source.capturedAt);
    }
    if (!committed && probe.localMatched)
        committed = Commit(probe.local, {Source::Local, probe.source.capturedAt, probe.source.frame});
    else if (!committed && !probe.localMatched)
        ObserveVisualFailure(CoordinateHandoff::VisualSource::Local, probe.source.frame, probe.source.capturedAt);
    if (committed) {
        app.readoutVisualAnchor = CapturedFrame{probe.source.frame, probe.source.snapshot, probe.source.clientRect,
            probe.source.capturedAt, std::chrono::milliseconds(250), probe.source.geometryRevision};
        app.readoutVisualAnchorGeneration = app.coordinateUiGeneration;
    }
    return committed;
}

void App::MinimapPass::SubmitProbeSearch(const ReadoutVisualResult& probe, Time consumedAt) {
    if (app.coordinateHandoff.ReadoutActive() && probe.prepared && !app.visualRequestInFlight &&
        app.coordinateHandoff.GlobalSearchDue(consumedAt, app.lastVisualSubmitAt) && GlobalVisualLocalizer::IsReady()) {
        LocalizationLatencyTrace::Scope submitPhase(app.localizationLatency, "global-submit", app.snapshotFrameId);
        VisualLocalizationRequest request;
        request.sessionId = app.coordinateSessionId;
        request.uiGeneration = app.coordinateUiGeneration;
        request.frameId = probe.source.frame;
        request.requestId = app.nextVisualRequestId++;
        request.hintVersion = app.latestOcrHints.empty() ? 0 : app.visualHintVersion;
        request.normalizedMinimap = probe.normalized;
        request.minimapFeatures = std::move(minMapFeatureData);
        request.ocrHints = app.latestOcrHints;
        request.requireOcrHint = !app.latestOcrHints.empty();
        const auto id = request.requestId;
        if (GlobalVisualLocalizer::Submit(std::move(request))) {
            app.lastVisualSubmitAt = consumedAt;
            app.lastVisualRequestCapturedAt = probe.source.capturedAt;
            app.visualRequestInFlight = std::make_pair(app.coordinateUiGeneration, probe.source.frame);
            app.activeVisualRequestId = id;
            Diagnostics::Record("visual-localization-submit",
                "mode=readout-background request=" + std::to_string(id) +
                    " frame=" + std::to_string(probe.source.frame));
        }
    }
}

void App::MinimapPass::ScheduleProbe() {
    if (!app.coordinateHandoff.ReadoutActive()) {
        app.readoutVisualWorker.Cancel();
        app.pendingReadoutGlobalCandidate.reset();
    } else if (!app.localizationServiceOnly && app.readoutVisualWorker.CanSubmit() &&
        app.snapshotFrameId != app.lastReadoutVisualSubmittedFrame &&
        app.readoutWorkSchedule.VisualDue(
            true, CoordinateHandoff::Clock::now(), app.CurrentEffectivePacing().readoutVisualProbeInterval)) {
        LocalizationLatencyTrace::Scope phase(app.localizationLatency, "probe-submit", app.snapshotFrameId);
        ReadoutVisualRequest request;
        request.session = app.coordinateSessionId;
        request.generation = app.coordinateUiGeneration;
        request.frame = app.snapshotFrameId;
        request.capturedAt = app.snapshotCapturedAt;
        request.clientRect = app.rect;
        request.geometryRevision = app.snapshotGeometryRevision;
        request.scene = app.playerCurrentSceneId;
        request.center = app.lastPlayerImgMapCoordinate;
        request.terrainScale = app.minimapTerrainScale;
        request.resources = app.featureResources;
        // Both Mats own immutable per-frame pixels, independent of the capture pool.
        request.snapshot = snapshot;
        request.minimap = minimapCrop.Pixels();
        request.trustedReference = app.trustedMinimapReference;
        request.globalHint = app.pendingReadoutGlobalCandidate;
        request.globalRequest = app.pendingReadoutGlobalRequest;
        if (app.readoutVisualWorker.Submit(std::move(request))) {
            app.lastReadoutVisualSubmittedFrame = app.snapshotFrameId;
            app.pendingReadoutGlobalCandidate.reset();
        }
    }
}
