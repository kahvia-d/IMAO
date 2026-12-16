#include "../Runtime/UiLanguage.h"
#include "MinimapPass.h"
#include "../Runtime/RuntimeStatus.h"
#include "../Diagnostics/ReproCapture.h"
#include "../Coordinate/VisualLocalization/DenseMapConfirmer.h"
#include "../Coordinate/VisualLocalization/RecoveryPolicy.h"

#include <sstream>

namespace {
void RecordGlobalResult(const VisualLocalizationResult& result) {
    Diagnostics::Record("visual-localization-result",
        "quality=" + std::string(GlobalVisualLocalizer::QualityName(result.quality)) + " incomplete=" +
            std::to_string(result.searchIncomplete) + " recoveryAngle=" + std::to_string(result.recoveryAngle) +
            " attemptedAngle=" + std::to_string(result.attemptedRecoveryAngle) + " searchOffset=" +
            std::to_string(result.coarseSearchOffset) + " searchTotal=" + std::to_string(result.totalCoarseCandidates) +
            " verifiedRegions=" + std::to_string(result.verifiedCoarseCandidates) +
            " nextSearchOffset=" + std::to_string(result.nextCoarseSearchOffset) + " candidateHint=" +
            std::to_string(result.usedCandidateHint) + " readoutWindow=" + std::to_string(result.usedReadoutWindow) +
            " ambiguous=" + std::to_string(result.ambiguous) + " coarseCandidates=" +
            std::to_string(result.coarseCandidateCount) + " candidates=" + std::to_string(result.candidates.size()) +
            " mutualMatches=" + std::to_string(result.bestMutualMatchCount) + " inliers=" +
            std::to_string(result.bestInlierCount) + " affine=" + std::to_string(result.bestAffineEstimated) +
            " scale=" + std::to_string(result.bestObservedScale) +
            " scaleOk=" + std::to_string(result.bestScaleWithinExpectedRange) + " retrievalScore=" +
            std::to_string(result.bestRetrievalScore) + " coarseMs=" + std::to_string(result.coarseMilliseconds) +
            " verifyMs=" + std::to_string(result.verificationMilliseconds) +
            " totalMs=" + std::to_string(result.totalMilliseconds) + " request=" + std::to_string(result.requestId) +
            " hintVersion=" + std::to_string(result.hintVersion));
    std::ostringstream candidateDetails;
    for (std::size_t index = 0; index < result.candidates.size(); ++index) {
        const auto& candidate = result.candidates[index];
        if (index > 0) candidateDetails << ';';
        candidateDetails << index << '@' << candidate.sceneId << ':' << candidate.mapCenter.x << ','
                         << candidate.mapCenter.y << " inliers=" << candidate.inlierCount
                         << " ratio=" << candidate.inlierRatio << " error=" << candidate.medianReprojectionError
                         << " score=" << candidate.retrievalScore
                         << " quality=" << GlobalVisualLocalizer::QualityName(candidate.quality);
    }
    Diagnostics::Record("visual-localization-candidates", candidateDetails.str());
    ReproCapture::Record("global-visual-result",
        {{"inputStage", "global-minimap-input"}, {"quality", static_cast<int>(result.quality)},
            {"candidates", result.candidates.size()}});
}
} // namespace

bool App::MinimapPass::ConsumeGlobalResult() {
    LocalizationLatencyTrace::Scope phase(app.localizationLatency, "global-result", app.snapshotFrameId);
    VisualLocalizationResult result;
    if (!GlobalVisualLocalizer::TryTakeLatestResult(result)) return false;
    ReproCapture::Scope reproVisualResult({{"captureRun", result.sessionId}, {"frameId", result.frameId},
        {"requestId", result.requestId}, {"stage", "global-visual-consume"}});
    if (result.requestId != app.activeVisualRequestId) {
        Diagnostics::Record("visual-localization-stale",
            "reason=request-id result=" + std::to_string(result.requestId) +
                " active=" + std::to_string(app.activeVisualRequestId));
        return false;
    }
    if (app.visualRequestInFlight.has_value() && app.visualRequestInFlight->first == result.uiGeneration &&
        app.visualRequestInFlight->second == result.frameId) {
        app.visualRequestInFlight.reset();
    }
    app.activeVisualRequestId = 0;
    if (result.sessionId != app.coordinateSessionId || result.uiGeneration != app.coordinateUiGeneration ||
        result.frameId > app.snapshotFrameId || !app.lastCoordinateVisible) {
        Diagnostics::Record("visual-localization-stale", "frame=" + std::to_string(result.frameId));
        return false;
    }
    app.visualRecoveryHints.SetEpoch(app.coordinateSessionId, app.coordinateUiGeneration);
    RecordGlobalResult(result);
    if (result.candidates.empty() || result.ambiguous || result.quality == VisualLocalizationQuality::Rejected) {
        RejectGlobalResult(result);
        return false;
    }
    const auto& globalCandidate = result.candidates.front();
    if (app.coordinateHandoff.ReadoutActive()) {
        app.pendingReadoutGlobalCandidate = globalCandidate;
        app.pendingReadoutGlobalRequest = app.latestReadoutGlobalRequest = result.requestId;
        return false; // Revalidate on a captured image in the private probe worker.
    }
    return RevalidateGlobal(result);
}

void App::MinimapPass::RecordRecoveryOutcome(const VisualLocalizationResult& result, GlobalOutcome outcome) {
    const bool rejected = outcome == GlobalOutcome::Rejected;
    app.recoverySchedule.Completed(std::chrono::milliseconds(static_cast<long long>(result.totalMilliseconds)),
        rejected && result.hintVersion == 0);
    const auto failedWindow = rejected && result.usedReadoutWindow && !result.ambiguous && !result.candidates.empty() &&
        result.quality != VisualLocalizationQuality::Rejected && result.hintVersion == app.visualHintVersion &&
        !app.latestOcrHints.empty();
    app.visualRecoveryHints.Complete(
        result.requestId, result.searchIncomplete, rejected, !rejected, now, failedWindow ? result.hintVersion : 0);
    if (rejected && result.hintVersion && app.visualRecoveryHints.PreserveGlobal(now)) {
        const bool retry = app.visualRecoveryHints.AllowReadoutRetry(app.visualHintVersion, now);
        Diagnostics::Record("visual-recovery-window",
            std::string(retry ? "mode=retry-armed" : "mode=global") + " request=" + std::to_string(result.requestId) +
                " hintVersion=" + std::to_string(result.hintVersion) +
                " currentHintVersion=" + std::to_string(app.visualHintVersion));
    }
}

void App::MinimapPass::RejectGlobalResult(const VisualLocalizationResult& result) {
    RecordRecoveryOutcome(result, GlobalOutcome::Rejected);
    ObserveVisualFailure(CoordinateHandoff::VisualSource::Global, result.frameId, app.lastVisualRequestCapturedAt);
    std::string rejectionReason;
    if (result.searchIncomplete) {
        rejectionReason = "search-budget-exhausted";
    } else if (result.coarseCandidateCount == 0) {
        rejectionReason = "no-coarse-map-tile";
    } else if (result.bestMutualMatchCount < 4) {
        rejectionReason = "no-stable-descriptor-correspondence";
    } else if (result.bestAffineEstimated && !result.bestScaleWithinExpectedRange) {
        rejectionReason = "geometry-scale-mismatch";
    } else {
        rejectionReason = "geometric-verification-rejected";
    }
    Diagnostics::Record("visual-localization-rejection",
        std::string("scope=global") + " reason=" + rejectionReason +
            " coarseCandidates=" + std::to_string(result.coarseCandidateCount) + " mutualMatches=" +
            std::to_string(result.bestMutualMatchCount) + " scale=" + std::to_string(result.bestObservedScale));
    if (result.hintVersion != 0 && result.hintVersion == app.visualHintVersion && !app.latestOcrHints.empty()) {
        app.latestOcrHints.clear();
        ++app.visualHintVersion;
        Diagnostics::Record("ocr-search-prior",
            "accepted=false action=fallback-global hintVersion=" + std::to_string(app.visualHintVersion));
    }
    app.globalVisualConfirmation.Reset();
    app.coordinateRecovery.OnRecognitionFailure();
    if (rejectionReason == "geometry-scale-mismatch") {
        RuntimeStatus::SetLocalization("recovering", {},
            DisplayLanguage::Choose("小地图与本地地图特征包不一致（已检索 ", "Minimap differs from local map data (") + std::to_string(result.coarseCandidateCount) +
                DisplayLanguage::Choose(" 块，但几何尺度不符）", " tiles found with incompatible scale)"));
    } else if (rejectionReason == "no-stable-descriptor-correspondence") {
        RuntimeStatus::SetLocalization("recovering", {}, DisplayLanguage::Choose("小地图已检索到地图块，但没有稳定地形特征对应", "Map tiles found without matching terrain"));
    } else {
        RuntimeStatus::SetLocalization("recovering", {},
            DisplayLanguage::Choose("小地图图像匹配失败（", "Minimap match failed (") + std::to_string(result.candidates.size()) + DisplayLanguage::Choose(" 个几何候选），正在重试", " candidates). Retrying"));
    }
}

bool App::MinimapPass::RevalidateGlobal(const VisualLocalizationResult& result) {
    VisualLocalizationCandidate candidate;
    const auto& globalCandidate = result.candidates.front();
    ReproCapture::Scope reproRevalidation(
        {{"frameId", app.snapshotFrameId}, {"sourceFrameId", result.frameId}, {"stage", "global-visual-revalidate"}});
    const bool featureRechecked = GlobalVisualLocalizer::TrackNearby(
        normalizedMinimap, minMapFeatureData, globalCandidate.sceneId, globalCandidate.mapCenter, 64.0, candidate);
    if (!featureRechecked) {
        // The candidate came from the index; the map pixels can still vouch for it when
        // the frame is too flat for the sparse re-check to find its own correspondences.
        const auto dense = DenseMapConfirmer::Confirm(normalizedMinimap, globalCandidate.sceneId,
            {globalCandidate.mapCenter.x, globalCandidate.mapCenter.y}, Scene::MinimapScale(globalCandidate.sceneId));
        Diagnostics::Record("dense-confirm",
            "where=revalidate scene=" + std::to_string(globalCandidate.sceneId) + " available=" +
                std::to_string(dense.available) + " accepted=" + std::to_string(dense.accepted) + " " + dense.detail);
        if (dense.accepted)
            candidate = globalCandidate;
        else {
            Diagnostics::Record("visual-localization-revalidate",
                "accepted=false scene=" + std::to_string(globalCandidate.sceneId) +
                    " request=" + std::to_string(result.requestId));
            ObserveVisualFailure(CoordinateHandoff::VisualSource::Global, app.snapshotFrameId, app.snapshotCapturedAt);
            RecordRecoveryOutcome(result, GlobalOutcome::Rejected);
            app.globalVisualConfirmation.Reset();
            app.coordinateRecovery.OnRecognitionFailure();
            RuntimeStatus::SetLocalization("recovering", {}, DisplayLanguage::Choose("小地图候选位置复核失败，正在重试", "Minimap position unconfirmed. Retrying"));
            return false;
        }
    }
    candidate.ocrHintMatched = globalCandidate.ocrHintMatched;
    // Repeated three-point translation votes can agree on the same wrong
    // landmark. Require independent geometric support before reacquisition
    // can publish a position or seed the big-map search.
    if (!HasReacquisitionSupport(
            candidate.affineEstimated, candidate.inlierCount, candidate.inlierRatio, candidate.coveredQuadrants)) {
        ObserveVisualFailure(CoordinateHandoff::VisualSource::Global, app.snapshotFrameId,
            featureRechecked ? app.snapshotCapturedAt : app.lastVisualRequestCapturedAt);
        RecordRecoveryOutcome(result, GlobalOutcome::Rejected);
        app.globalVisualConfirmation.Reset();
        Diagnostics::Record("visual-localization-revalidate",
            "accepted=false reason=weak-reacquisition-geometry request=" + std::to_string(result.requestId) +
                " frame=" + std::to_string(app.snapshotFrameId) + " sourceFrame=" + std::to_string(result.frameId) +
                " affine=" + std::to_string(candidate.affineEstimated) + " inliers=" +
                std::to_string(candidate.inlierCount) + " ratio=" + std::to_string(candidate.inlierRatio) +
                " quadrants=" + std::to_string(candidate.coveredQuadrants));
        app.coordinateRecovery.OnRecognitionFailure();
        return false;
    }
    RecordRecoveryOutcome(result, GlobalOutcome::Supported);
    if (app.globalVisualConfirmation.Observe(app.coordinateUiGeneration, app.snapshotFrameId,
            {candidate.sceneId, candidate.mapCenter.x, candidate.mapCenter.y}, now,
            globalCandidate.quality == VisualLocalizationQuality::Strong && featureRechecked)) {
        return Commit(candidate,
            {Source::Global, featureRechecked ? app.snapshotCapturedAt : app.lastVisualRequestCapturedAt,
                featureRechecked ? app.snapshotFrameId : result.frameId});
    }
    return false;
}

void App::MinimapPass::SubmitRecovery() {
    if (!minimapFeaturesReady || !GlobalVisualLocalizer::IsReady()) return;
    // The image-only matcher is always primary. OCR prewarming must never
    // postpone or cancel its first global request.
    const bool inFlight =
        app.visualRequestInFlight.has_value() && app.visualRequestInFlight->first == app.coordinateUiGeneration;
    if (inFlight) {
        Diagnostics::Record(
            "visual-localization-submit", "mode=coalesced frame=" + std::to_string(app.snapshotFrameId));
    }
    SubmitReadout(app.LocalTrackingStalled(now));
    // A later OCR result only stages a possible bounded retry; it cannot
    // invalidate this active global image-matching request.
    if (inFlight) return;
    if (!app.latestOcrHints.empty() && now - app.lastOcrSubmitAt > std::chrono::seconds(5)) {
        app.latestOcrHints.clear();
        ++app.visualHintVersion;
    }
    app.visualRecoveryHints.SetEpoch(app.coordinateSessionId, app.coordinateUiGeneration);
    const bool retryReadout =
        !app.latestOcrHints.empty() && app.visualRecoveryHints.AllowReadoutRetry(app.visualHintVersion, now);
    const bool preserveGlobal = app.visualRecoveryHints.PreserveGlobal(now) && !retryReadout;
    const bool readoutWindow =
        !preserveGlobal && app.latestOcrHints.size() >= 2 && app.latestOcrHints.size() <= Scene::sceneIds.size();
    const auto submitAt = CoordinateHandoff::Clock::now();
    if (!app.recoverySchedule.Due(
            submitAt, app.lastVisualSubmitAt, readoutWindow, app.globalVisualConfirmation.Pending(), normalizedMinimap))
        return;
    VisualLocalizationRequest visualRequest;
    visualRequest.sessionId = app.coordinateSessionId;
    visualRequest.uiGeneration = app.coordinateUiGeneration;
    visualRequest.frameId = app.snapshotFrameId;
    visualRequest.requestId = app.nextVisualRequestId++;
    visualRequest.normalizedMinimap = normalizedMinimap;
    visualRequest.minimapFeatures = minMapFeatureData;
    visualRequest.ocrHints = preserveGlobal ? std::vector<VisualMapHint>{} : app.latestOcrHints;
    const auto scopeKey = ApplyFloorHint(visualRequest, preserveGlobal);
    const auto requestId = visualRequest.requestId;
    visualRequest.requireOcrHint = !visualRequest.ocrHints.empty();
    visualRequest.hintVersion = visualRequest.requireOcrHint ? app.visualHintVersion : 0;
    const auto submittedVersion = visualRequest.hintVersion;
    const auto submittedHintCount = visualRequest.ocrHints.size();
    const auto submittedBounded = visualRequest.requireOcrHint;
    if (!GlobalVisualLocalizer::Submit(std::move(visualRequest))) return;
    app.recoverySchedule.Submitted(submittedBounded, normalizedMinimap);
    app.visualRecoveryHints.Submitted(requestId, scopeKey, submittedBounded, retryReadout);
    if (retryReadout)
        Diagnostics::Record("visual-recovery-window",
            "mode=retry-submitted request=" + std::to_string(requestId) +
                " hintVersion=" + std::to_string(submittedVersion));
    app.lastVisualSubmitAt = submitAt;
    app.lastVisualRequestCapturedAt = app.snapshotCapturedAt;
    app.visualRequestInFlight = std::make_pair(app.coordinateUiGeneration, app.snapshotFrameId);
    app.activeVisualRequestId = requestId;

    Diagnostics::Record("visual-localization-submit",
        "mode=" + std::string(submittedBounded ? "ocr-bounded" : "global") +
            " frame=" + std::to_string(app.snapshotFrameId) + " request=" + std::to_string(app.activeVisualRequestId) +
            " hintVersion=" + std::to_string(submittedVersion) + " minimapKeypoints=" +
            std::to_string(minMapFeatureData.imgKeypoints.size()) + " ocrHints=" + std::to_string(submittedHintCount));
}

std::string App::MinimapPass::ApplyFloorHint(VisualLocalizationRequest& visualRequest, bool preserveGlobal) {
    std::string scopeKey;
    if (visualRequest.ocrHints.empty() && app.playerCurrentSceneId == 0 && !preserveGlobal) {
        const auto scope = LayeredMap::ScopeHint();
        const auto key = std::to_string(scope.sceneId) + "/" + scope.floorId + "/" + std::to_string(scope.mapX) + "/" +
            std::to_string(scope.mapY);
        if (scope.valid && app.visualRecoveryHints.AllowScope(key, now)) {
            scopeKey = key;
            visualRequest.ocrHints.push_back({scope.sceneId, {scope.mapX, scope.mapY}});
            ++app.visualHintVersion;
            Diagnostics::Record(
                "layered-floor-scope-used", "scope=" + key + " hintVersion=" + std::to_string(app.visualHintVersion));
        }
    }
    return scopeKey;
}
