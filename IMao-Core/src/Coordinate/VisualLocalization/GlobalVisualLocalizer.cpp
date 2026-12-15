#include <iostream>
#include "GlobalVisualLocalizer.h"

#include "../../Diagnostics/Diagnostics.h"
#include "../../Diagnostics/ThreadRole.h"
#include "../../Diagnostics/ThreadWorkTiming.h"
#include "../../Diagnostics/ReproCapture.h"
#include "../../Runtime/ThreadPriority.h"
#include "RecoveryPolicy.h"
#include "CoarseSearchCoverage.h"
#include "MinimapTrackingGeometry.h"
#include "MinimapTerrainEvidence.h"
#include "MinimapTerrainRefinement.h"
#include "MinimapTranslation.h"
#include "../../Feature/Match/UniqueMapFeatures.h"
#include "../../Feature/Match/FeatureRowCache.h"
#ifdef IMAO_VISUAL_REGRESSION
#include "../../Feature/Match/LayerMatchReuse.h"
#endif
#include "../../Feature/Match/EncodedExactMatcher.h"
#include "../../Feature/Match/PackedViewportIndex.h"
#include "../../Feature/Match/RecoveryRows.h"
#include "../../Feature/VisualIndex/VisualIndexRetrieval.h"
#include "../../Feature/VisualIndex/MinimapTileGroups.h"

#include <opencv2/calib3d.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/flann.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/xfeatures2d.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <numeric>
#include <span>
#include <thread>
#include <unordered_map>

namespace {
#ifdef IMAO_VISUAL_REGRESSION
thread_local double replayScoringMs = 0.0, replayGroupingMs = 0.0;
#endif

bool EncodedMinimapCacheEnabled() {
    static const bool enabled = [] {
        char value[16]{}; size_t length = 0;
        return getenv_s(&length, value, sizeof(value), "IMAO_MINIMAP_ENCODED_CACHE") != 0 || value[0] != '0';
    }();
    return enabled;
}
constexpr std::size_t kMaximumCoarseCandidates = 12;
constexpr double kExpectedScale = 194.0 / 184.0;
constexpr double kMaximumScaleDeviation = 0.15;
constexpr double kDuplicateCenterDistance = 24.0;
constexpr double kOcrHintDistance = 160.0;
constexpr double kOcrHintSearchRadius = 384.0;
// These values must stay aligned with KuroMapFeatureBuilder::VerifyReference.
// The public-map descriptor pack is built from an 80 px terrain ring with
// SURF's 60 threshold.  A looser runtime detector produced a large number of
// HUD/anti-aliasing descriptors that were absent from the pack, so retrieval
// could miss an otherwise exact map tile before geometric verification began.
constexpr int kMinimapTerrainRadius = 80;
constexpr int kPlayerMarkerMaskRadius = MinimapTerrainEvidence::PlayerMaskRadius;
constexpr double kMinimumTemporalRegistrationResponse = 0.12;
constexpr double kMaximumTemporalRegistrationShift = 16.0;
constexpr int kDynamicDescriptorPadding = 11;
constexpr double kMinimapSurfThreshold = 60.0;
constexpr float kDescriptorRatioThreshold = 0.72f;
constexpr float kDescriptorDistanceThreshold = 0.60f;
// The public Kuro tiles and the in-game minimap share a known north-up scale.
// A global affine fit is unnecessarily fragile when only a few terrain details
// survive the minimap mask, so retain the stricter descriptor gate used by the
// field verifier and vote directly for the map position implied by each match.
constexpr float kTranslationVoteRatioThreshold = 0.65f;
constexpr float kTranslationVoteDistanceThreshold = 0.50f;
constexpr double kTranslationVoteRadius = 8.0;
constexpr int kMinimumTranslationVotes = 3;

cv::Mat ToGray(const cv::Mat& image) {
    cv::Mat gray;
    if (image.channels() == 1) gray = image;
    else if (image.channels() == 4) cv::cvtColor(image, gray, cv::COLOR_BGRA2GRAY);
    else cv::cvtColor(image, gray, cv::COLOR_BGR2GRAY);
    return gray;
}

bool ExtractPreparedMinimapFeatures(const cv::Mat& normalized, ImageFeatureData& features,
    const cv::Mat* trustedReference, MinimapFeatureDiagnostics* diagnostics,
    double surfThreshold = kMinimapSurfThreshold) {
    if (normalized.empty()) return false;
    if (diagnostics != nullptr) *diagnostics = {};
    const cv::Mat gray = ToGray(normalized);
    cv::Mat baseMask(gray.size(), CV_8UC1, cv::Scalar(0));
    const cv::Point center(gray.cols / 2, gray.rows / 2);
    cv::circle(baseMask, center, kMinimapTerrainRadius, cv::Scalar(255), cv::FILLED);
    // The player-arrow core and the start of the direction cone are dynamic.
    // The remaining cone/background pixels are removed below when a recent
    // trusted frame can be registered to this crop.
    cv::circle(baseMask, center, kPlayerMarkerMaskRadius, cv::Scalar(0), cv::FILLED);
    auto surf = cv::xfeatures2d::SURF::create(surfThreshold, 8, 4, true, true);
    std::vector<cv::KeyPoint> rawKeypoints;
    // Counting keypoints is intentionally cheaper than producing a second
    // descriptor set. The latter is needed only for the rare fallback where
    // the temporal mask rejected every usable feature.
    surf->detect(gray, rawKeypoints, baseMask);
    if (rawKeypoints.size() < 24 && normalized.channels() >= 3) {
        baseMask = MinimapTerrainEvidence::TerrainMask(normalized);
        surf->detect(gray, rawKeypoints, baseMask);
        if (diagnostics != nullptr) diagnostics->adaptivePlayerMaskApplied = true;
    }
    if (diagnostics != nullptr) diagnostics->rawKeypointCount = static_cast<int>(rawKeypoints.size());

    cv::Mat mask = baseMask.clone();
    bool terrainMaskChanged = false;
    if (trustedReference != nullptr && !trustedReference->empty() &&
        trustedReference->size() == normalized.size()) {
        const cv::Mat referenceGray = ToGray(*trustedReference);
        cv::Mat referenceFloat;
        cv::Mat currentFloat;
        referenceGray.convertTo(referenceFloat, CV_32F);
        gray.convertTo(currentFloat, CV_32F);
        // Restrict phase correlation to the same static terrain annulus used
        // for feature detection. A reliable small translation preserves map
        // terrain while exposing the rotating cone and transparent backdrop.
        referenceFloat.setTo(0.0f, baseMask == 0);
        currentFloat.setTo(0.0f, baseMask == 0);
        cv::Mat window;
        cv::createHanningWindow(window, gray.size(), CV_32F);
        double response = 0.0;
        const cv::Point2d shift = cv::phaseCorrelate(referenceFloat, currentFloat, window, &response);
        if (response >= kMinimumTemporalRegistrationResponse &&
            cv::norm(shift) <= kMaximumTemporalRegistrationShift) {
            cv::Mat alignedReference;
            const cv::Mat transform = (cv::Mat_<double>(2, 3) << 1.0, 0.0, shift.x, 0.0, 1.0, shift.y);
            cv::warpAffine(referenceGray, alignedReference, transform, gray.size(), cv::INTER_LINEAR,
                cv::BORDER_REPLICATE);
            cv::Mat difference;
            cv::absdiff(gray, alignedReference, difference);
            cv::Scalar mean;
            cv::Scalar deviation;
            cv::meanStdDev(difference, mean, deviation, baseMask);
            const double threshold = std::clamp(mean[0] + deviation[0] * 1.25, 20.0, 80.0);
            cv::Mat dynamicMask;
            cv::threshold(difference, dynamicMask, threshold, 255, cv::THRESH_BINARY);
            cv::bitwise_and(dynamicMask, baseMask, dynamicMask);
            const cv::Mat kernel = cv::getStructuringElement(cv::MORPH_ELLIPSE,
                cv::Size(kDynamicDescriptorPadding, kDynamicDescriptorPadding));
            cv::dilate(dynamicMask, dynamicMask, kernel);
            cv::bitwise_and(dynamicMask, baseMask, dynamicMask);
            const int terrainPixels = cv::countNonZero(baseMask);
            const int dynamicPixels = cv::countNonZero(dynamicMask);
            terrainMaskChanged = dynamicPixels != 0;
            if (diagnostics != nullptr) {
                diagnostics->temporalMaskApplied = true;
                diagnostics->dynamicMaskPercent = terrainPixels > 0
                    ? static_cast<int>(std::lround(dynamicPixels * 100.0 / terrainPixels)) : 0;
            }
            mask.setTo(0, dynamicMask);
        }
    }

    std::vector<cv::KeyPoint> retainedKeypoints;
    cv::Mat retainedDescriptors;
    if (terrainMaskChanged) {
        surf->detectAndCompute(gray, mask, retainedKeypoints, retainedDescriptors);
    } else {
        retainedKeypoints = rawKeypoints;
        surf->compute(gray, retainedKeypoints, retainedDescriptors);
    }
    // Moving terrain must not leave a nonempty but unusably sparse request.
    // Retain the fixed player mask; geometry still validates every position.
    if (ShouldRetryWithoutTemporalMask(rawKeypoints.size(), retainedKeypoints.size())) {
        mask = baseMask;
        retainedKeypoints = rawKeypoints;
        surf->compute(gray, retainedKeypoints, retainedDescriptors);
        features = ImageFeatureData(retainedKeypoints, retainedDescriptors);
        if (diagnostics != nullptr) {
            diagnostics->temporalMaskApplied = false;
            diagnostics->dynamicMaskPercent = 0;
        }
    }
    else {
        features = ImageFeatureData(retainedKeypoints, retainedDescriptors);
    }
    if (diagnostics != nullptr) {
        diagnostics->retainedKeypointCount = static_cast<int>(retainedKeypoints.size());
        diagnostics->featureMask = mask;
    }
    return !features.imgDescriptors.empty();
}

double ElapsedMilliseconds(const std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
}

double Distance(const Coordinate& left, const Coordinate& right) {
    return std::hypot(left.x - right.x, left.y - right.y);
}

bool MatchesProjectedReadout(const VisualLocalizationCandidate& candidate, const std::vector<VisualMapHint>& hints) {
    return std::any_of(hints.begin(), hints.end(), [&](const auto& hint) {
        return hint.sceneId == candidate.sceneId &&
            Distance(candidate.mapCenter, hint.mapCoordinate) <= kOcrHintDistance;
    });
}

bool TileMatchesHint(const MapVisualTile& tile, int resultSceneId,
    const std::vector<VisualMapHint>& hints) {
    for (const auto& hint : hints) {
        if (hint.sceneId != resultSceneId) continue;
        const double nearestX = std::clamp(hint.mapCoordinate.x,
            static_cast<double>(tile.minX), static_cast<double>(tile.maxX));
        const double nearestY = std::clamp(hint.mapCoordinate.y,
            static_cast<double>(tile.minY), static_cast<double>(tile.maxY));
        if (std::hypot(hint.mapCoordinate.x - nearestX,
            hint.mapCoordinate.y - nearestY) <= kOcrHintSearchRadius) return true;
    }
    return false;
}

using MinimapTranslation::TranslationVote;

double Median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const std::size_t middle = values.size() / 2;
    return values.size() % 2 == 0
        ? (values[middle - 1] + values[middle]) / 2.0
        : values[middle];
}

VisualLocalizationCandidate BuildTranslationVoteCandidate(const std::vector<TranslationVote>& votes,
    const cv::Size minimapSize, int sceneId, double retrievalScore, int mutualMatchCount,
    double translationScale = 0.0) {
    if (translationScale <= 0.0) translationScale = Scene::MinimapScale(sceneId);
    VisualLocalizationCandidate candidate;
    candidate.sceneId = sceneId;
    candidate.retrievalScore = retrievalScore;
    candidate.mutualMatchCount = mutualMatchCount;
    if (votes.size() < static_cast<std::size_t>(kMinimumTranslationVotes)) return candidate;

    const auto bestSupport = MinimapTranslation::Support(votes, kTranslationVoteRadius);
    if (bestSupport.size() < static_cast<std::size_t>(kMinimumTranslationVotes)) return candidate;

    std::vector<double> centerXs;
    std::vector<double> centerYs;
    centerXs.reserve(bestSupport.size());
    centerYs.reserve(bestSupport.size());
    for (const auto index : bestSupport) {
        centerXs.push_back(votes[index].mapCenter.x);
        centerYs.push_back(votes[index].mapCenter.y);
    }
    candidate.mapCenter = { Median(std::move(centerXs)), Median(std::move(centerYs)) };

    std::vector<double> residuals;
    std::vector<double> descriptorDistances;
    std::array<bool, 4> quadrants{};
    const cv::Point2d minimapCenter(minimapSize.width / 2.0, minimapSize.height / 2.0);
    for (const auto index : bestSupport) {
        const auto& vote = votes[index];
        const double residual = std::hypot(vote.mapCenter.x - candidate.mapCenter.x,
            vote.mapCenter.y - candidate.mapCenter.y);
        if (residual > kTranslationVoteRadius) continue;
        residuals.push_back(residual);
        descriptorDistances.push_back(vote.descriptorDistance);
        const int quadrant = (vote.minimapPoint.x >= minimapCenter.x ? 1 : 0) +
            (vote.minimapPoint.y >= minimapCenter.y ? 2 : 0);
        quadrants[quadrant] = true;
    }
    if (residuals.size() < static_cast<std::size_t>(kMinimumTranslationVotes)) return VisualLocalizationCandidate{};

    candidate.sceneId = sceneId;
    candidate.retrievalScore = retrievalScore;
    candidate.mutualMatchCount = mutualMatchCount;
    candidate.inlierCount = static_cast<int>(residuals.size());
    candidate.inlierRatio = static_cast<double>(candidate.inlierCount) / static_cast<double>(votes.size());
    candidate.medianReprojectionError = Median(std::move(residuals));
    candidate.translationDescriptorScore = 1.0 / (1.0 + Median(std::move(descriptorDistances)));
    candidate.coveredQuadrants = static_cast<int>(std::count(quadrants.begin(), quadrants.end(), true));
    candidate.scale = translationScale;
    candidate.scaleWithinExpectedRange = true;
    // This is intentionally a fixed-scale translation estimate, not a failed
    // affine estimate. App requires an independent next frame before using it.
    candidate.affineEstimated = false;
    candidate.quality = VisualLocalizationQuality::Marginal;
    return candidate;
}

std::vector<VisualLocalizationCandidate> BuildTranslationVoteCandidates(std::vector<TranslationVote> votes,
    const cv::Size minimapSize, int sceneId, double retrievalScore, int mutualMatchCount) {
    std::vector<VisualLocalizationCandidate> candidates;
    candidates.reserve(kMaximumCoarseCandidates);
    while (votes.size() >= static_cast<std::size_t>(kMinimumTranslationVotes) &&
        candidates.size() < kMaximumCoarseCandidates) {
        auto candidate = BuildTranslationVoteCandidate(votes, minimapSize, sceneId,
            retrievalScore, mutualMatchCount);
        if (candidate.inlierCount < kMinimumTranslationVotes) break;
        candidates.push_back(candidate);
        votes.erase(std::remove_if(votes.begin(), votes.end(), [&](const auto& vote) {
            return std::hypot(vote.mapCenter.x - candidate.mapCenter.x,
                vote.mapCenter.y - candidate.mapCenter.y) <= kDuplicateCenterDistance;
        }), votes.end());
    }
    return candidates;
}

int QualityRank(VisualLocalizationQuality quality) {
    return static_cast<int>(quality);
}

bool BetterCandidate(const VisualLocalizationCandidate& left, const VisualLocalizationCandidate& right) {
    if (QualityRank(left.quality) != QualityRank(right.quality)) {
        return QualityRank(left.quality) > QualityRank(right.quality);
    }
    if (left.ocrHintMatched != right.ocrHintMatched) return left.ocrHintMatched;
    if (left.affineEstimated != right.affineEstimated) return left.affineEstimated;
    // A fixed-scale translation vote has no fitted degrees of freedom. Its
    // residual is therefore the decisive evidence; descriptor score and vote
    // count mainly reflect how many unrelated map features were considered.
    if (!left.affineEstimated && !right.affineEstimated) {
        if (left.medianReprojectionError != right.medianReprojectionError) {
            return left.medianReprojectionError < right.medianReprojectionError;
        }
        if (left.translationDescriptorScore != right.translationDescriptorScore) {
            return left.translationDescriptorScore > right.translationDescriptorScore;
        }
    }
    if (left.inlierCount != right.inlierCount) return left.inlierCount > right.inlierCount;
    if (left.inlierRatio != right.inlierRatio) return left.inlierRatio > right.inlierRatio;
    if (left.medianReprojectionError != right.medianReprojectionError) {
        return left.medianReprojectionError < right.medianReprojectionError;
    }
    if (left.retrievalScore != right.retrievalScore) return left.retrievalScore > right.retrievalScore;
    return std::tie(left.sceneId, left.mapCenter.y, left.mapCenter.x) <
        std::tie(right.sceneId, right.mapCenter.y, right.mapCenter.x);
}

class VisualLocalizationEngine {
    struct SearchProgress {
        std::size_t offset = 0, total = 0, verified = 0, next = 0;
        std::vector<uint32_t> rankedRegions;
        double coarseMilliseconds = 0.0, windowMilliseconds = 0.0;
        std::chrono::steady_clock::time_point verificationStart{};
    };
    struct MatchedRows {
        // Stack-local to one LocateOnce/Track, including interruption paths.
        // Only a cache miss opens a read view.
        FeatureRowCache::ReadBatch batch;
        std::shared_ptr<const ImageFeatureData> subset;
        std::vector<uint32_t> selected;
        int Count() const { return subset ? subset->imgDescriptors.rows : static_cast<int>(selected.size()); }
        const cv::Point2f& Point(int row) const {
            return subset ? subset->imgKeypoints[row].pt : batch->Rows().points[selected[row]].pt;
        }
        ExactMatchScratch scratch;
        std::vector<std::array<cv::DMatch, 2>> forward;
        std::optional<ImageFeatureData> detail;
    };
    static void RefineIfWeak(VisualLocalizationCandidate& candidate, const cv::Mat& minimap,
        const ImageFeatureData& features, int scene, double scale, MatchedRows& matched,
        const std::function<bool()>& interrupted) {
        if (minimap.empty() || !matched.subset || matched.forward.size() < 2 ||
            (candidate.affineEstimated && candidate.quality != VisualLocalizationQuality::Rejected)) return;
        const auto seed = MinimapTerrainRefinement::Seed(*matched.subset, features, matched.forward,
            matched.scratch.reverseRows, {minimap.cols * 0.5, minimap.rows * 0.5}, scale);
        if (!seed) return;
        if (interrupted && interrupted()) throw SearchInterrupted{};
        if (!matched.detail) {
            matched.detail.emplace();
            ExtractPreparedMinimapFeatures(minimap, *matched.detail, nullptr, nullptr, 15.0);
        }
        if (auto refined = MinimapTerrainRefinement::Verify(*matched.subset, *matched.detail,
                minimap.size(), scene, scale, *seed, interrupted)) {
            refined->retrievalScore = candidate.retrievalScore;
            candidate = *refined;
        }
    }
public:
    explicit VisualLocalizationEngine(std::shared_ptr<const RuntimeFeatureResources> resources,
        const std::vector<VisualMapHint>& beacons = {})
        : resources_(std::move(resources)),
          tileGroups_(resources_->visualIndex.tiles, resources_->baseVisualTileCount, Scene::SceneNameToId("World")),
          rowCache_(resources_->map, 64 * 1024 * 1024, EncodedMinimapCacheEnabled()), vocabularyIndex_([&] {
            FrameStorage::Scope owner(FrameStorage::Origin::MinimapVocabulary);
            // Immutable snapshot, float vocabulary and four trees. Keep the
            // original single-worker lookup and avoid miniflann's 2 MiB clone.
            const auto& words = resources_->visualIndex.vocabulary;
            return ViewportFlann::WordIndex(words.isContinuous() ? words : words.clone(), {}, {});
        }()) {
        IndexBeacons(beacons);
        if (Diagnostics::MemoryTraceEnabled()) Diagnostics::Record("minimap-candidate-storage",
            std::string("mode=") + (EncodedMinimapCacheEnabled() ? "encoded" : "float") + " budgetCharge=float-equivalent");
    }

    VisualLocalizationResult Locate(const VisualLocalizationRequest& request, double recoveryAngle = 0.0,
        const std::function<bool()>& interrupted = {}, CoarseSearchCoverage* coverage = nullptr) const {
        const auto start = std::chrono::steady_clock::now();
        VisualLocalizationResult result;
        result.sessionId = request.sessionId; result.uiGeneration = request.uiGeneration;
        result.frameId = request.frameId; result.requestId = request.requestId; result.hintVersion = request.hintVersion;
        SearchProgress progress;
        try {
            // Every frame first gets a chance in its real orientation. Expensive
            // rotation recovery advances across frames instead of monopolizing a worker.
            // Later pages must not repeat complete optional-pack scans. They
            // have the same budget as page zero and include the base map too.
            result = LocateOnce(request, interrupted,
                request.requireOcrHint || recoveryAngle == 0.0,
                request.requireOcrHint ? nullptr : coverage, &progress);
            const bool supported = std::any_of(result.candidates.begin(), result.candidates.end(), [](const auto& value) {
                return value.quality != VisualLocalizationQuality::Rejected &&
                    HasReacquisitionSupport(value.affineEstimated, value.inlierCount, value.inlierRatio, value.coveredQuadrants);
            });
            if (!supported && recoveryAngle != 0.0 && !request.requireOcrHint && !request.normalizedMinimap.empty()) {
                if (interrupted && interrupted()) throw SearchInterrupted{};
                VisualLocalizationRequest rotated = request;
                // The shallow copy still shares the caller's pixels. Give warpAffine
                // a separate output so floor matching can read the original crop.
                rotated.normalizedMinimap.release();
                const cv::Point2f center(request.normalizedMinimap.cols / 2.0f, request.normalizedMinimap.rows / 2.0f);
                cv::warpAffine(request.normalizedMinimap, rotated.normalizedMinimap,
                    cv::getRotationMatrix2D(center, recoveryAngle, 1.0), request.normalizedMinimap.size(),
                    cv::INTER_LINEAR, cv::BORDER_REFLECT_101);
                if (ExtractPreparedMinimapFeatures(rotated.normalizedMinimap, rotated.minimapFeatures, nullptr, nullptr)) {
                    auto recovered = LocateOnce(rotated, interrupted, false);
                    recovered.recoveryAngle = recoveryAngle;
                    // Rotation recovery still requires strong geometry; translation votes cannot publish.
                    if (recovered.quality == VisualLocalizationQuality::Strong) {
                        for (auto& candidate : recovered.candidates) {
                            candidate.rotationDegrees -= recoveryAngle;
                            while (candidate.rotationDegrees > 180.0) candidate.rotationDegrees -= 360.0;
                            while (candidate.rotationDegrees <= -180.0) candidate.rotationDegrees += 360.0;
                        }
                        result = std::move(recovered);
                    }
                }
            }
            if (coverage) coverage->CompletePage();
        }
        catch (const SearchInterrupted&) {
            // An interrupted page cannot publish its candidates. Keep their
            // regions eligible so a later frame can validate them again.
            if (coverage) { coverage->InterruptPage(); progress.next = coverage->NextRank(progress.rankedRegions); }
            // The partial LocateOnce result was unwound. Retain its timings
            // without counting a later rotation retry as first-page work.
            if (progress.verificationStart != std::chrono::steady_clock::time_point{}) {
                result.coarseMilliseconds = progress.coarseMilliseconds;
                result.verificationMilliseconds = progress.windowMilliseconds + ElapsedMilliseconds(progress.verificationStart);
            }
            result.quality = VisualLocalizationQuality::Rejected;
            result.candidates.clear();
            result.searchIncomplete = true;
        }
        result.totalMilliseconds = ElapsedMilliseconds(start);
        result.attemptedRecoveryAngle = recoveryAngle;
        result.coarseSearchOffset = progress.offset;
        result.totalCoarseCandidates = progress.total;
        result.verifiedCoarseCandidates = progress.verified;
        result.nextCoarseSearchOffset = progress.next;
        return result;
    }

    // A weak translation close to the window can justify a more sensitive
    // extraction. A distant or empty window must not pay this cost, and the
    // new correspondences must independently pass all geometry checks.
    void RetrySparseWindow(VisualLocalizationCandidate& candidate, const cv::Mat& minimap,
        const ImageFeatureData& features, int sceneId, double scale, std::span<const uint32_t> rows,
        MatchedRows& matched, const std::function<bool()>& interrupted) const {
        if (features.imgDescriptors.rows >= 48 || rows.size() > 4096 ||
            candidate.inlierCount < 3 || (candidate.affineEstimated &&
            candidate.quality != VisualLocalizationQuality::Rejected)) return;
        if (interrupted && interrupted()) throw SearchInterrupted{};
        if (!matched.detail) {
            matched.detail.emplace();
            ExtractPreparedMinimapFeatures(minimap, *matched.detail, nullptr, nullptr, 15.);
        }
        const auto count = matched.detail->imgDescriptors.rows;
        if (count <= features.imgDescriptors.rows || count > 160) return;
        auto fit = VerifyRows(rows, *matched.detail, minimap.size(), sceneId, 0., {}, interrupted, matched, scale);
        if (fit.SupportsTerrainWindow()) candidate = fit;
    }

    // One OCR observation is projected into every approved scene. Try all
    // those small windows before paying for vocabulary retrieval and a full
    // page. A floor scope or multiple competing readings use the normal path.
    VisualLocalizationCandidate VerifyWindow(const cv::Mat& normalized, const ImageFeatureData& features,
        const VisualMapHint& hint, const std::vector<VisualMapHint>& hints, MatchedRows& matched,
        std::vector<uint32_t>& rows, const std::function<bool()>& interrupted) const {
        const auto& tiles = resources_->visualIndex.tiles;
        const double scale = Scene::MinimapScale(hint.sceneId);
        // Quantize the shortlist only. Adjacent reads can reuse cached
        // feature rows, and each new image still supplies its own fit.
        const double x = std::round(hint.mapCoordinate.x / 32) * 32;
        const double y = std::round(hint.mapCoordinate.y / 32) * 32;
        const double radius = kMinimapTerrainRadius * scale + 48;
        rows.clear();
        for (const auto index : tileGroups_.InScene(hint.sceneId)) {
            const auto& tile = tiles[index];
            if (tile.minX > x + radius || tile.maxX < x - radius ||
                tile.minY > y + radius || tile.maxY < y - radius) continue;
            resources_->VisitTileRows(index, [&](uint32_t row) {
                const auto& point = resources_->map.imgKeypoints.at(row).pt;
                if (std::abs(point.x - x) <= radius && std::abs(point.y - y) <= radius)
                    rows.push_back(row);
            });
        }
        if (rows.size() < 8) return {};
        std::sort(rows.begin(), rows.end());
        rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
        if (rows.size() < 8) return {};
        auto candidate = VerifyRows(rows, features, normalized.size(),
            hint.sceneId, 0.0, hints, interrupted, matched);
        RefineIfWeak(candidate, normalized, features, hint.sceneId,
            scale, matched, interrupted);
        if (Distance(candidate.mapCenter, hint.mapCoordinate) <= kDuplicateCenterDistance)
            RetrySparseWindow(candidate, normalized, features, hint.sceneId, scale, rows, matched, interrupted);
        return candidate;
    }

    VisualLocalizationCandidate ProbeRegion(const cv::Mat& normalized, const ImageFeatureData& features,
        const VisualMapHint& hint, std::chrono::steady_clock::time_point deadline) const {
        if (normalized.empty() || features.imgDescriptors.rows < 6 ||
            !Scene::IsRuntimeApproved(hint.sceneId)) return {};
        MatchedRows matched;
        matched.scratch.streamSmallQueries = true;
        std::vector<uint32_t> rows;
        const auto expired = [deadline] { return std::chrono::steady_clock::now() >= deadline; };
        try {
            auto candidate = VerifyWindow(normalized, features, hint, {hint}, matched, rows, expired);
            if (!expired()) return candidate;
        } catch (const SearchInterrupted&) {}
        return {};
    }

    struct BeaconWindow {
        VisualMapHint hint;
        double scale;
        std::vector<uint32_t> rows;
    };

    // Index only row numbers. Avoid copying descriptors or retaining a mapped
    // read view. A missed beacon is harmless; ordinary retrieval still runs.
    void IndexBeacons(const std::vector<VisualMapHint>& anchors) {
        for (const auto& hint : anchors) {
            const auto& p = hint.mapCoordinate;
            const auto scale = Scene::MinimapScale(hint.sceneId);
            BeaconWindow window{hint, scale, {}};
            const double radius = kMinimapTerrainRadius * scale + 12.;
            for (auto tileId : tileGroups_.InScene(hint.sceneId)) {
                const auto& t = resources_->visualIndex.tiles[tileId];
                if (p.x < t.minX || p.x >= t.maxX || p.y < t.minY || p.y >= t.maxY) continue;
                resources_->VisitTileRows(tileId, [&](uint32_t row) {
                    if (!resources_->FeatureRowEnabled(row)) return;
                    const auto pt = resources_->map.imgKeypoints.at(row).pt;
                    const auto dx = pt.x - p.x, dy = pt.y - p.y;
                    if (dx*dx + dy*dy <= radius*radius) window.rows.push_back(row);
                });
            }
            auto& rows = window.rows;
            std::sort(rows.begin(), rows.end());
            rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
            if (rows.size() >= 8) beacons_.push_back(std::move(window));
        }
    }

    // Screen by spatially plausible descriptor pairs. Do not turn the marker
    // position into a match or a seed. Fit the shortlisted windows from scratch.
    std::optional<VisualLocalizationCandidate> CheckBeacons(const VisualLocalizationRequest& request,
        MatchedRows& matched, const std::function<bool()>& interrupted) const {
        const auto& q = request.minimapFeatures;
        const auto n = q.imgDescriptors.rows;
        if (beacons_.empty() || n < 6 || n > 192 || q.imgKeypoints.size() != n ||
            request.normalizedMinimap.size() != cv::Size(184,184) ||
            resources_->map.imgDescriptors.cols != 128) return {};
        constexpr int side = 12;
        std::array<std::vector<int>,side*side> cells;
        for (int j = 0; j < n; ++j) {
            const auto& pt = q.imgKeypoints[j].pt;
            // Insert each query point into all 16-pixel cells it can reach.
            for (int y = std::max(0,int(pt.y-9)/16); y <= std::min(side-1,int(pt.y+9)/16); ++y)
                for (int x = std::max(0,int(pt.x-9)/16); x <= std::min(side-1,int(pt.x+9)/16); ++x)
                    cells[y*side+x].push_back(j);
        }
        ScopedFeatureRows view(resources_->map, ScopedFeatureRows::Reader::Minimap);
        const auto map = view.Rows();
        std::vector<std::pair<int,size_t>> ranks;
        for (size_t i = 0; i < beacons_.size(); ++i) {
            if (interrupted && interrupted()) throw SearchInterrupted{};
            const auto& w = beacons_[i];
            std::array<bool,192> seen{};
            int count = 0;
            for (auto row : w.rows) {
                const auto& key = map.points[row];
                const double x = 92. + (key.pt.x - w.hint.mapCoordinate.x)/w.scale;
                const double y = 92. + (key.pt.y - w.hint.mapCoordinate.y)/w.scale;
                if (x < 0 || y < 0 || x >= 184 || y >= 184) continue;
                float descriptor[128];
                bool decoded = false;
                for (int j : cells[(int(y)/16)*side + int(x)/16]) {
                    if (seen[j]) continue;
                    const auto& kp = q.imgKeypoints[j];
                    const double dx = x - kp.pt.x, dy = y - kp.pt.y;
                    if (dx*dx + dy*dy > 81. || key.size < kp.size*w.scale*.75 || key.size > kp.size*w.scale*1.35) continue;
                    if (!decoded) { map.descriptors.CopyDescriptorRowTo(row,descriptor); decoded=true; }
                    if (cv::hal::normL2Sqr_(descriptor,q.imgDescriptors.ptr<float>(j),128) > .55f*.55f) continue;
                    ++count;
                    seen[j] = true;
                    break;
                }
            }
            if (count >= 3) ranks.emplace_back(-count,i);
        }
        std::sort(ranks.begin(), ranks.end());
        if (ranks.size() > 4 && -ranks[4].first*4 >= -ranks.front().first*3) return {};
        std::optional<VisualLocalizationCandidate> best;
        std::vector<uint32_t> rows;
        for (size_t i = 0; i < std::min<size_t>(4,ranks.size()); ++i) {
            if (interrupted && interrupted()) throw SearchInterrupted{};
            const auto& hint = beacons_[ranks[i].second].hint;
            const auto c = VerifyWindow(request.normalizedMinimap, q, hint, {}, matched, rows, interrupted);
            if (!c.SupportsTerrainWindow() || Distance(c.mapCenter,hint.mapCoordinate) > 14.) continue;
            if (best && (best->sceneId != c.sceneId || Distance(best->mapCenter,c.mapCenter) > 12.)) return {};
            best = c;
        }
        if (interrupted && interrupted()) throw SearchInterrupted{};
        return best;
    }

    std::optional<VisualLocalizationCandidate> CheckReadoutWindows(
        const VisualLocalizationRequest& request, MatchedRows& matched,
        const std::function<bool()>& interrupted) const {
        const auto& hints = request.ocrHints;
        if (!request.requireOcrHint || hints.size() < 2 || hints.size() > Scene::sceneIds.size() ||
            request.minimapFeatures.imgDescriptors.rows < 6) return {};
        // A partial list could hide a competing scene. Only the complete
        // single-readout set is eligible for this shortcut.
        size_t approved = 0;
        for (const int scene : Scene::sceneIds) {
            if (!Scene::IsRuntimeApproved(scene)) continue;
            ++approved;
            if (std::count_if(hints.begin(), hints.end(),
                    [&](const auto& h) { return h.sceneId == scene; }) != 1) return {};
        }
        if (approved != hints.size()) return {};

        std::optional<VisualLocalizationCandidate> best;
        std::vector<uint32_t> rows;
        for (const auto& hint : hints) {
            if (interrupted && interrupted()) throw SearchInterrupted{};
            auto candidate = VerifyWindow(request.normalizedMinimap, request.minimapFeatures,
                hint, hints, matched, rows, interrupted);
            if (!HasReacquisitionSupport(candidate.affineEstimated, candidate.inlierCount,
                    candidate.inlierRatio, candidate.coveredQuadrants)) continue;
            const double maxDistance = candidate.distributedTerrain ? 8. : 24.;
            if (best || !candidate.SupportsTerrainWindow() || Distance(candidate.mapCenter, hint.mapCoordinate) > maxDistance)
                return {}; // Ambiguous or weak. Compare the whole page instead.
            candidate.ocrHintMatched = true;
            best = candidate;
        }
        if (interrupted && interrupted()) throw SearchInterrupted{};
        return best;
    }

    VisualLocalizationResult LocateOnce(const VisualLocalizationRequest& request,
        const std::function<bool()>& interrupted, bool fullShardRecovery,
        CoarseSearchCoverage* coverage = nullptr, SearchProgress* progress = nullptr) const {
        VisualLocalizationResult result;
        result.sessionId = request.sessionId;
        result.uiGeneration = request.uiGeneration;
        result.frameId = request.frameId;
        result.requestId = request.requestId;
        result.hintVersion = request.hintVersion;
        const auto totalStart = std::chrono::steady_clock::now();
        if (request.minimapFeatures.imgDescriptors.empty() ||
            request.minimapFeatures.imgDescriptors.type() != CV_32FC1 ||
            request.minimapFeatures.imgDescriptors.cols != static_cast<int>(MapVisualIndex::DescriptorColumns)) {
            result.totalMilliseconds = ElapsedMilliseconds(totalStart);
            return result;
        }

        MatchedRows matched;
        matched.scratch.streamSmallQueries = true;
        if (progress && request.requireOcrHint) progress->verificationStart = totalStart;
        auto nearby = CheckReadoutWindows(request, matched, interrupted);
        const bool readout = nearby.has_value();
        // When there are many landmarks the ordinary visual index is usually
        // cheaper. Reserve the beacon sweep for a miss on those images.
        const bool tryBeacons = !request.requireOcrHint && request.ocrHints.empty();
        const bool sparse = request.minimapFeatures.imgDescriptors.rows < 64;
        if (tryBeacons && fullShardRecovery && sparse)
            nearby = CheckBeacons(request, matched, interrupted);
        if (nearby) {
            result.usedReadoutWindow = readout;
            result.quality = nearby->quality;
            result.candidates.push_back(*nearby);
            result.bestMutualMatchCount = nearby->mutualMatchCount;
            result.bestInlierCount = nearby->inlierCount;
            result.bestObservedScale = nearby->scale;
            result.bestAffineEstimated = result.bestScaleWithinExpectedRange = true;
            result.totalMilliseconds = result.verificationMilliseconds = ElapsedMilliseconds(totalStart);
            Diagnostics::Record(readout ? "visual-readout-window" : "visual-beacon-window", "request=" + std::to_string(request.requestId) +
                " scene=" + std::to_string(nearby->sceneId) + " inliers=" + std::to_string(nearby->inlierCount) +
                " ms=" + std::to_string(result.totalMilliseconds));
            return result;
        }
        const double windowMilliseconds = request.requireOcrHint ? ElapsedMilliseconds(totalStart) : 0.0;
        const auto coarseStart = std::chrono::steady_clock::now();
        const auto rankedCandidates = RetrieveTiles(request.minimapFeatures.imgDescriptors,
            request.requireOcrHint ? &request.ocrHints : nullptr);
        std::vector<uint32_t> rankedRegions;
        rankedRegions.reserve(rankedCandidates.size());
        for (const auto& value : rankedCandidates) rankedRegions.push_back(value.first);
        std::vector<std::pair<uint32_t, double>> coarseCandidates;
        if (coverage) {
            const auto page = coverage->BeginPage(resources_->visualIndex.tiles.size(), rankedRegions, kMaximumCoarseCandidates);
            fullShardRecovery = page.startsNewCycle;
            for (const auto rank : page.ranks) coarseCandidates.push_back(rankedCandidates[rank]);
            if (progress && !page.ranks.empty()) progress->offset = page.ranks.front();
        }
        else {
            const auto count = std::min(kMaximumCoarseCandidates, rankedCandidates.size());
            coarseCandidates.assign(rankedCandidates.begin(), rankedCandidates.begin() + count);
        }
        if (progress) {
            progress->total = rankedCandidates.size(); progress->next = progress->offset;
            progress->rankedRegions = rankedRegions;
        }
        result.coarseCandidateCount = coarseCandidates.size();
        if (!coarseCandidates.empty()) result.bestRetrievalScore = coarseCandidates.front().second;
        result.coarseMilliseconds = ElapsedMilliseconds(coarseStart);

        const auto verificationStart = std::chrono::steady_clock::now();
        if (progress) {
            progress->coarseMilliseconds = result.coarseMilliseconds;
            progress->windowMilliseconds = windowMilliseconds;
            progress->verificationStart = verificationStart;
        }
        std::vector<VisualLocalizationCandidate> candidates;
        candidates.reserve(coarseCandidates.size());
        const auto recordVerification = [&](const VisualLocalizationCandidate& candidate) {
            if (candidate.mutualMatchCount < result.bestMutualMatchCount ||
                (candidate.mutualMatchCount == result.bestMutualMatchCount &&
                    candidate.inlierCount < result.bestInlierCount)) return;
            result.bestMutualMatchCount = candidate.mutualMatchCount;
            result.bestInlierCount = candidate.inlierCount;
            result.bestObservedScale = candidate.scale;
            result.bestAffineEstimated = candidate.affineEstimated;
            result.bestScaleWithinExpectedRange = candidate.scaleWithinExpectedRange;
        };
        for (const auto& [tileIndex, score] : coarseCandidates) {
            if (interrupted && interrupted()) throw SearchInterrupted{};
            const auto& tile = resources_->visualIndex.tiles[tileIndex];
            std::vector<std::uint32_t> rows;
            const int resultSceneId = tileIndex < resources_->baseVisualTileCount ? 1 : tile.sceneId;
            tileGroups_.Copies(tileIndex, [&](std::uint32_t compatibleIndex) {
                resources_->AppendTileRows(compatibleIndex, rows);
            });
            std::sort(rows.begin(), rows.end());
            rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
            // Unattributed legacy atlas rows retain the historical World fallback.
            // Its tiles were historically partitioned by nearest scene origin to
            // improve retrieval, which puts Black Shores near Tethys internally.
            // Normalize this legacy identity for grouping and matching too;
            // Hash-bound replacement metadata retires identified non-World duplicates.
            if (request.requireOcrHint && !TileMatchesHint(tile, resultSceneId, request.ocrHints)) {
                continue;
            }
            VisualLocalizationCandidate candidate = VerifyRows(rows, request.minimapFeatures,
                request.normalizedMinimap.size(), resultSceneId, score, request.ocrHints, interrupted, matched);
            if (rows.size() >= 4 && request.minimapFeatures.imgDescriptors.rows >= 4)
                RefineIfWeak(candidate, request.normalizedMinimap, request.minimapFeatures, resultSceneId,
                    Scene::MinimapScale(resultSceneId), matched, interrupted);
            if (coverage) coverage->RecordVerified(tileIndex,
                candidate.quality != VisualLocalizationQuality::Rejected &&
                HasReacquisitionSupport(candidate.affineEstimated, candidate.inlierCount,
                    candidate.inlierRatio, candidate.coveredQuadrants));
            if (progress) {
                ++progress->verified;
                if (coverage) progress->next = coverage->NextRank(rankedRegions);
            }
            recordVerification(candidate);
            const bool fixedScaleTranslation = candidate.quality == VisualLocalizationQuality::Marginal &&
                !candidate.affineEstimated && candidate.inlierCount >= kMinimumTranslationVotes &&
                candidate.coveredQuadrants >= 2;
            // A candidate without an affine fit is a fixed-scale translation
            // vote.  Do not let its raw inlier count bypass the independent
            // terrain-support requirement: four (or more) descriptors from
            // one translucent HUD corner can otherwise survive here and be
            // confirmed by the next identical frame as a false location.
            const bool geometricCandidate = candidate.affineEstimated && candidate.inlierCount >= 4;
            if (geometricCandidate || fixedScaleTranslation) candidates.push_back(candidate);
        }

        // Public map additions can contain visual details that were absent from
        // the historical base map used to train the retrieval vocabulary.  In
        // that case the coarse search may not rank the correct scene tile high
        // enough to reach verification at all.  When it found no geometric
        // candidate, make one bounded exact pass over optional scene features.
        // This remains image-only: it does not use the game's coordinate text.
        bool hasSupportedGeometricCandidate = std::any_of(candidates.begin(), candidates.end(),
            [](const auto& candidate) {
                return candidate.quality != VisualLocalizationQuality::Rejected &&
                    HasReacquisitionSupport(candidate.affineEstimated, candidate.inlierCount,
                        candidate.inlierRatio, candidate.coveredQuadrants);
            });
        if (tryBeacons && !sparse && fullShardRecovery && !hasSupportedGeometricCandidate) {
            if (auto anchor = CheckBeacons(request, matched, interrupted)) {
                candidates.push_back(*anchor);
                recordVerification(*anchor);
                hasSupportedGeometricCandidate = true;
                Diagnostics::Record("visual-beacon-window", "request=" + std::to_string(request.requestId) +
                    " scene=" + std::to_string(anchor->sceneId) + " inliers=" + std::to_string(anchor->inlierCount) +
                    " ms=" + std::to_string(ElapsedMilliseconds(totalStart)));
            }
        }
        // A two-quadrant affine candidate can already be revalidated nearby.
        // Scanning every full shard again cannot supply an independent frame;
        // it only delays publication and repeats the same observations.
        if (fullShardRecovery && !hasSupportedGeometricCandidate && !resources_->kuroVisualShards.empty()) {
            RecoveryRowSet membership(resources_->map.imgKeypoints.size());
            std::vector<std::uint32_t> sceneRows;
            for (const auto& shard : resources_->kuroVisualShards) {
                if (interrupted && interrupted()) throw SearchInterrupted{};
                if (!Scene::IsRuntimeApproved(shard.sceneId) || shard.tileCount == 0 ||
                    shard.firstTile > resources_->visualIndex.tiles.size() ||
                    shard.tileCount > resources_->visualIndex.tiles.size() - shard.firstTile) continue;
                for (std::uint32_t tileIndex = shard.firstTile;
                    tileIndex < shard.firstTile + shard.tileCount; ++tileIndex) {
                    const auto& tile = resources_->visualIndex.tiles[tileIndex];
                    if (request.requireOcrHint && !TileMatchesHint(tile, shard.sceneId, request.ocrHints)) {
                        continue;
                    }
                    if ((tileIndex - shard.firstTile) % 32 == 0 && interrupted && interrupted())
                        throw SearchInterrupted{};
                    resources_->VisitTileRows(tileIndex, [&](uint32_t row) { membership.Add(row); });
                }
                membership.Take(sceneRows);
                if (sceneRows.size() < 4) continue;
                // VerifyRows skips fewer than four observations. Only a shard
                // fallback can use the remaining three for translation votes.
                if (request.minimapFeatures.imgDescriptors.rows == kMinimumTranslationVotes)
                    MatchRows(sceneRows, request.minimapFeatures, interrupted, matched, true);
                VisualLocalizationCandidate candidate = VerifyRows(sceneRows, request.minimapFeatures,
                    request.normalizedMinimap.size(), shard.sceneId, 0.0, request.ocrHints, interrupted, matched, 0.0, true);
                recordVerification(candidate);
                // VerifyRows already fitted these observations. A Strong fit
                // outranks every translation-only vote, so do not repeat the
                // full descriptor search merely to generate weaker copies.
                // Other shards still undergo geometry checks for ambiguity.
                const auto translations = candidate.quality == VisualLocalizationQuality::Strong
                    ? std::vector<VisualLocalizationCandidate>{}
                    : VerifyTranslationRows(matched, request.minimapFeatures,
                        request.normalizedMinimap.size(), shard.sceneId, 0.0);
                for (auto translation : translations) {
                    recordVerification(translation);
                    // Three descriptors from one corner of a translucent HUD
                    // can repeatedly vote for the same unrelated map point.
                    // A translation-only candidate has no fitted geometry to
                    // reject that coincidence, so require independent terrain
                    // support on both sides of the minimap before it can enter
                    // the publication/nearby-validation path.
                    if (translation.coveredQuadrants >= 2) candidates.push_back(std::move(translation));
                }
                // A newly added public-map area can have fewer retained SURF
                // features than the legacy map.  Four mutually consistent
                // matches are useful only in this bounded fallback, and only
                // when their geometry is exceptionally tight.  Mark it as
                // marginal so callers still require a second frame before
                // treating it as a fully confirmed position.
                const bool lowDensityButStable = candidate.inlierCount >= 4 &&
                    candidate.inlierRatio >= 0.25 && candidate.coveredQuadrants >= 2 &&
                    candidate.medianReprojectionError <= 1.0;
                if (lowDensityButStable && candidate.quality == VisualLocalizationQuality::Rejected)
                    candidate.quality = VisualLocalizationQuality::Marginal;
                const bool fixedScaleTranslation = candidate.quality == VisualLocalizationQuality::Marginal &&
                    !candidate.affineEstimated && candidate.inlierCount >= kMinimumTranslationVotes &&
                    candidate.coveredQuadrants >= 2;
                const bool geometricCandidate = candidate.affineEstimated && candidate.inlierCount >= 4;
                if (geometricCandidate || fixedScaleTranslation) candidates.push_back(std::move(candidate));
            }
        }
        std::sort(candidates.begin(), candidates.end(), BetterCandidate);

        std::vector<VisualLocalizationCandidate> distinct;
        distinct.reserve(candidates.size());
        for (const auto& candidate : candidates) {
            const auto duplicate = std::find_if(distinct.begin(), distinct.end(), [&](const auto& accepted) {
                return accepted.sceneId == candidate.sceneId &&
                    Distance(accepted.mapCenter, candidate.mapCenter) <= kDuplicateCenterDistance;
            });
            if (duplicate == distinct.end()) distinct.push_back(candidate);
        }
        std::sort(distinct.begin(), distinct.end(), BetterCandidate);
        if (distinct.size() > kMaximumCoarseCandidates) distinct.resize(kMaximumCoarseCandidates);
        // A precise translation can be a repeated corner. Give runners-up
        // the same local fit before App revalidates the winner on a new frame.
        const auto supported = [](const VisualLocalizationCandidate& c) {
            return c.quality != VisualLocalizationQuality::Rejected &&
                HasReacquisitionSupport(c.affineEstimated, c.inlierCount, c.inlierRatio, c.coveredQuadrants);
        };
        if (!distinct.empty() && !supported(distinct.front())) {
            std::vector<uint32_t> rows;
            for (size_t i = 0; i < std::min<size_t>(3,distinct.size()); ++i) {
                auto& c = distinct[i];
                if (supported(c)) continue;
                if (interrupted && interrupted()) throw SearchInterrupted{};
                const VisualMapHint hint{c.sceneId,c.mapCenter};
                auto fit = VerifyWindow(request.normalizedMinimap,request.minimapFeatures,
                    hint,request.ocrHints,matched,rows,interrupted);
                if (supported(fit) && Distance(fit.mapCenter,c.mapCenter) <= kDuplicateCenterDistance) {
                    fit.retrievalScore = c.retrievalScore;
                    c = fit;
                }
            }
            std::sort(distinct.begin(), distinct.end(), [&](const auto& a, const auto& b) {
                if (supported(a) != supported(b)) return supported(a);
                return BetterCandidate(a,b);
            });
        }

        if (!distinct.empty()) {
            result.quality = distinct.front().quality;
            // Tile overlap admits a broad search. After local refinement a weak
            // vote far from every projected readout cannot justify rechecking
            // that same landmark. Keep the candidate for diagnostics.
            if (request.requireOcrHint && !supported(distinct.front()) &&
                !MatchesProjectedReadout(distinct.front(), request.ocrHints))
                result.quality = VisualLocalizationQuality::Rejected;
            const bool fixedScaleRunnerUpIsClearlyLessPrecise = distinct.size() > 1 &&
                !distinct.front().affineEstimated && !distinct[1].affineEstimated &&
                distinct[1].medianReprojectionError > distinct.front().medianReprojectionError * 1.5;
            if (distinct.size() > 1 && distinct.front().inlierCount > 0 &&
                (distinct.front().sceneId != distinct[1].sceneId ||
                    Distance(distinct.front().mapCenter, distinct[1].mapCenter) > kDuplicateCenterDistance) &&
                distinct[1].inlierCount * 5 >= distinct.front().inlierCount * 4 &&
                !fixedScaleRunnerUpIsClearlyLessPrecise) {
                result.ambiguous = true;
                result.quality = VisualLocalizationQuality::Rejected;
            }
        }
        result.candidates = std::move(distinct);
        result.verificationMilliseconds = windowMilliseconds + ElapsedMilliseconds(verificationStart);
        if (progress) progress->verificationStart = {};
        result.totalMilliseconds = ElapsedMilliseconds(totalStart);
        return result;
    }

    bool Track(const cv::Mat& minimap, const ImageFeatureData& minimapFeatures,
        int sceneId, const Coordinate& previousCenter, VisualLocalizationCandidate& output,
        double searchRadius = 0.0, const std::function<bool()>& interrupted = {},
        double fixedTerrainScale = 0.0) const {
        const double expectedScale = Scene::MinimapScale(sceneId);
        if (fixedTerrainScale == 0.0) fixedTerrainScale = expectedScale;
        if (searchRadius <= 0.0 && (!std::isfinite(fixedTerrainScale) ||
            fixedTerrainScale < expectedScale * (1.0 - kMaximumScaleDeviation) ||
            fixedTerrainScale > expectedScale * (1.0 + kMaximumScaleDeviation))) return false;
        std::vector<std::uint32_t> rows;
        for (const auto tileIndex : tileGroups_.InScene(sceneId)) {
            const auto& tile = resources_->visualIndex.tiles[tileIndex];
            const double nearestX = std::clamp(previousCenter.x, static_cast<double>(tile.minX), static_cast<double>(tile.maxX));
            const double nearestY = std::clamp(previousCenter.y, static_cast<double>(tile.minY), static_cast<double>(tile.maxY));
            const bool overlapsPreviousTile = previousCenter.x >= tile.minX && previousCenter.x < tile.maxX &&
                previousCenter.y >= tile.minY && previousCenter.y < tile.maxY;
            if (!overlapsPreviousTile && (searchRadius <= 0.0 ||
                std::hypot(previousCenter.x - nearestX, previousCenter.y - nearestY) > searchRadius)) continue;
            resources_->AppendTileRows(tileIndex, rows);
        }
        std::sort(rows.begin(), rows.end());
        rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
        if (rows.empty()) return false;
        MatchedRows matched;
        output = VerifyRows(rows, minimapFeatures, minimap.size(), sceneId, 0.0, {}, interrupted,
            matched, searchRadius <= 0.0 ? fixedTerrainScale : 0.0);
        RefineIfWeak(output, minimap, minimapFeatures, sceneId, fixedTerrainScale, matched, interrupted);
        const bool acceptedGeometry = output.inlierCount >= 6 && output.inlierRatio >= 0.20 &&
            output.medianReprojectionError <= 4.0 && output.coveredQuadrants >= 2;
        const bool acceptedTranslation = output.quality == VisualLocalizationQuality::Marginal &&
            !output.affineEstimated && output.inlierCount >= kMinimumTranslationVotes &&
            output.coveredQuadrants >= 2 &&
            output.medianReprojectionError <= kTranslationVoteRadius;
        return (acceptedGeometry || acceptedTranslation) &&
            Distance(output.mapCenter, previousCenter) <= (searchRadius > 0.0 ? searchRadius : 30.0);
    }

private:
    std::vector<std::pair<std::uint32_t, double>> RetrieveTiles(const cv::Mat& descriptors,
        const std::vector<VisualMapHint>* hints = nullptr) const {
        // Scoring the query against the index is shared with the full-screen map's cold-start
        // hint (VisualIndexRetrieval). Only the grouping below is this path's own policy.
        std::vector<double> scores;
#ifdef IMAO_VISUAL_REGRESSION
        const auto scoring = std::chrono::steady_clock::now();
#endif
        const bool scored = VisualIndexRetrieval::ScoreTilesWithLookup(*resources_,
            [&](const cv::Mat& query, cv::Mat& ids, cv::Mat& distances, int checks) {
                vocabularyIndex_.Search(query, ids, distances, 0, query.rows, 1, checks);
            }, descriptors, scores);
#ifdef IMAO_VISUAL_REGRESSION
        replayScoringMs += ElapsedMilliseconds(scoring);
        const auto grouping = std::chrono::steady_clock::now();
#endif
        if (!scored) return {};
        auto ranked = tileGroups_.Rank(scores, [&](std::uint32_t tileIndex) {
            if (!hints) return true;
            const auto& tile = resources_->visualIndex.tiles[tileIndex];
            return TileMatchesHint(tile, tileIndex < resources_->baseVisualTileCount ? 1 : tile.sceneId, *hints);
        });
#ifdef IMAO_VISUAL_REGRESSION
        replayGroupingMs += ElapsedMilliseconds(grouping);
#endif
        return ranked;
    }

    void MatchRows(std::span<const uint32_t> rows, const ImageFeatureData& query,
        const std::function<bool()>& interrupted, MatchedRows& matches, bool shard = false) const {
        static const bool profile = [] { char value[8]{}; size_t length = 0;
            return getenv_s(&length, value, sizeof(value), "IMAO_PROFILE_MATCHING") == 0 && value[0] == '1'; }();
        const auto start = std::chrono::steady_clock::now();
        matches.subset.reset();
        matches.forward.clear();
        std::vector<std::uint32_t> enabledRows;
        // Only skip the filter for a sorted shard whose
        // first ID is already beyond the legacy exclusion table.
        if (!resources_->excludedBaseRows.empty() &&
            !(shard && !rows.empty() && rows.front() >= resources_->excludedBaseRows.size())) {
            enabledRows.reserve(rows.size());
            for (const auto row : rows) if (resources_->FeatureRowEnabled(row)) enabledRows.push_back(row);
            rows = enabledRows;
        }
        // Full-region fallbacks never refine against a materialized subset.
        // Large scans would evict hot tracking entries and often cannot fit
        // the cache at all. Keep only their exact row order for geometry.
        matches.selected.clear();
        constexpr size_t largeShardRows = 32768; // 4 MiB even before keypoints and cache keys.
        if (shard && rows.size() >= largeShardRows) {
            // When scoped mapping is enabled, release pages of the preceding
            // shard before touching another one. No subset borrows this view.
            matches.batch.emplace(resources_->map, ScopedFeatureRows::Reader::Minimap);
            matches.selected = UniqueFeatureRows(matches.batch->Rows(), rows, interrupted);
        } else {
            matches.subset = rowCache_.Get(rows, interrupted, matches.batch);
        }
        const auto prepared = std::chrono::steady_clock::now();
        // Translation votes have a stricter ratio AND distance cutoff. A row
        // failing the looser test cannot enter either forward path. Its reverse
        // votes are still counted, including ties and cross-batch competitors.
        static_assert(kTranslationVoteRatioThreshold <= kDescriptorRatioThreshold &&
            kTranslationVoteDistanceThreshold <= kDescriptorDistanceThreshold);
#ifdef IMAO_VISUAL_REGRESSION
        auto* reuse = LayerMatchReuse::current;
        replayMinimapPairs += std::uint64_t(matches.Count()) * query.imgDescriptors.rows;
        if (reuse) reuse->Begin(resources_->map, query, rows, matches.Count());
#endif
        const auto record = [&](int row, int first, int second, const float* values) {
#ifdef IMAO_VISUAL_REGRESSION
            if (reuse) reuse->Add(row, values);
#endif
            if (second < 0 || values[first] >= kDescriptorRatioThreshold * values[second] ||
                values[first] > kDescriptorDistanceThreshold) return;
            matches.forward.push_back({cv::DMatch(row, first, values[first]),
                cv::DMatch(row, second, values[second])});
        };
        if (matches.subset) VisitExactNeighbors(*matches.subset, query.imgDescriptors, matches.scratch, record, interrupted);
        else VisitRecoveryNeighbors(matches.batch->Rows().descriptors, matches.selected,
            query.imgDescriptors, matches.scratch, record, interrupted);
        if (profile) std::cerr << "matching-profile rows=" << rows.size() << " query=" << query.imgDescriptors.rows
            << " prepareMs=" << std::chrono::duration<double, std::milli>(prepared - start).count()
            << " matchMs=" << ElapsedMilliseconds(prepared) << '\n';
    }

    std::vector<VisualLocalizationCandidate> VerifyTranslationRows(
        const MatchedRows& matched, const ImageFeatureData& minimapFeatures,
        const cv::Size minimapSize, int sceneId, double retrievalScore) const {
        if (minimapFeatures.imgDescriptors.rows < kMinimumTranslationVotes ||
            matched.Count() < kMinimumTranslationVotes) return {};
        const auto& forward = matched.forward;
        std::vector<TranslationVote> votes;
        votes.reserve(forward.size());
        for (const auto& pair : forward) {
            if (pair[0].distance >= kTranslationVoteRatioThreshold * pair[1].distance ||
                pair[0].distance >= kTranslationVoteDistanceThreshold) continue;
            const auto& mapPoint = matched.Point(pair[0].queryIdx);
            const auto& minimapPoint = minimapFeatures.imgKeypoints[static_cast<std::size_t>(pair[0].trainIdx)].pt;
            votes.push_back({
                { mapPoint.x - Scene::MinimapScale(sceneId) * (minimapPoint.x - minimapSize.width / 2.0),
                    mapPoint.y - Scene::MinimapScale(sceneId) * (minimapPoint.y - minimapSize.height / 2.0) },
                minimapPoint, pair[0].distance });
        }
        return BuildTranslationVoteCandidates(std::move(votes), minimapSize, sceneId,
            retrievalScore, 0);
    }

    VisualLocalizationCandidate VerifyRows(std::span<const std::uint32_t> featureRows,
        const ImageFeatureData& minimapFeatures, const cv::Size minimapSize, int sceneId,
        double retrievalScore, const std::vector<VisualMapHint>& hints,
        const std::function<bool()>& interrupted, MatchedRows& matched,
        double fixedTerrainScale = 0.0, bool shard = false) const {
        VisualLocalizationCandidate candidate;
        candidate.sceneId = sceneId;
        candidate.retrievalScore = retrievalScore;
        if (featureRows.size() < 4 || minimapFeatures.imgDescriptors.rows < 4) return candidate;
        MatchRows(featureRows, minimapFeatures, interrupted, matched, shard);
        if (matched.Count() < 4) return {};
        const auto& forward = matched.forward;
        const auto& reverse = matched.scratch.reverseRows;
        std::vector<cv::DMatch> matches;
        std::vector<TranslationVote> translationVotes;
        const double translationScale = fixedTerrainScale > 0.0 ? fixedTerrainScale : Scene::MinimapScale(sceneId);
        translationVotes.reserve(forward.size());
        for (const auto& pair : forward) {
            if (pair[0].distance < kTranslationVoteRatioThreshold * pair[1].distance &&
                pair[0].distance < kTranslationVoteDistanceThreshold) {
                const auto& mapPoint = matched.Point(pair[0].queryIdx);
                const auto& minimapPoint = minimapFeatures.imgKeypoints[static_cast<std::size_t>(pair[0].trainIdx)].pt;
                translationVotes.push_back({
                    { mapPoint.x - translationScale * (minimapPoint.x - minimapSize.width / 2.0),
                        mapPoint.y - translationScale * (minimapPoint.y - minimapSize.height / 2.0) },
                    minimapPoint, pair[0].distance });
            }
            const auto minimapRow = pair[0].trainIdx;
            if (minimapRow < 0 || minimapRow >= reverse.size() || reverse[minimapRow] != pair[0].queryIdx) continue;
            matches.push_back(pair[0]);
        }
        candidate.mutualMatchCount = static_cast<int>(matches.size());
        const auto translationCandidate = BuildTranslationVoteCandidate(translationVotes, minimapSize,
            sceneId, retrievalScore, candidate.mutualMatchCount, translationScale);
        if (matches.size() < 4) return translationCandidate.inlierCount >= kMinimumTranslationVotes
            ? translationCandidate : candidate;

        std::vector<cv::Point2f> minimapPoints;
        std::vector<cv::Point2f> mapPoints;
        minimapPoints.reserve(matches.size());
        mapPoints.reserve(matches.size());
        for (const auto& match : matches) {
            minimapPoints.push_back(minimapFeatures.imgKeypoints[match.trainIdx].pt);
            mapPoints.push_back(matched.Point(match.queryIdx));
        }
        cv::Mat inlierMask;
        cv::Mat transform = cv::estimateAffinePartial2D(minimapPoints, mapPoints, inlierMask,
            cv::RANSAC, 3.0, 2000, 0.99, 10);
        if (transform.empty() || transform.rows != 2 || transform.cols != 3) return translationCandidate.inlierCount >= kMinimumTranslationVotes
            ? translationCandidate : candidate;
        candidate.affineEstimated = true;

        const double a = transform.at<double>(0, 0);
        const double b = transform.at<double>(1, 0);
        const double scale = std::hypot(a, b);
        candidate.scale = scale;
        candidate.rotationDegrees = std::atan2(b, a) * 180.0 / CV_PI;
        if (!std::isfinite(scale) || scale < Scene::MinimapScale(sceneId) * (1.0 - kMaximumScaleDeviation) ||
            scale > Scene::MinimapScale(sceneId) * (1.0 + kMaximumScaleDeviation)) return translationCandidate.inlierCount >= kMinimumTranslationVotes
            ? translationCandidate : candidate;
        candidate.scaleWithinExpectedRange = true;

        if (fixedTerrainScale > 0.0) {
            // Keep similarity fitting for descriptor consensus and global /
            // recovery diagnostics. During gameplay, changing terrain support
            // must not turn camera-cone changes into fictitious map zoom or
            // rotation, which also displaces the extrapolated player center.
            const auto tracking = FitMinimapTrackingTranslation(minimapPoints, mapPoints,
                minimapSize, inlierMask, fixedTerrainScale);
            if (!tracking.empty()) {
                transform = tracking;
                candidate.scale = fixedTerrainScale;
                candidate.rotationDegrees = 0.0;
            }
            else {
                // The fixed scale is a tracking-stability rule, not a correctness rule. When it
                // cannot explain these matches at all, the similarity fit above already has to
                // hold support to have reached this point - measured inside a layered map: the
                // fixed fit found no consensus while the similarity fit kept 20 inliers at a
                // scale 1.9% off the expected one. Throwing that away and dropping to a
                // three-vote translation is what made a cold start inside a cave unpublishable:
                // reacquisition requires affine support, and every candidate came back
                // translation-only. North-up is still enforced, because the minimap is north-up
                // by construction.
                candidate.rotationDegrees = 0.0;
            }
        }

        const cv::Point2d center(minimapSize.width / 2.0, minimapSize.height / 2.0);
        candidate.mapCenter.x = transform.at<double>(0, 0) * center.x +
            transform.at<double>(0, 1) * center.y + transform.at<double>(0, 2);
        candidate.mapCenter.y = transform.at<double>(1, 0) * center.x +
            transform.at<double>(1, 1) * center.y + transform.at<double>(1, 2);

        std::vector<double> errors;
        std::array<bool, 4> quadrants{};
        for (int index = 0; index < inlierMask.rows; ++index) {
            if (inlierMask.at<std::uint8_t>(index) == 0) continue;
            ++candidate.inlierCount;
            const auto& source = minimapPoints[index];
            const auto& expected = mapPoints[index];
            const double projectedX = transform.at<double>(0, 0) * source.x +
                transform.at<double>(0, 1) * source.y + transform.at<double>(0, 2);
            const double projectedY = transform.at<double>(1, 0) * source.x +
                transform.at<double>(1, 1) * source.y + transform.at<double>(1, 2);
            errors.push_back(std::hypot(projectedX - expected.x, projectedY - expected.y));
            const int quadrant = (source.x >= center.x ? 1 : 0) + (source.y >= center.y ? 2 : 0);
            quadrants[quadrant] = true;
        }
        if (errors.empty()) return translationCandidate.inlierCount >= kMinimumTranslationVotes
            ? translationCandidate : candidate;
        std::sort(errors.begin(), errors.end());
        candidate.medianReprojectionError = errors[errors.size() / 2];
        candidate.inlierRatio = static_cast<double>(candidate.inlierCount) / matches.size();
        candidate.coveredQuadrants = static_cast<int>(std::count(quadrants.begin(), quadrants.end(), true));
        if ((candidate.inlierCount < 8 || candidate.coveredQuadrants == 2) &&
            candidate.inlierCount >= 6 && candidate.coveredQuadrants >= 2 &&
            candidate.inlierRatio >= .65 && candidate.medianReprojectionError <= 1.2) {
            candidate.distributedTerrain = HasDistributedTerrain(minimapPoints, mapPoints, inlierMask,
                center, { candidate.mapCenter.x, candidate.mapCenter.y }, translationScale);
        }
        if (candidate.inlierCount >= 12 && candidate.inlierRatio >= 0.35 &&
            candidate.medianReprojectionError <= 3.0 && candidate.coveredQuadrants >= 3) {
            candidate.quality = VisualLocalizationQuality::Strong;
        }
        else if (candidate.distributedTerrain || (candidate.inlierCount >= 8 && candidate.inlierRatio >= 0.25 &&
            candidate.medianReprojectionError <= 4.5 && candidate.coveredQuadrants >= 2)) {
            candidate.quality = VisualLocalizationQuality::Marginal;
        }
        if (candidate.quality == VisualLocalizationQuality::Rejected &&
            translationCandidate.inlierCount >= kMinimumTranslationVotes) return translationCandidate;
        candidate.ocrHintMatched = MatchesProjectedReadout(candidate, hints);
        return candidate;
    }

    std::shared_ptr<const RuntimeFeatureResources> resources_;
    MinimapTileGroups tileGroups_;
    std::vector<BeaconWindow> beacons_;
    FeatureRowCache rowCache_;
    ViewportFlann::WordIndex vocabularyIndex_;
};

class VisualRuntime {
public:
    bool Initialize(std::shared_ptr<const RuntimeFeatureResources> resources, std::string& error,
        const std::vector<VisualMapHint>& beacons) {
        std::scoped_lock lock(mutex_);
        if (ready_) return true;
        if (!resources || !resources->visualIndexReady) {
            error = "runtime visual index is unavailable";
            return false;
        }
        try {
            resources_ = std::move(resources);
            engine_ = std::make_shared<VisualLocalizationEngine>(resources_, beacons);
            worker_ = std::jthread([this](std::stop_token token) { Worker(token); });
            ThreadPriority::MakeBackground(worker_);
            ready_ = true;
            error.clear();
            return true;
        }
        catch (const std::exception& exception) {
            resources_.reset();
            engine_.reset();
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
            ++recoveryEpoch_;
            if (worker_.joinable()) worker_.request_stop();
            worker = std::move(worker_);
            condition_.notify_all();
        }
        if (worker.joinable()) worker.join();
        std::scoped_lock lock(mutex_);
        request_.reset();
        result_.reset();
        engine_.reset();
        resources_.reset();
        ready_ = false;
    }

    bool Ready() const {
        std::scoped_lock lock(mutex_);
        return ready_;
    }

    bool Submit(VisualLocalizationRequest request) {
        // Unbounded requests have one identity even if a producer advances its
        // OCR revision without producing a usable search prior.
        request.NormalizeHints();
        std::scoped_lock lock(mutex_);
        if (!ready_) return false;
        ++epoch_;
        result_.reset();
        submittedAt_ = ThreadWorkTiming::Clock::now();
        request_ = std::move(request);
        condition_.notify_one();
        return true;
    }

    void CancelPending() {
        std::scoped_lock lock(mutex_);
        ++epoch_;
        ++recoveryEpoch_;
        request_.reset(); result_.reset();
    }

    bool Take(VisualLocalizationResult& result) {
        std::scoped_lock lock(mutex_);
        if (!result_) return false;
        result = std::move(*result_);
        result_.reset();
        return true;
    }

    std::shared_ptr<const VisualLocalizationEngine> ActiveEngine() const {
        std::scoped_lock lock(mutex_);
        return ready_ ? engine_ : nullptr;
    }

    std::shared_ptr<const VisualLocalizationEngine> TrackingEngine(
        const std::shared_ptr<const RuntimeFeatureResources>& resources) const {
        {
            std::scoped_lock lock(mutex_);
            if (ready_ && resources_ == resources) return engine_;
        }
        // A standalone caller or a new snapshot must never reuse another
        // generation's row numbers. No runtime lock during construction.
        return std::make_shared<VisualLocalizationEngine>(resources);
    }

    bool Track(const cv::Mat& minimap, const ImageFeatureData& features, int sceneId,
        const Coordinate& previous, VisualLocalizationCandidate& result, double searchRadius = 0.0,
        double fixedTerrainScale = 0.0) {
        std::scoped_lock lock(mutex_);
        if (!ready_ || !engine_) return false;
        return engine_->Track(minimap, features, sceneId, previous, result, searchRadius,
            {}, fixedTerrainScale);
    }

private:
    void Worker(std::stop_token token) {
        const Diagnostics::ThreadRole threadRole(L"IMao.visual");
        FrameStorage::Scope workerOrigin(FrameStorage::Origin::MinimapMatch);
        for (;;) {
            VisualLocalizationRequest request;
            VisualLocalizationEngine* engine = nullptr;
            uint64_t epoch = 0;
            ThreadWorkTiming::Clock::time_point submittedAt;
            {
                std::unique_lock lock(mutex_);
                condition_.wait(lock, [&] { return token.stop_requested() || request_.has_value(); });
                if (token.stop_requested()) return;
                request = std::move(*request_);
                submittedAt = submittedAt_;
                request_.reset();
                engine = engine_.get();
                epoch = epoch_.load();
            }

            const auto workerStart = ThreadWorkTiming::Read();
            // A bad or partially updated capture must only reject this request.
            // Letting an exception escape a std::jthread invokes std::terminate
            // and closes the whole WinUI application.
            ReproCapture::Scope reproVisual({{"captureRun", request.sessionId}, {"frameId", request.frameId},
                {"requestId", request.requestId}, {"stage", "global-visual-worker"}});
            if (!request.normalizedMinimap.empty()) ReproCapture::Image("global-minimap-input", request.normalizedMinimap);
            VisualLocalizationResult result;
            result.sessionId = request.sessionId;
            result.uiGeneration = request.uiGeneration;
            result.frameId = request.frameId;
            result.requestId = request.requestId;
            result.hintVersion = request.hintVersion;
            result.quality = VisualLocalizationQuality::Rejected;
            const auto cancellation = recoveryEpoch_.load();
            const bool newContext = recoverySession_ != request.sessionId ||
                recoveryGeneration_ != request.uiGeneration || appliedRecoveryEpoch_ != cancellation;
            const bool restart = newContext || recoveryHintVersion_ != request.hintVersion ||
                recoveryOcrBound_ != request.requireOcrHint;
            auto coverage = coverage_;
            auto phase = restart ? std::size_t{0} : recoveryPhase_;
            auto hint = restart ? std::optional<VisualLocalizationCandidate>{} : candidateHint_;
            const auto searchStart = std::chrono::steady_clock::now();
            auto hintTime = searchStart;
            auto deadline = searchStart + std::chrono::milliseconds(350);
#ifdef IMAO_VISUAL_REGRESSION
            replayMinimapPairs = 0;
            replayScoringMs = replayGroupingMs = 0.0;
            ULONG64 startCycles = 0;
            const bool measured = QueryThreadCycleTime(GetCurrentThread(), &startCycles);
            if (request.completePageAt) {
                // Offline work comparison only. No wall-clock page cuts.
                // The outer replay timeout and cancellation still apply.
                hintTime = *request.completePageAt;
                deadline = std::chrono::steady_clock::time_point::max();
            }
#endif
            coverage.PrepareRequest(newContext, request.requireOcrHint, hintTime);
            try {
                if (engine != nullptr) {
                    static constexpr double angles[] = {0.0, -45.0, 45.0, -90.0, 90.0, -135.0, 135.0, 180.0};
                    const auto interrupted = [&] {
                        return token.stop_requested() || epoch_.load() != epoch || std::chrono::steady_clock::now() >= deadline;
                    };
                    // A global match remains only a hint. Use this new frame's
                    // geometry to confirm it without relying on its coarse rank
                    // remaining high enough on the next capture.
                    VisualLocalizationCandidate current;
                    if (!request.requireOcrHint && hint && request.frameId > candidateHintFrame_ &&
                        hintTime - candidateHintAt_ <= std::chrono::seconds(2) &&
                        engine->Track(request.normalizedMinimap, request.minimapFeatures,
                            hint->sceneId, hint->mapCenter, current, 64.0, interrupted) &&
                        current.quality != VisualLocalizationQuality::Rejected &&
                        HasReacquisitionSupport(current.affineEstimated, current.inlierCount,
                            current.inlierRatio, current.coveredQuadrants)) {
                        result.quality = current.quality;
                        result.candidates.push_back(current);
                        result.usedCandidateHint = true;
                        result.bestMutualMatchCount = current.mutualMatchCount;
                        result.bestInlierCount = current.inlierCount;
                        result.bestObservedScale = current.scale;
                        result.bestAffineEstimated = current.affineEstimated;
                        result.bestScaleWithinExpectedRange = current.scaleWithinExpectedRange;
                    }
                    else result = engine->Locate(request, angles[phase], interrupted,
                        request.requireOcrHint ? nullptr : &coverage);
#ifdef IMAO_VISUAL_REGRESSION
                    result.replayCompleted = !result.searchIncomplete;
                    result.recoveryPairs = replayMinimapPairs;
                    result.replayScoringMs = replayScoringMs;
                    result.replayGroupingMs = replayGroupingMs;
                    ULONG64 endCycles = 0;
                    if (measured && QueryThreadCycleTime(GetCurrentThread(), &endCycles) && endCycles >= startCycles)
                        result.recoveryCycles = endCycles - startCycles;
#endif
                    const bool supported = !result.searchIncomplete && !result.ambiguous &&
                        result.quality != VisualLocalizationQuality::Rejected && !result.candidates.empty() &&
                        HasReacquisitionSupport(result.candidates.front().affineEstimated,
                            result.candidates.front().inlierCount, result.candidates.front().inlierRatio,
                            result.candidates.front().coveredQuadrants);
                    if (supported) {
                        hint = result.candidates.front();
                        hint->ocrHintMatched = false;
                        phase = 0;
                        // One isolated match must not restart the entire
                        // search if its next-frame validation later fails.
                        if (result.usedCandidateHint || request.requireOcrHint) coverage.Reset();
                    }
                    else {
                        hint.reset();
                        phase = (phase + 1) % std::size(angles);
                    }
                }
                else Diagnostics::Record("visual-localization-worker", "request rejected: engine unavailable");
            }
            catch (const SearchInterrupted&) {
                result.quality = VisualLocalizationQuality::Rejected;
                result.searchIncomplete = true;
                result.candidates.clear();
                hint.reset();
            }
            catch (const cv::Exception& exception) {
                hint.reset(); coverage.Reset();
                Diagnostics::Record("visual-localization-worker", std::string("OpenCV exception: ") + exception.what());
            }
            catch (const std::exception& exception) {
                hint.reset(); coverage.Reset();
                Diagnostics::Record("visual-localization-worker", std::string("exception: ") + exception.what());
            }
            catch (...) {
                hint.reset(); coverage.Reset();
                Diagnostics::Record("visual-localization-worker", "unknown exception");
            }
            const auto workerEnd = ThreadWorkTiming::Read();
            bool published = false;
            {
                std::scoped_lock lock(mutex_);
                if (epoch_.load() == epoch && !token.stop_requested()) {
                    // Cancelled/replaced work cannot consume another request's
                    // coverage or seed its next-frame candidate.
                    coverage_ = std::move(coverage);
                    recoveryPhase_ = phase;
                    recoverySession_ = request.sessionId; recoveryGeneration_ = request.uiGeneration;
                    recoveryHintVersion_ = request.hintVersion; recoveryOcrBound_ = request.requireOcrHint;
                    appliedRecoveryEpoch_ = cancellation;
                    candidateHint_ = std::move(hint);
                    if (candidateHint_) { candidateHintAt_ = hintTime; candidateHintFrame_ = request.frameId; }
                    result.totalMilliseconds = ElapsedMilliseconds(searchStart);
                    result_ = std::move(result);
                    published = true;
                }
            }
            // Also account for abandoned work, invisible to result consumers.
            Diagnostics::Record("recovery-worker-timing", "worker=visual session=" + std::to_string(request.sessionId) +
                " generation=" + std::to_string(request.uiGeneration) + " frame=" + std::to_string(request.frameId) +
                " request=" + std::to_string(request.requestId) + " published=" + std::to_string(published) +
                " ocrBound=" + std::to_string(request.requireOcrHint) +
                " queueMs=" + std::to_string(ThreadWorkTiming::Ms(workerStart.at - submittedAt)) +
                ThreadWorkTiming::Fields(workerStart, workerEnd));
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::jthread worker_;
    bool ready_ = false;
    std::atomic_uint64_t epoch_{0};
    std::atomic_uint64_t recoveryEpoch_{0};
    uint64_t appliedRecoveryEpoch_ = 0, recoveryHintVersion_ = 0;
    bool recoveryOcrBound_ = false;
    CoarseSearchCoverage coverage_;
    std::optional<VisualLocalizationCandidate> candidateHint_;
    std::chrono::steady_clock::time_point candidateHintAt_{};
    uint64_t candidateHintFrame_ = 0;
    size_t recoveryPhase_ = 0;
    uint64_t recoverySession_ = 0, recoveryGeneration_ = 0;
    std::shared_ptr<const RuntimeFeatureResources> resources_;
    std::shared_ptr<VisualLocalizationEngine> engine_;
    std::optional<VisualLocalizationRequest> request_;
    ThreadWorkTiming::Clock::time_point submittedAt_{};
    std::optional<VisualLocalizationResult> result_;
};

VisualRuntime& Runtime() {
    static VisualRuntime runtime;
    return runtime;
}
}

bool GlobalVisualLocalizer::Initialize(std::shared_ptr<const RuntimeFeatureResources> resources, std::string& error,
    const std::vector<VisualMapHint>& beacons) {
    return Runtime().Initialize(std::move(resources), error, beacons);
}

void GlobalVisualLocalizer::Shutdown() {
    Runtime().Shutdown();
}

bool GlobalVisualLocalizer::IsReady() {
    return Runtime().Ready();
}

bool GlobalVisualLocalizer::PrepareMinimap(const cv::Mat& minimap, cv::Mat& normalized,
    ImageFeatureData& features, const cv::Mat* trustedReference,
    MinimapFeatureDiagnostics* diagnostics, double surfThreshold) {
    FrameStorage::Scope minimapOrigin(FrameStorage::Origin::MinimapMatch);
    if (minimap.empty()) return false;
    cv::resize(minimap, normalized, cv::Size(184, 184), 0.0, 0.0, cv::INTER_AREA);
    return ExtractPreparedMinimapFeatures(normalized, features, trustedReference, diagnostics, surfThreshold);
}

bool GlobalVisualLocalizer::Submit(VisualLocalizationRequest request) {
    return Runtime().Submit(std::move(request));
}

bool GlobalVisualLocalizer::TryTakeLatestResult(VisualLocalizationResult& result) {
    return Runtime().Take(result);
}

VisualLocalizationResult GlobalVisualLocalizer::LocateForDiagnostics(
    std::shared_ptr<const RuntimeFeatureResources> resources, const VisualLocalizationRequest& request) {
    if (!resources || !resources->visualIndexReady) return {};
    VisualLocalizationEngine engine(std::move(resources));
    return engine.Locate(request);
}

VisualLocalizationCandidate GlobalVisualLocalizer::ProbeRegion(const cv::Mat& normalized,
    const ImageFeatureData& features, const VisualMapHint& hint, std::chrono::steady_clock::time_point deadline) {
    FrameStorage::Scope origin(FrameStorage::Origin::MinimapMatch);
    auto engine = Runtime().ActiveEngine();
    const auto limit = (std::min)(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(20));
    return engine ? engine->ProbeRegion(normalized, features, hint, limit) : VisualLocalizationCandidate{};
}

bool GlobalVisualLocalizer::TrackLocal(const cv::Mat& normalizedMinimap,
    const ImageFeatureData& minimapFeatures, int sceneId, const Coordinate& previousMapCenter,
    VisualLocalizationCandidate& result, double fixedTerrainScale) {
    FrameStorage::Scope trackingOrigin(FrameStorage::Origin::MinimapMatch);
    return Runtime().Track(normalizedMinimap, minimapFeatures, sceneId, previousMapCenter, result,
        0.0, fixedTerrainScale);
}

bool GlobalVisualLocalizer::TrackNearby(const cv::Mat& normalizedMinimap,
    const ImageFeatureData& minimapFeatures, int sceneId, const Coordinate& previousMapCenter,
    double searchRadius, VisualLocalizationCandidate& result) {
    FrameStorage::Scope trackingOrigin(FrameStorage::Origin::MinimapMatch);
    return Runtime().Track(normalizedMinimap, minimapFeatures, sceneId, previousMapCenter, result,
        searchRadius);
}

std::string_view GlobalVisualLocalizer::QualityName(VisualLocalizationQuality quality) {
    switch (quality) {
    case VisualLocalizationQuality::Rejected: return "Rejected";
    case VisualLocalizationQuality::Marginal: return "Marginal";
    case VisualLocalizationQuality::Strong: return "Strong";
    }
    return "Unknown";
}

void GlobalVisualLocalizer::CancelPending() { Runtime().CancelPending(); }

struct VisualTrackingContext::State {
 explicit State(const std::shared_ptr<const RuntimeFeatureResources>& resources)
     : engine(Runtime().TrackingEngine(resources)) {}
 std::shared_ptr<const VisualLocalizationEngine> engine;
};
VisualTrackingContext::VisualTrackingContext(std::shared_ptr<const RuntimeFeatureResources> resources)
 :state_(std::make_unique<State>(std::move(resources))){}
VisualTrackingContext::~VisualTrackingContext()=default;
bool VisualTrackingContext::Track(const cv::Mat& normalized,const ImageFeatureData& features,int scene,
 const Coordinate& center,VisualLocalizationCandidate& result,double radius,double fixedScale){
 return state_->engine->Track(normalized,features,scene,center,result,radius,{},fixedScale);
}
