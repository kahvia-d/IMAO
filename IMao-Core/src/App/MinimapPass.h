#pragma once
#include "App.h"
#include "MinimapFix.h"
#include "../Runtime/MinimapCrop.h"

// Stack-bound to a single screenshot. Only App owns state that crosses
// frames. No worker receives this object or a reference to its scratch data.
class App::MinimapPass {
    using Time = MinimapFix::Clock::time_point;
    using Source = MinimapFix::Source;

public:
    MinimapPass(App& owner, const CapturePixels& pixels, MinimapCrop& crop)
        : app(owner), snapshot(pixels), minimapCrop(crop) {}
    bool Run();

private:
    App& app;
    const CapturePixels& snapshot;
    MinimapCrop& minimapCrop;
    cv::Mat normalizedMinimap;
    ImageFeatureData minMapFeatureData;
    MinimapFeatureDiagnostics minimapDiagnostics;
    bool minimapFeaturesReady = false;
    bool visualPrepared = false;
    const Time now = MinimapFix::Clock::now();
    std::vector<ReadoutRegion::Window> regionWindows;

    MinimapFix CurrentFix(Source source) const { return {source, app.snapshotCapturedAt, app.snapshotFrameId}; }

    bool HasDisplayLock() const;
    void PublishReadout();
    void PrepareVisualFrame();
    void ReportFeatures() const;
    void ObserveLayers(const Coordinate& center, Time capturedAt);
    void ObserveVisualFailure(CoordinateHandoff::VisualSource source, std::uint64_t frame, Time capturedAt);

    // Candidate pointers are borrowed only while consuming one OCR result.
    struct Reading {
        const CoordinateCandidate* candidate;
        OcrCoordinateGate::Reading projected;
        OcrCoordinateGate::Lock lock;
        ReadoutRegion::Verdict terrain;
    };
    bool ConsumeReadout();
    ReadoutRegion::Verdict UpdateReadoutHints(const CoordinateRecognitionResult& ocrResult);
    ReadoutRegion::Verdict CorroborateRegion(
        const CoordinateRecognitionResult& readout, const std::vector<VisualMapHint>& hints);
    bool CanUseReadoutLock() const;
    OcrCoordinateGate::Lock MakeReadoutLock(Time capturedAt) const;
    std::optional<CoordinateTrust::Candidate> ReachableReading(const CoordinateRecognitionResult& ocrResult) const;
    bool OfferRegion(const CoordinateRecognitionResult& result, const CoordinateCandidate& candidate, Time consumedAt);
    std::optional<Reading> SelectReading(const CoordinateRecognitionResult& ocrResult, ReadoutRegion::Verdict terrain,
        Time consumedAt, bool& offeredRegion);
    bool ConfirmReading(const CoordinateRecognitionResult& ocrResult, const Reading& selected);
    bool CommitReadout(const CoordinateRecognitionResult& ocrResult, const Reading& selected,
        const OcrCoordinateGate::Decision& decision);
    void SubmitReadout(bool stalledTracker, bool heightOnly = false);
    int DiagnoseScene(const Coordinate& identifyCoordinate) const;

    // Private visual worker while OCR owns the position.
    void ConsumeProbe();
    bool CommitProbe(const ReadoutVisualResult& probe);
    void SubmitProbeSearch(const ReadoutVisualResult& probe, Time consumedAt);
    void ScheduleProbe();

    // Global search and independent revalidation.
    bool ConsumeGlobalResult();
    enum class GlobalOutcome { Rejected, Supported };
    void RecordRecoveryOutcome(const VisualLocalizationResult& result, GlobalOutcome outcome);
    void RejectGlobalResult(const VisualLocalizationResult& result);
    bool RevalidateGlobal(const VisualLocalizationResult& result);
    void SubmitRecovery();
    std::string ApplyFloorHint(VisualLocalizationRequest& visualRequest, bool preserveGlobal);

    enum class Resume { Miss, Pending, Accepted };
    void ReportHeldPosition(const char* message) const;
    bool RecoverPosition();
    bool TryRegionHint();
    Resume TryResumeHint();
    bool VerifyResumeTerrain(const MinimapResumeHint& hint, VisualLocalizationCandidate& candidate);
    bool TrackPosition();
    void LocalMatchFailed();
    void ObserveContinuityLoss();
    bool HoldFeatureless();
    bool TrackLocal(VisualLocalizationCandidate& tracked);
    bool ConfirmRecentPosition(VisualLocalizationCandidate& tracked);
    bool TryContourTracking();
    bool HandleTrackingLoss();
    void StartTrackingRecovery();

    // Only Commit can install a new minimap position.
    bool Commit(VisualLocalizationCandidate candidate, MinimapFix fix);
    bool CheckGeometry(const VisualLocalizationCandidate& candidate, const MinimapFix& fix, double& commitJumpUnits);
    bool AcceptSource(const VisualLocalizationCandidate& candidate, const MinimapFix& fix);
    void ApplyPosition(VisualLocalizationCandidate& candidate, const MinimapFix& fix);
    void RecordPosition(const VisualLocalizationCandidate& candidate, const MinimapFix& fix, double commitJumpUnits);
};
