#pragma once

#include "../../Feature/Match/FeatureMatch.h"
#include "../../Feature/RuntimeFeatureRepository.h"
#include "../CoordinateStruct.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

enum class VisualLocalizationQuality {
    Rejected,
    Marginal,
    Strong
};

struct VisualMapHint {
    int sceneId = 0;
    Coordinate mapCoordinate;
};

struct VisualLocalizationCandidate {
    int sceneId = 0;
    Coordinate mapCenter;
    double rotationDegrees = 0.0;
    double scale = 0.0;
    int mutualMatchCount = 0;
    int inlierCount = 0;
    double inlierRatio = 0.0;
    double medianReprojectionError = 0.0;
    int coveredQuadrants = 0;
    bool affineEstimated = false;
    bool scaleWithinExpectedRange = false;
    double retrievalScore = 0.0;
    // Only populated by the fixed-scale translation-vote fallback. Higher is
    // better and represents the median descriptor agreement of its support.
    double translationDescriptorScore = 0.0;
    bool ocrHintMatched = false;
    VisualLocalizationQuality quality = VisualLocalizationQuality::Rejected;
    bool distributedTerrain = false;

    bool SupportsTerrainWindow() const {
        if (!affineEstimated || !scaleWithinExpectedRange || quality == VisualLocalizationQuality::Rejected)
            return false;
        return (inlierCount >= 8 && coveredQuadrants >= 3 && inlierRatio >= .50 && medianReprojectionError <= 1.5) ||
            (distributedTerrain && inlierCount >= 6 && coveredQuadrants >= 2 &&
                inlierRatio >= .65 && medianReprojectionError <= 1.2);
    }
};

#ifdef IMAO_VISUAL_REGRESSION
// The tracking thread and the recovery thread account for their own work.
inline thread_local std::uint64_t replayMinimapPairs = 0;
#endif
struct VisualLocalizationRequest {
    std::uint64_t sessionId = 0;
    std::uint64_t uiGeneration = 0;
    std::uint64_t frameId = 0;
    // A recovery can submit a hint-scoped retry while an older global request
    // is still running.  App accepts only the active request id.
    std::uint64_t requestId = 0;
    std::uint64_t hintVersion = 0;
    cv::Mat normalizedMinimap;
    ImageFeatureData minimapFeatures;
    std::vector<VisualMapHint> ocrHints;
    bool requireOcrHint = false;
#ifdef IMAO_VISUAL_REGRESSION
    std::optional<std::chrono::steady_clock::time_point> completePageAt;
#endif
    void NormalizeHints() {
        if (ocrHints.empty()) requireOcrHint = false;
        if (!requireOcrHint) hintVersion = 0;
    }
};

struct VisualLocalizationResult {
    std::uint64_t sessionId = 0;
    std::uint64_t uiGeneration = 0;
    std::uint64_t frameId = 0;
    std::uint64_t requestId = 0;
    std::uint64_t hintVersion = 0;
    VisualLocalizationQuality quality = VisualLocalizationQuality::Rejected;
    bool ambiguous = false;
    bool searchIncomplete = false;
    double recoveryAngle = 0.0;
    double attemptedRecoveryAngle = 0.0;
    // Recovery visits later ranked regions on subsequent frames. Counts refer
    // to the unrotated query, even when an optional rotation is interrupted.
    std::size_t coarseSearchOffset = 0;
    std::size_t totalCoarseCandidates = 0;
    std::size_t verifiedCoarseCandidates = 0;
    std::size_t nextCoarseSearchOffset = 0;
    bool usedCandidateHint = false;
    bool usedReadoutWindow = false;
    std::vector<VisualLocalizationCandidate> candidates;
    std::size_t coarseCandidateCount = 0;
    int bestMutualMatchCount = 0;
    int bestInlierCount = 0;
    double bestObservedScale = 0.0;
    bool bestAffineEstimated = false;
    bool bestScaleWithinExpectedRange = false;
    double bestRetrievalScore = 0.0;
    double coarseMilliseconds = 0.0;
    double verificationMilliseconds = 0.0;
    double totalMilliseconds = 0.0;
#ifdef IMAO_VISUAL_REGRESSION
    std::uint64_t recoveryPairs = 0;
    std::optional<std::uint64_t> recoveryCycles;
    double replayScoringMs = 0.0, replayGroupingMs = 0.0;
    bool replayCompleted = false;
#endif
};

struct MinimapFeatureDiagnostics {
    int rawKeypointCount = 0;
    int retainedKeypointCount = 0;
    int dynamicMaskPercent = 0;
    bool temporalMaskApplied = false;
    bool adaptivePlayerMaskApplied = false;
    cv::Mat featureMask;
};

class GlobalVisualLocalizer {
public:
    static bool Initialize(std::shared_ptr<const RuntimeFeatureResources> resources, std::string& error,
        const std::vector<VisualMapHint>& beacons = {});
    static void Shutdown();
    static bool IsReady();

    // trustedReference is the normalized crop from the most recent confirmed
    // player position. When it can be registered reliably, dynamic HUD and
    // transparent-background pixels are removed from the feature mask.
    static bool PrepareMinimap(const cv::Mat& minimap, cv::Mat& normalized,
        ImageFeatureData& features, const cv::Mat* trustedReference = nullptr,
        MinimapFeatureDiagnostics* diagnostics = nullptr, double surfThreshold = 60.0);

    static bool Submit(VisualLocalizationRequest request);
    static bool TryTakeLatestResult(VisualLocalizationResult& result);
    static void CancelPending();

    static VisualLocalizationResult LocateForDiagnostics(
        std::shared_ptr<const RuntimeFeatureResources> resources,
        const VisualLocalizationRequest& request);

    // Bounded terrain check on the map-named plane. Never sufficient for publication alone.
    static VisualLocalizationCandidate ProbeRegion(const cv::Mat& normalized,
        const ImageFeatureData& features, const VisualMapHint& hint,
        std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max());

    // Freeze a scale calibrated by an independently verified acquisition for
    // the whole local-tracking interval; do not update it from each local fit.
    static bool TrackLocal(const cv::Mat& normalizedMinimap,
        const ImageFeatureData& minimapFeatures, int sceneId,
        const Coordinate& previousMapCenter,
        VisualLocalizationCandidate& result,
        double fixedTerrainScale = 0.0);

    // Revalidates a recently known area after returning from a full-screen UI.
    // Unlike TrackLocal this may inspect neighbouring map tiles, but it never
    // becomes a position until the caller validates the current minimap frame.
    static bool TrackNearby(const cv::Mat& normalizedMinimap,
        const ImageFeatureData& minimapFeatures, int sceneId,
        const Coordinate& previousMapCenter, double searchRadius,
        VisualLocalizationCandidate& result);

    static std::string_view QualityName(VisualLocalizationQuality quality);
};

// One background probe thread. Bind to this snapshot's engine once.
// Track uses stack-local scratch and immutable subsets from a synchronized
// cache. It never holds the runtime coordination mutex during revalidation.
class VisualTrackingContext {
public:
 explicit VisualTrackingContext(std::shared_ptr<const RuntimeFeatureResources> resources);
 ~VisualTrackingContext();
 bool Track(const cv::Mat& normalized,const ImageFeatureData& features,int scene,
  const Coordinate& center,VisualLocalizationCandidate& result,double radius=0,double fixedScale=0);
private:struct State;std::unique_ptr<State> state_;
};
