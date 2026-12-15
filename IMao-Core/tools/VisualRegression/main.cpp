#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "Runtime/FrameStorageTrace.h"
#include "Feature/LegacyFeatureExclusions.h"
#include "../../tests/MultiSceneViewportTests.h"
#include "../../tests/MinimapComputeTests.h"
#include "Coordinate/VisualLocalization/GlobalVisualLocalizer.h"
#include "Coordinate/VisualLocalization/RecoveryPolicy.h"
#include "App/MapViewportCandidates.h"
#include "App/MapViewportLocalizer.h"
#include "Feature/Match/OwnedFlannMatcher.h"
#include "App/MapUiVisualDetector.h"
#include "App/MinimapResumePolicy.h"
#include "App/RegionRecovery.h"
#include "SparseTerrainReplay.h"
#include "Coordinate/VisualLocalization/MinimapBeaconHints.h"
#include "Coordinate/locationCalculator/MapCoordinate.h"
#include "Feature/CandidateFeaturePack.h"
#include "Feature/KuroTileFeaturePack.h"
#include "Feature/Processing/FeatureBinaryCodec.h"
#include "Feature/VisualIndex/MapVisualIndex.h"
#include "Feature/VisualIndex/VisualIndexRetrieval.h"
#include "ImageProcessing/ImageProcessing.h"
#include "Runtime/ResourceSnapshotContext.h"
#include "Runtime/LayeredMapState.h"
#include "MatMemoryLedger.h"
#include "Feature/Match/MappedDescriptorStorage.h"
#include "Coordinate/VisualLocalization/DenseMapConfirmer.h"

#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <Windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <numeric>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {
struct PendingMarginal {
    std::uint64_t frameId = 0;
    VisualLocalizationCandidate candidate;
};

double Distance(const Coordinate& left, const Coordinate& right) {
    return std::hypot(left.x - right.x, left.y - right.y);
}

double Percentile(std::vector<double> values, double percentile) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const auto index = static_cast<std::size_t>(std::ceil(percentile * values.size()) - 1.0);
    return values[std::min(index, values.size() - 1)];
}

std::uint64_t WorkingSetBytes() {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (!GetProcessMemoryInfo(GetCurrentProcess(),
        reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) return 0;
    return static_cast<std::uint64_t>(counters.WorkingSetSize);
}

bool MergeVisualShard(MapVisualIndex& base, const MapVisualIndex& shard,
    std::uint32_t featureRowBase, std::string& error) {
    if (base.vocabularySha256 != shard.vocabularySha256) {
        error = "visual shard vocabulary mismatch";
        return false;
    }
    const auto tileBase = static_cast<std::uint32_t>(base.tiles.size());
    const auto histogramBase = static_cast<std::uint32_t>(base.histograms.size());
    const auto storedRowBase = static_cast<std::uint32_t>(base.featureRows.size());
    for (const auto& source : shard.tiles) {
        auto tile = source;
        tile.histogramOffset += histogramBase;
        tile.featureRowOffset += storedRowBase;
        base.tiles.push_back(tile);
    }
    base.histograms.insert(base.histograms.end(), shard.histograms.begin(), shard.histograms.end());
    for (const auto row : shard.featureRows) base.featureRows.push_back(row + featureRowBase);
    for (const auto& source : shard.postings) {
        auto posting = source;
        posting.tileIndex += tileBase;
        base.postings.push_back(posting);
    }
    std::sort(base.postings.begin(), base.postings.end(), [](const auto& left, const auto& right) {
        if (left.wordId != right.wordId) return left.wordId < right.wordId;
        return left.tileIndex < right.tileIndex;
    });
    base.featureCount += shard.featureCount;
    return MapVisualIndexCodec::BuildPostingOffsets(base, error);
}

std::shared_ptr<const RuntimeFeatureResources> LoadResources(
    const std::filesystem::path& repositoryRoot, std::string& error,
    const std::vector<std::string>& diagnosticPacks = {}) {
    const auto featureRoot = repositoryRoot / "Assets" / "FeaturesDatas";
    auto resources = std::make_shared<RuntimeFeatureResources>();
    std::array<std::uint8_t, 32> sourceHash{};
    if (!FeatureBinaryCodec::Load(featureRoot / "Map_features.imf", resources->map,
        error, nullptr, &sourceHash)) return {};
    resources->visualIndexReady = MapVisualIndexCodec::Load(
        featureRoot / "Map_visual_index.imx", sourceHash,
        static_cast<std::uint32_t>(resources->map.imgKeypoints.size()),
        resources->visualIndex, error);
    if (!resources->visualIndexReady) return {};
    resources->baseVisualTileCount = static_cast<std::uint32_t>(resources->visualIndex.tiles.size());

    const auto baselineRows = resources->map.imgKeypoints.size();
    // A shard may reference the shared vocabulary instead of carrying its own 2.00 MB copy.
    // Look for it where the runtime does; its absence just means the packs are self-contained.
    MapVisualIndex sharedVocabulary;
    bool sharedVocabularyReady = false;
    {
        const auto vocabularyPath = featureRoot / "Map_visual_vocabulary.imx";
        std::string vocabularyError;
        sharedVocabularyReady = MapVisualIndexCodec::LoadVocabulary(vocabularyPath,
            sharedVocabulary.vocabulary, sharedVocabulary.vocabularySha256, vocabularyError);
    }
    const MapVisualIndex* const vocabularySource = sharedVocabularyReady ? &sharedVocabulary : nullptr;
    const auto kuroPacks = KuroTileFeaturePack::LoadRegistered(featureRoot.string());
    for (const auto& kuro : kuroPacks) {
        if (std::find(diagnosticPacks.begin(), diagnosticPacks.end(), kuro.directoryName) != diagnosticPacks.end()) continue;
        if (!kuro.loaded) continue;
        const auto rowBase = static_cast<std::uint32_t>(resources->map.imgKeypoints.size());
        const auto firstShardTile = static_cast<std::uint32_t>(resources->visualIndex.tiles.size());
        MapVisualIndex shard;
        if (!MapVisualIndexCodec::Load(
                featureRoot / "KuroTilePacks" / kuro.directoryName / "visual-index.imx", kuro.sourceSha256,
                static_cast<std::uint32_t>(kuro.featureData.imgKeypoints.size()), shard, error,
                nullptr, vocabularySource) ||
            !MergeVisualShard(resources->visualIndex, shard, rowBase, error)) return {};
        resources->kuroVisualShards.push_back({
            kuro.sceneId, firstShardTile, static_cast<std::uint32_t>(shard.tiles.size()) });
        ApplyLegacyFeatureExclusions(*resources, kuro.directoryPath / "manifest.json", sourceHash, baselineRows);
        CandidateFeaturePack::AppendFeatures(resources->map, kuro.featureData);
    }
    const auto candidates = CandidateFeaturePack::LoadRegisteredCandidates(featureRoot.string());
    for (const auto& candidate : candidates) {
        if (!candidate.loaded) continue;
        const auto rowBase = static_cast<std::uint32_t>(resources->map.imgKeypoints.size());
        std::array<std::uint8_t, 32> shardSourceHash{};
        MapVisualIndex shard;
        if (!FeatureBinaryCodec::Sha256File(
                featureRoot / candidate.directoryName / "manifest.json", shardSourceHash, error) ||
            !MapVisualIndexCodec::Load(
                featureRoot / candidate.directoryName / "visual-index.imx", shardSourceHash,
                static_cast<std::uint32_t>(candidate.featureData.imgKeypoints.size()), shard, error,
                nullptr, vocabularySource) ||
            !MergeVisualShard(resources->visualIndex, shard, rowBase, error)) return {};
        CandidateFeaturePack::AppendFeatures(resources->map, candidate.featureData);
        CandidateFeaturePack::AppendFeatures(resources->curatedCandidates, candidate.featureData);
    }
    // Offline validation only. A new map must be measurable before it has a
    // verified reference. This path never changes production approval files.
    for (const auto& name : diagnosticPacks) {
        try {
            if (name.empty() || name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos)
                throw std::runtime_error("Invalid diagnostic pack name");
            const auto pack = featureRoot / "KuroTilePacks" / name;
            std::ifstream input(pack / "manifest.json");
            const auto manifest = nlohmann::json::parse(input);
            const int sceneId = manifest.at("sceneId").get<int>();
            const auto* scene = Scene::Find(sceneId);
            if (!scene || manifest.value("formatVersion", 0) != 1 ||
                manifest.at("scene").get<std::string>() != scene->name ||
                manifest.at("source").at("state").get<int>() != scene->kuroStateId)
                throw std::runtime_error("Diagnostic scene identity mismatch");
            ImageFeatureData features;
            FeatureBinaryHeader header;
            if (!FeatureBinaryCodec::Load(pack / "features.imf", features, error, &header)) return {};
            if (FeatureBinaryCodec::Sha256Hex(header.sourceXmlSha256) != manifest.at("features").at("sha256").get<std::string>() ||
                header.keypointCount != manifest.at("features").at("keypointCount").get<std::uint32_t>())
                throw std::runtime_error("Diagnostic binary provenance mismatch");
            MapVisualIndex shard;
            if (!MapVisualIndexCodec::Load(pack / "visual-index.imx", header.sourceXmlSha256,
                header.keypointCount, shard, error)) return {};
            if (std::any_of(shard.tiles.begin(), shard.tiles.end(), [&](const auto& tile) { return tile.sceneId != sceneId; }))
                throw std::runtime_error("Diagnostic index scene mismatch");
            // Offline captures must be measurable before release approval.
            // This process-local override never writes the runtime registry.
            Scene::runtimeApproval[sceneId] = true;
            const auto firstTile = static_cast<std::uint32_t>(resources->visualIndex.tiles.size());
            if (!MergeVisualShard(resources->visualIndex, shard,
                static_cast<std::uint32_t>(resources->map.imgKeypoints.size()), error)) return {};
            resources->kuroVisualShards.push_back({sceneId, firstTile, static_cast<std::uint32_t>(shard.tiles.size())});
            ApplyLegacyFeatureExclusions(*resources, pack / "manifest.json", sourceHash, baselineRows);
            CandidateFeaturePack::AppendFeatures(resources->map, features);
            std::cerr << "Offline diagnostic pack: " << name << " (not production approval)\n";
        } catch (const std::exception& exception) { error = exception.what(); return {}; }
    }
    return resources;
}

nlohmann::json SerializeCandidate(const VisualLocalizationCandidate& candidate) {
    return {
        {"sceneId", candidate.sceneId}, {"mapX", candidate.mapCenter.x},
        {"mapY", candidate.mapCenter.y}, {"rotationDegrees", candidate.rotationDegrees},
        {"scale", candidate.scale}, {"inliers", candidate.inlierCount},
        {"inlierRatio", candidate.inlierRatio},
        {"medianReprojectionError", candidate.medianReprojectionError},
        {"coveredQuadrants", candidate.coveredQuadrants},
        {"retrievalScore", candidate.retrievalScore},
        {"translationDescriptorScore", candidate.translationDescriptorScore},
        {"ocrHintMatched", candidate.ocrHintMatched},
        {"quality", GlobalVisualLocalizer::QualityName(candidate.quality)}
    };
}

cv::Mat ApplyTransform(const cv::Mat& source, const nlohmann::json& sample) {
    if (!sample.contains("transform") || sample.at("transform").is_null()) return source;
    const auto& transform = sample.at("transform");
    cv::Mat output = source.clone();
    const double resolutionScale = transform.value("resolutionScale", 1.0);
    if (resolutionScale > 0.0 && resolutionScale != 1.0)
        cv::resize(output, output, {}, resolutionScale, resolutionScale, cv::INTER_AREA);
    if (transform.value("blank", false)) {
        output.setTo(cv::Scalar::all(0));
        return output;
    }
    if (transform.value("noise", false)) {
        cv::RNG random(0x494d414f);
        random.fill(output, cv::RNG::UNIFORM, 0, 256);
        return output;
    }
    const double rotation = transform.value("rotationDegrees", 0.0);
    const double scale = transform.value("scale", 1.0);
    if (rotation != 0.0 || scale != 1.0) {
        const cv::Point2f center(output.cols / 2.0f, output.rows / 2.0f);
        const auto matrix = cv::getRotationMatrix2D(center, rotation, scale);
        cv::warpAffine(output, output, matrix, output.size(), cv::INTER_LINEAR, cv::BORDER_REFLECT_101);
    }
    const double alpha = transform.value("brightnessAlpha", 1.0);
    const double beta = transform.value("brightnessBeta", 0.0);
    if (alpha != 1.0 || beta != 0.0) output.convertTo(output, -1, alpha, beta);
    const int blurKernel = transform.value("blurKernel", 0);
    if (blurKernel >= 3 && blurKernel % 2 == 1) {
        cv::GaussianBlur(output, output, cv::Size(blurKernel, blurKernel), 0.0);
    }
    const int centerOcclusionRadius = transform.value("centerOcclusionRadius", 0);
    if (centerOcclusionRadius > 0) {
        cv::circle(output, cv::Point(output.cols / 2, output.rows / 2), centerOcclusionRadius,
            cv::Scalar::all(0), cv::FILLED);
    }
    return output;
}

// This scenario checks recovery behaviour against a previously investigated
// incident. Its coordinates come from logs and matching cross-checks, not an
// independent ground-truth annotation; keep it separate from accuracy metrics.
__declspec(noinline) int ReplayRecoverySequence(const std::filesystem::path& root,
    const nlohmann::json& manifest, const std::filesystem::path& reportPath,
    std::shared_ptr<const RuntimeFeatureResources> resources) {
    if (!manifest.contains("provenance") || !manifest.at("provenance").is_object() ||
        manifest.at("provenance").value("independentGroundTruth", true)) {
        std::cerr << "Recovery scenarios require explicit non-independent reference provenance.\n";
        return 2;
    }
    std::string error;
    if (!GlobalVisualLocalizer::Initialize(resources, error)) {
        std::cerr << error << '\n'; return 1;
    }
    nlohmann::json results = nlohmann::json::array();
    int failed = 0, recovered = 0, confirmed = 0, tracked = 0, negatives = 0;
    std::uint64_t frameId = 0, sessionId = 0, captureId = 0;
    std::size_t maximumSearchOffset = 0;
    std::string activeSession;
    MinimapVisualConfirmation confirmation;
    MinimapResumePolicy resumePolicy;
    const bool usesResumeHints = manifest.contains("resumeHints");
    std::optional<VisualLocalizationCandidate> trusted;
    for (const auto& sample : manifest.at("samples")) {
        ++captureId;
        if (sample.contains("worldHint") || sample.contains("expected")) {
            std::cerr << "Recovery scenarios cannot inject world hints or claim independent labels.\n";
            GlobalVisualLocalizer::Shutdown(); return 2;
        }
        const auto session = sample.at("session").get<std::string>();
        if (session != activeSession) {
            GlobalVisualLocalizer::CancelPending();
            activeSession = session; ++sessionId; confirmation.Reset(); trusted.reset();
            if (usesResumeHints) {
                const auto now = MinimapResumePolicy::Clock::now();
                const auto parseHint = [&](const char* name, MinimapResumeSource source) {
                    const auto& value = manifest.at("resumeHints").at(name);
                    return MinimapResumeHint{source,
                        {value.at("sceneId").get<int>(), value.at("mapX").get<double>(), value.at("mapY").get<double>()},
                        now - std::chrono::milliseconds(value.value("ageMilliseconds", 0)), sessionId, sessionId};
                };
                resumePolicy.Begin(sessionId, parseHint("trusted", MinimapResumeSource::TrustedMinimap),
                    parseHint("viewport", MinimapResumeSource::MapViewport), sessionId, sessionId, now);
            }
        }
        const auto loaded = cv::imread((root / sample.at("image").get<std::string>()).string(), cv::IMREAD_UNCHANGED);
        if (loaded.empty()) {
            ++failed; results.push_back({{"id", sample.at("id")}, {"missing", true}}); continue;
        }
        auto image = ApplyTransform(loaded, sample);
        if (sample.value("fullSnapshot", false)) {
            Coordinate minimapBottom;
            image = ImageProcessing::CropToMinMapAreaImg(image,
                RECT{0, 0, image.cols, image.rows}, minimapBottom);
        }
        cv::Mat normalized;
        ImageFeatureData features;
        const bool hasFeatures = GlobalVisualLocalizer::PrepareMinimap(image, normalized, features);
        const bool mustReject = sample.value("mustReject", false);
        const int maxFrames = std::clamp(sample.value("maxRecoveryFrames", 1), 1, 128);
        std::size_t sampleMaximumSearchOffset = 0;
        nlohmann::json attempts = nlohmann::json::array();
        bool supported = false, published = false, usedTracking = false, samplePassed = true;
        double trackingTerrainScale = 194.0 / 184.0;
        bool trackingScalePreserved = false;
        VisualLocalizationCandidate candidate;
        const auto start = std::chrono::steady_clock::now();
        if (hasFeatures && trusted) {
            // Match App: freeze the scale from the independently confirmed
            // acquisition, then preserve it through every local tracking frame.
            trackingTerrainScale = trusted->scale;
            usedTracking = GlobalVisualLocalizer::TrackLocal(normalized, features,
                trusted->sceneId, trusted->mapCenter, candidate, trackingTerrainScale) &&
                HasReacquisitionSupport(candidate.affineEstimated, candidate.inlierCount,
                    candidate.inlierRatio, candidate.coveredQuadrants);
            if (usedTracking) {
                supported = true; published = true; ++tracked;
                trackingScalePreserved = std::isfinite(candidate.scale) &&
                    std::abs(candidate.scale - trackingTerrainScale) < 1e-9;
                if (!trackingScalePreserved) samplePassed = false;
            }
            else trusted.reset();
        }
        if (hasFeatures && !usedTracking && usesResumeHints) {
            for (int index = 0; index < maxFrames; ++index) {
                const auto attempt = resumePolicy.NextAttempt(sessionId, ++frameId);
                if (!attempt) break;
                const auto searchStart = std::chrono::steady_clock::now();
                supported = GlobalVisualLocalizer::TrackNearby(normalized, features,
                    attempt->hint.position.sceneId,
                    {attempt->hint.position.x, attempt->hint.position.y}, 256.0, candidate) &&
                    HasReacquisitionSupport(candidate.affineEstimated, candidate.inlierCount,
                        candidate.inlierRatio, candidate.coveredQuadrants);
                published = resumePolicy.Observe(*attempt, supported,
                    {candidate.sceneId, candidate.mapCenter.x, candidate.mapCenter.y});
                const double elapsed = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - searchStart).count();
                attempts.push_back({{"frameId", frameId}, {"supported", supported}, {"published", published},
                    {"hintSource", MinimapResumePolicy::SourceName(attempt->hint.source)},
                    {"hintAttempt", attempt->ordinal}, {"totalMilliseconds", elapsed}});
                if (elapsed > sample.value("maxSearchMilliseconds", 500.0)) samplePassed = false;
                if (supported) { ++recovered; if (published) ++confirmed; break; }
            }
        }
        if (hasFeatures && !usedTracking && !usesResumeHints) {
            for (int attempt = 0; attempt < maxFrames; ++attempt) {
                VisualLocalizationRequest request;
                request.sessionId = sessionId; request.uiGeneration = sessionId;
                request.frameId = ++frameId; request.requestId = frameId;
                request.normalizedMinimap = normalized; request.minimapFeatures = features;
                if (!GlobalVisualLocalizer::Submit(std::move(request))) {
                    std::cerr << "Recovery submission failed.\n";
                    GlobalVisualLocalizer::Shutdown(); return 1;
                }
                VisualLocalizationResult result;
                bool received = false;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (std::chrono::steady_clock::now() < deadline) {
                    if (GlobalVisualLocalizer::TryTakeLatestResult(result)) { received = true; break; }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (!received || result.sessionId != sessionId || result.frameId != frameId ||
                    result.requestId != frameId || result.uiGeneration != sessionId) {
                    std::cerr << "Recovery timed out or returned an obsolete frame.\n";
                    GlobalVisualLocalizer::Shutdown(); return 1;
                }
                maximumSearchOffset = std::max(maximumSearchOffset, result.coarseSearchOffset);
                sampleMaximumSearchOffset = std::max(sampleMaximumSearchOffset, result.coarseSearchOffset);
                if (!result.ambiguous && result.quality != VisualLocalizationQuality::Rejected &&
                    !result.candidates.empty()) {
                    const auto& global = result.candidates.front();
                    supported = GlobalVisualLocalizer::TrackNearby(normalized, features,
                        global.sceneId, global.mapCenter, 64.0, candidate) &&
                        HasReacquisitionSupport(candidate.affineEstimated, candidate.inlierCount,
                            candidate.inlierRatio, candidate.coveredQuadrants);
                }
                attempts.push_back({{"frameId", frameId}, {"supported", supported},
                    {"quality", GlobalVisualLocalizer::QualityName(result.quality)},
                    {"searchIncomplete", result.searchIncomplete}, {"totalMilliseconds", result.totalMilliseconds},
                    {"coarseSearchOffset", result.coarseSearchOffset},
                    {"totalCoarseCandidates", result.totalCoarseCandidates},
                    {"verifiedCoarseCandidates", result.verifiedCoarseCandidates},
                    {"nextCoarseSearchOffset", result.nextCoarseSearchOffset},
                    {"usedCandidateHint", result.usedCandidateHint},
                    {"attemptedRecoveryAngle", result.attemptedRecoveryAngle}});
                if (result.totalMilliseconds > sample.value("maxSearchMilliseconds", 500.0)) samplePassed = false;
                if (supported) { ++recovered; break; }
            }
        }
        // Repeated submissions of one screenshot exercise search progression
        // only. Publication requires the next distinct captured image entry.
        if (supported && !usedTracking && !usesResumeHints) {
            published = confirmation.Observe(sessionId, captureId,
                {candidate.sceneId, candidate.mapCenter.x, candidate.mapCenter.y});
            if (published) ++confirmed;
        }
        if (!supported) confirmation.Reset();
        if (published) trusted = candidate;
        bool consistencyMatched = false;
        double consistencyDistance = 0.0;
        if (supported && sample.contains("consistencyExpected")) {
            const auto& reference = sample.at("consistencyExpected");
            consistencyDistance = Distance(candidate.mapCenter,
                {reference.at("mapX").get<double>(), reference.at("mapY").get<double>()});
            consistencyMatched = candidate.sceneId == reference.at("sceneId").get<int>() &&
                consistencyDistance <= reference.value("tolerance", 12.0);
            if (!consistencyMatched) samplePassed = false;
        }
        if (mustReject) { ++negatives; if (supported || published) samplePassed = false; }
        if (sample.value("mustRecover", false) && !supported) samplePassed = false;
        if (sample.value("mustPublish", false) && !published) samplePassed = false;
        if (sample.value("mustTrack", false) && !usedTracking) samplePassed = false;
        if (sample.value("mustDeferPublication", false) && published) samplePassed = false;
        if (sample.value("mustContinueSearch", false) && sampleMaximumSearchOffset == 0) samplePassed = false;
        if (sample.contains("expectedHintSources")) {
            nlohmann::json sources = nlohmann::json::array();
            for (const auto& attempt : attempts) sources.push_back(attempt.value("hintSource", std::string{}));
            if (sources != sample.at("expectedHintSources")) samplePassed = false;
        }
        const double duration = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        if (duration > sample.value("maxRecoveryMilliseconds", 10000.0)) samplePassed = false;
        if (!samplePassed) ++failed;
        results.push_back({{"id", sample.at("id")}, {"scenarioPassed", samplePassed},
            {"featureless", !hasFeatures}, {"supported", supported}, {"published", published},
            {"tracked", usedTracking}, {"mustReject", mustReject},
            {"trackingTerrainScale", usedTracking ? nlohmann::json(trackingTerrainScale) : nlohmann::json(nullptr)},
            {"trackingScalePreserved", usedTracking ? nlohmann::json(trackingScalePreserved) : nlohmann::json(nullptr)},
            {"maximumSearchOffset", sampleMaximumSearchOffset},
            {"consistencyMatched", consistencyMatched}, {"consistencyDistance", consistencyDistance},
            {"candidate", supported ? SerializeCandidate(candidate) : nlohmann::json(nullptr)},
            {"durationMilliseconds", duration}, {"attempts", attempts}});
    }
    GlobalVisualLocalizer::Shutdown();
    if (manifest.value("requireSearchProgression", false) && maximumSearchOffset == 0) ++failed;
    const nlohmann::json report = {{"diagnosticOnly", manifest.contains("diagnosticPacks")}, {"scenarioPassed", failed == 0}, {"failed", failed},
        {"provenance", manifest.at("provenance")}, {"independentGroundTruth", false},
        {"accuracyEvaluated", false}, {"usesResumeHints", usesResumeHints},
        {"recovered", recovered}, {"confirmed", confirmed},
        {"tracked", tracked}, {"negativeSamples", negatives},
        {"maximumSearchOffset", maximumSearchOffset}, {"samples", results}};
    std::filesystem::create_directories(reportPath.parent_path());
    std::ofstream(reportPath) << report.dump(2) << '\n';
    std::cout << report.dump(2) << '\n';
    return failed == 0 ? 0 : 3;
}

__declspec(noinline) int ReplayViewports(const std::filesystem::path& root, const nlohmann::json& manifest,
    const std::filesystem::path& reportPath, std::shared_ptr<const RuntimeFeatureResources> resources,
    MatMemoryLedger* ledger = nullptr) {
    std::string error;
    if (!MapViewportLocalizer::Initialize(resources, error)) {
        std::cerr << error << '\n';
        return 1;
    }
    nlohmann::json results = nlohmann::json::array();
    if (ledger) ledger->Record("viewport-ready");
    int failed = 0;
    std::uint64_t requestId = 0;
    for (const auto& sample : manifest.at("samples")) {
        const auto path = root / sample.at("image").get<std::string>();
        auto image = cv::imread(path.string());
        if (image.empty()) { ++failed; results.push_back({{"id", sample.at("id")}, {"missing", true}}); continue; }
        image = ApplyTransform(image, sample);
        RECT rect{0, 0, image.cols, image.rows};
        MapViewportLocalizationRequest request;
        request.requestId = ++requestId;
        request.mapCrop = ImageProcessing::CropToMapCenterArea(image, rect);
        MapViewportLocalizer::Submit(std::move(request));
        MapViewportLocalizationResult result;
        bool received = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::chrono::steady_clock::now() < deadline) {
            if (MapViewportLocalizer::TryTakeLatestResult(result) && result.requestId == requestId) { received = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        bool correct = received && (sample.value("mustReject", false) ? !result.accepted : result.accepted);
        if (sample.contains("expectedSceneId") && result.accepted)
            correct = correct && result.sceneId == sample.at("expectedSceneId").get<int>();
        double distance = 0.0;
        if (sample.contains("expected") && result.accepted) {
            const auto& expected = sample.at("expected");
            distance = std::hypot(result.centerMapCoordinate.x - expected.at("mapX").get<double>(),
                result.centerMapCoordinate.y - expected.at("mapY").get<double>());
            correct = correct && distance <= expected.value("tolerance", 12.0) &&
                result.sceneId == expected.value("sceneId", 1);
        }
        if (!correct) ++failed;
        if (ledger) FrameStorage::Report("memory-ledger-viewport-result", {}, {}, {}, resources->map.imgDescriptors);
        if (ledger) ledger->Record("viewport-result", {{"id", sample.at("id")},
            {"accepted", result.accepted}, {"matcherCacheBytes", result.matcherCacheBytes}});
        nlohmann::json corners = nlohmann::json::array();
        for (const auto& point : result.captureCorners) corners.push_back({point.x, point.y});
        results.push_back({{"captureCorners", corners}, {"id", sample.at("id")}, {"accepted", result.accepted}, {"correct", correct},
            {"sceneId", result.sceneId}, {"matches", result.goodMatchCount}, {"inliers", result.inlierCount},
            {"mapX", result.centerMapCoordinate.x}, {"mapY", result.centerMapCoordinate.y},
            {"errorDistance", distance}, {"durationMs", result.durationMilliseconds},
            // The ladder's own account of itself. Reported here rather than only in the product's
            // log because this is the only place the viewport path can be run without the game:
            // without these, "which rung answered, and what did the ranking say" is answerable
            // only from a field session - which is how the retrieval fields came to be read for a
            // whole day without anyone noticing they described a plan that had not run.
            {"plansRun", result.plansRun}, {"acceptedPlan", result.acceptedPlan},
            {"retrievalSceneId", result.retrievalSceneId}, {"retrievalFactor", result.retrievalFactor},
            {"retrievalRunnerUpSceneId", result.retrievalRunnerUpSceneId},
            {"retrievalTopScore", result.retrievalTopScore},
            {"retrievalRunnerUpScore", result.retrievalRunnerUpScore},
            {"retrievalTileCount", result.retrievalTileCount},
            {"retrievalMilliseconds", result.retrievalMilliseconds},
            {"candidateNearestM", result.candidateNearestM}, {"candidateReachM", result.candidateReachM},
            {"planMs", result.planMilliseconds}});
    }
    if (ledger) {
        MapViewportLocalizer::CancelPending();
        ledger->Record("viewport-cancelled");
    }
    MapViewportLocalizer::Shutdown();
    if (ledger) ledger->Record("viewport-released");
    std::filesystem::create_directories(reportPath.parent_path());
    const nlohmann::json report = {{"diagnosticOnly", manifest.contains("diagnosticPacks")}, {"failed", failed}, {"samples", results}};
    std::ofstream(reportPath) << report.dump(2) << '\n';
    std::cout << report.dump(2) << '\n';
    return failed == 0 ? 0 : 3;
}
}

// How much of a full-screen sweep's cost is preparing a scene's matcher, and how much is comparing
// against it.
//
// The sweep cycles over nine scene matchers against a cache that holds eight, so it prepares them
// again and again while it works. Whether reordering it to finish one scene before starting the
// next is worth it depends entirely on which of the two costs dominates - and they pull in opposite
// directions, because that reorder trades early exit (nine comparisons) for one preparation per
// scene. The shipped code comments quote 0.1-0.4 ms for a knnMatch, but those were measured against
// small local windows, so this measures the real thing: the real merged index, the real matcher
// construction, and query sizes taken from what the field log actually reports for a viewport crop.
int MeasureViewportCost(const std::filesystem::path& repositoryRoot, int sceneId, bool storageOnly = false) {
    std::string error;
    // The real runtime loader, not this tool's own LoadResources: that one still expects the retired
    // base atlas, and the atlas is gone. BeginPreload with no snapshot configured takes the
    // registry branch, which is the path a packed install uses.
    RuntimeFeatureRepository::Instance().BeginPreload(repositoryRoot / "Assets");
    const auto resources = RuntimeFeatureRepository::Instance().AwaitReady(error);
    if (!resources) {
        std::cerr << "Visual resources failed to load: " << error << '\n';
        return 1;
    }
    if (!resources->visualIndexReady) {
        std::cerr << "Visual index is not ready for this tree.\n";
        return 1;
    }

    if (storageOnly) {
        std::map<int,std::vector<uint32_t>> byScene;
        for (size_t i=0;i<resources->visualIndex.tiles.size();++i) {
            const int scene=MapViewportCandidates::TileScene(*resources,i);
            if (Scene::IsRuntimeApproved(scene)) byScene[scene].push_back(static_cast<uint32_t>(i));
        }
        size_t total=0;
        std::cout << "scene,rows,descriptorBytes,indexBytes,keypointBytes,totalBytes\n";
        for (const auto& [scene, all] : byScene) {
            std::vector<unsigned char> counted(resources->map.imgKeypoints.size(),0);
            std::vector<uint32_t> tiles;
            size_t points=0;
            for (auto i : all) {
                if (tiles.size()>=64) break;
                resources->VisitTileRows(i, [&](uint32_t row) {
                    if (row < counted.size() && !counted[row]) { counted[row]=1; ++points; }
                });
                tiles.push_back(i);
                if (points*(128*sizeof(float)+sizeof(cv::KeyPoint))>=4*1024*1024) break;
            }
            const auto candidate=MapViewportCandidates::SelectSceneCandidates(*resources,tiles);
            if (candidate.imgDescriptors.empty()) continue;
            OwnedFlannMatcher matcher(candidate.imgDescriptors);
            const size_t keypoints=candidate.imgKeypoints.capacity()*sizeof(cv::KeyPoint);
            const size_t bytes=matcher.DescriptorBytes()+matcher.IndexBytes()+keypoints;
            total+=bytes;
            std::cout<<scene<<","<<candidate.imgKeypoints.size()<<","<<matcher.DescriptorBytes()<<","<<matcher.IndexBytes()<<","<<keypoints<<","<<bytes<<"\n";
        }
        std::cout<<"all-windows-bytes,"<<total<<"\n";
        return 0;
    }

    // One matcher at a time, exactly as GetLocalMatcher builds them.
    const auto prepare = [&](const std::vector<std::uint32_t>& tiles) {
        const auto start = std::chrono::steady_clock::now();
        auto candidates = MapViewportCandidates::SelectSceneCandidates(*resources, tiles);
        const auto copied = std::chrono::steady_clock::now();
        auto matcher = cv::makePtr<cv::FlannBasedMatcher>();
        matcher->add(std::vector<cv::Mat>{ candidates.imgDescriptors });
        matcher->train();
        const auto trained = std::chrono::steady_clock::now();
        return std::make_tuple(std::move(candidates), std::move(matcher),
            std::chrono::duration<double, std::milli>(copied - start).count(),
            std::chrono::duration<double, std::milli>(trained - copied).count());
    };

    const auto allTiles = MapViewportCandidates::SelectSceneTileIndices(*resources, sceneId, std::nullopt);
    if (allTiles.empty()) {
        std::cerr << "Scene " << sceneId << " has no tiles in this index.\n";
        return 1;
    }
    std::cout << "scene " << sceneId << " whole: tiles=" << allTiles.size() << '\n';
    auto [wholeCandidates, wholeMatcher, wholeCopyMs, wholeTrainMs] = prepare(allTiles);
    std::cout << "  prepare: copy=" << wholeCopyMs << " ms  train=" << wholeTrainMs
        << " ms  total=" << (wholeCopyMs + wholeTrainMs) << " ms  keypoints="
        << wholeCandidates.imgKeypoints.size() << '\n';

    // The budget a cold start's first rung uses, built the same way it is chosen. Two slicings are
    // measured: the one that counts a tile's row references, which is what shipped until now, and
    // the one that counts distinct keypoints, which is what the budget was always meant to mean.
    // The difference is the factor the field log kept hinting at - 49 tiles of World carried 38,800
    // references but only 5,037 distinct keypoints.
    const auto sliceByReferences = [&](std::size_t budget) {
        std::vector<std::uint32_t> tiles;
        std::size_t bytes = 0;
        for (const auto tileIndex : allTiles) {
            tiles.push_back(tileIndex);
            bytes += resources->visualIndex.tiles[tileIndex].featureRowCount *
                (MapVisualIndex::DescriptorColumns * sizeof(float) + sizeof(cv::KeyPoint));
            if (bytes >= budget || tiles.size() >= 64) break;
        }
        return tiles;
    };
    const auto sliceByKeypointsFor = [&](const std::vector<std::uint32_t>& ordered,
        std::size_t budget, std::size_t cap) {
        std::vector<unsigned char> counted(resources->map.imgKeypoints.size(), 0);
        std::vector<std::uint32_t> tiles;
        std::size_t keypoints = 0;
        for (const auto tileIndex : ordered) {
            if (tiles.size() >= cap) break;
            resources->VisitTileRows(tileIndex, [&](uint32_t mapRow) {
                if (mapRow >= counted.size() || counted[mapRow] != 0) return;
                counted[mapRow] = 1;
                ++keypoints;
            }, true);
            tiles.push_back(tileIndex);
            if (keypoints * (MapVisualIndex::DescriptorColumns * sizeof(float) + sizeof(cv::KeyPoint)) >= budget) break;
        }
        return tiles;
    };
    const auto sliceByKeypoints = [&](std::size_t budget, std::size_t cap) {
        return sliceByKeypointsFor(allTiles, budget, cap);
    };

    // The claim this change rests on: a sweep now compares against one window per scene instead of
    // one whole scene per scene, and nine of those windows fit the matcher cache at once. Measure
    // each scene's window, add them up, and compare against the 48 MB the cache budgets.
    {
        std::map<int, std::vector<std::uint32_t>> byScene;
        for (std::uint32_t tileIndex = 0; tileIndex < resources->visualIndex.tiles.size(); ++tileIndex) {
            const int sceneId = MapViewportCandidates::TileScene(*resources, tileIndex);
            if (!Scene::IsRuntimeApproved(sceneId)) continue;
            byScene[sceneId].push_back(tileIndex);
        }
        std::size_t totalKeypoints = 0, totalTiles = 0;
        double totalPrepare = 0.0;
        std::cout << "sweep windows, one per scene (4 MB each, so all nine fit the 48 MB cache):\n";
        for (auto& [sceneId, tiles] : byScene) {
            auto sliced = sliceByKeypointsFor(tiles, 4u * 1024 * 1024, 64);
            auto [candidates, matcher, copyMs, trainMs] = prepare(sliced);
            totalKeypoints += candidates.imgKeypoints.size();
            totalTiles += sliced.size();
            totalPrepare += copyMs + trainMs;
            std::cout << "  scene " << sceneId << ": tiles=" << sliced.size() << " keypoints="
                << candidates.imgKeypoints.size() << " prepare=" << (copyMs + trainMs) << " ms\n";
        }
        std::cout << "  nine windows: tiles=" << totalTiles << " keypoints=" << totalKeypoints
            << " resident=" << (totalKeypoints * (MapVisualIndex::DescriptorColumns * sizeof(float) +
                sizeof(cv::KeyPoint)) / (1024 * 1024)) << " MB"
            << "  prepare=" << totalPrepare << " ms\n";
    }

    cv::Ptr<cv::FlannBasedMatcher> windowMatcher;
    for (const auto& [label, tiles] : std::vector<std::pair<std::string, std::vector<std::uint32_t>>>{
            { "20 MB of references (what shipped)", sliceByReferences(20u * 1024 * 1024) },
            { "20 MB of keypoints, cap 64", sliceByKeypoints(20u * 1024 * 1024, 64) },
            { "20 MB of keypoints, cap 256", sliceByKeypoints(20u * 1024 * 1024, 256) },
            { "80 MB of keypoints, cap 256", sliceByKeypoints(80u * 1024 * 1024, 256) } }) {
        auto [candidates, matcher, copyMs, trainMs] = prepare(tiles);
        std::cout << "  " << label << ": tiles=" << tiles.size() << " keypoints="
            << candidates.imgKeypoints.size() << " prepare=" << (copyMs + trainMs)
            << " ms (copy " << copyMs << " + train " << trainMs << ")\n";
        // The slice the cold start's first rung would use under the corrected accounting.
        if (label == "20 MB of keypoints, cap 256") windowMatcher = std::move(matcher);
    }
    if (!windowMatcher) {
        std::cerr << "No window matcher was built.\n";
        return 1;
    }

    // Query sizes the field log reports for a full-screen crop: the accepted searches sat around
    // 2,000-6,000 keypoints, the rejected ones as low as 700 and as high as 10,000.
    for (const int querySize : { 1500, 3000, 6000 }) {
        const int rows = std::min<int>(querySize, static_cast<int>(resources->map.imgDescriptors.rows));
        cv::Mat query = resources->map.imgDescriptors.rowRange(0, rows);
        for (const auto& [label, matcher] : { std::pair<const char*, cv::Ptr<cv::FlannBasedMatcher>>{
                "whole", wholeMatcher }, { "window", windowMatcher } }) {
            std::vector<std::vector<cv::DMatch>> pairs;
            matcher->knnMatch(query, pairs, 2);  // warm
            const auto start = std::chrono::steady_clock::now();
            constexpr int kRepeats = 5;
            for (int repeat = 0; repeat < kRepeats; ++repeat) matcher->knnMatch(query, pairs, 2);
            const auto elapsed = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
            std::cout << "  knnMatch query=" << rows << " against " << label << ": "
                << (elapsed / kRepeats) << " ms\n";
        }
    }
    return 0;
}

// Does the scene scoring favour whichever scene owns the most tiles?
//
// The field log has one ranking failure that cost a full sweep: a viewport over Tethys - 13,329
// keypoints across the whole pack - was ranked below Lahai, which has 366,000, a factor of
// twenty-seven and the two extremes of the game. A scene's score is the maximum over its tiles, and
// a maximum over more draws is larger, so the worry is that a big scene wins by having more chances
// to produce one lucky tile rather than by describing the view better.
//
// This asks the question directly instead of guessing: take descriptors that really do come from
// the query scene, rank them with the shipped retrieval, and print the per-scene scores under the
// shipped rule and under two alternatives that do not grow with the number of draws.
int CheckSceneRanking(const std::filesystem::path& repositoryRoot, int querySceneId, int querySize) {
    std::string error;
    RuntimeFeatureRepository::Instance().BeginPreload(repositoryRoot / "Assets");
    const auto resources = RuntimeFeatureRepository::Instance().AwaitReady(error);
    if (!resources || !resources->visualIndexReady) {
        std::cerr << "Visual resources failed to load: " << error << '\n';
        return 1;
    }

    // The query is a run of the query scene's own tiles, which is what a viewport crop over that
    // scene produces: same content, same scale, and the descriptors a real crop would yield.
    cv::Mat query;
    std::vector<int> queried;
    for (std::size_t tileIndex = 0; tileIndex < resources->visualIndex.tiles.size() && query.rows < querySize; ++tileIndex) {
        if (MapViewportCandidates::TileScene(*resources, tileIndex) != querySceneId) continue;
        const auto& tile = resources->visualIndex.tiles[tileIndex];
        resources->VisitTileRows(tileIndex, [&](uint32_t row) {
            if (query.rows < querySize) query.push_back(resources->map.imgDescriptors.row(static_cast<int>(row)));
        }, true);
        queried.push_back(static_cast<int>(tileIndex));
    }
    if (query.rows == 0) {
        std::cerr << "Scene " << querySceneId << " has no descriptors to query with.\n";
        return 1;
    }
    std::cout << "query: scene " << querySceneId << ", " << query.rows << " descriptors from "
        << queried.size() << " of its own tiles\n";

    auto vocabulary = VisualIndexRetrieval::BuildVocabularyIndex(resources->visualIndex.vocabulary);
    if (!vocabulary) {
        std::cerr << "The vocabulary could not build a search.\n";
        return 1;
    }
    std::vector<double> scores;
    if (!VisualIndexRetrieval::ScoreTiles(*resources, *vocabulary, query, scores)) {
        std::cerr << "The query produced no weights at all.\n";
        return 1;
    }

    std::map<int, std::vector<double>> perScene;
    std::map<int, std::size_t> tileCount;
    for (std::uint32_t tileIndex = 0; tileIndex < scores.size(); ++tileIndex) {
        const int sceneId = MapViewportCandidates::TileScene(*resources, tileIndex);
        if (!Scene::IsRuntimeApproved(sceneId)) continue;
        ++tileCount[sceneId];
        if (scores[tileIndex] > 0.0) perScene[sceneId].push_back(scores[tileIndex]);
    }

    const auto meanOfTop = [](std::vector<double> values, std::size_t count) {
        if (values.empty()) return 0.0;
        std::sort(values.begin(), values.end(), std::greater<double>());
        if (values.size() > count) values.resize(count);
        double total = 0.0;
        for (const auto value : values) total += value;
        return total / static_cast<double>(values.size());
    };

    struct Row { int scene; double max, top4, top16; std::size_t tiles; };
    std::vector<Row> rows;
    for (const auto& [sceneId, values] : perScene) {
        rows.push_back({ sceneId, values.front(), meanOfTop(values, 4), meanOfTop(values, 16),
            tileCount[sceneId] });
    }
    const auto print = [&](const char* label, auto key) {
        auto sorted = rows;
        std::sort(sorted.begin(), sorted.end(), [&](const Row& left, const Row& right) {
            return key(left) > key(right);
        });
        std::cout << "  by " << label << ": ";
        for (std::size_t index = 0; index < sorted.size(); ++index) {
            if (index) std::cout << " > ";
            std::cout << sorted[index].scene;
        }
        std::cout << '\n';
    };
    std::cout << "scene  tiles   scored      max      top4     top16\n";
    auto byScene = rows;
    std::sort(byScene.begin(), byScene.end(), [](const Row& l, const Row& r) { return l.scene < r.scene; });
    for (const auto& row : byScene) {
        std::cout << "  " << row.scene << "   " << std::setw(5) << row.tiles << "   "
            << std::setw(6) << perScene[row.scene].size() << "   " << std::fixed << std::setprecision(4)
            << std::setw(7) << row.max << "  " << std::setw(7) << row.top4 << "  " << std::setw(7) << row.top16
            << '\n';
    }
    print("max (shipped)", [](const Row& row) { return row.max; });
    print("mean of top 4", [](const Row& row) { return row.top4; });
    print("mean of top 16", [](const Row& row) { return row.top16; });
    return 0;
}

// Where in a scene the ranking stops recognising it.
//
// The whole-scene check above ranks a genuine Tethys query first under every aggregation rule tried,
// so the field failure - a Tethys viewport ranked below Lahai - is not the scoring rule. It is
// something about where the view was. This walks the scene one viewport-sized slice at a time, in
// tile order, and reports the rank of the true scene for each, which turns "Tethys is ranked wrong"
// into "these parts of Tethys are ranked wrong".
int SweepSceneRanking(const std::filesystem::path& repositoryRoot, int querySceneId, int querySize) {
    std::string error;
    RuntimeFeatureRepository::Instance().BeginPreload(repositoryRoot / "Assets");
    const auto resources = RuntimeFeatureRepository::Instance().AwaitReady(error);
    if (!resources || !resources->visualIndexReady) {
        std::cerr << "Visual resources failed to load: " << error << '\n';
        return 1;
    }
    auto vocabulary = VisualIndexRetrieval::BuildVocabularyIndex(resources->visualIndex.vocabulary);
    if (!vocabulary) {
        std::cerr << "The vocabulary could not build a search.\n";
        return 1;
    }

    std::vector<std::uint32_t> sceneTiles;
    for (std::uint32_t tileIndex = 0; tileIndex < resources->visualIndex.tiles.size(); ++tileIndex) {
        if (MapViewportCandidates::TileScene(*resources, tileIndex) == querySceneId) sceneTiles.push_back(tileIndex);
    }
    if (sceneTiles.empty()) {
        std::cerr << "Scene " << querySceneId << " has no tiles.\n";
        return 1;
    }

    int worseThanSecond = 0, total = 0;
    std::cout << "scene " << querySceneId << ", " << sceneTiles.size() << " tiles, query "
        << querySize << " descriptors\n";
    std::cout << "  start  centre                        rank  leader  true   margin\n";
    for (std::size_t start = 0; start < sceneTiles.size(); start += 4) {
        cv::Mat query;
        double centreX = 0.0, centreY = 0.0;
        int centreCount = 0;
        for (std::size_t offset = 0; offset < sceneTiles.size() && query.rows < querySize; ++offset) {
            const auto tileIndex = sceneTiles[(start + offset) % sceneTiles.size()];
            const auto& tile = resources->visualIndex.tiles[tileIndex];
            resources->VisitTileRows(tileIndex, [&](uint32_t row) {
                if (query.rows < querySize) query.push_back(resources->map.imgDescriptors.row(static_cast<int>(row)));
            }, true);
            centreX += (static_cast<double>(tile.minX) + tile.maxX) / 2.0;
            centreY += (static_cast<double>(tile.minY) + tile.maxY) / 2.0;
            ++centreCount;
        }
        if (query.rows == 0) continue;
        centreX /= static_cast<double>(centreCount);
        centreY /= static_cast<double>(centreCount);

        std::vector<double> scores;
        if (!VisualIndexRetrieval::ScoreTiles(*resources, *vocabulary, query, scores)) continue;
        std::map<int, double> best;
        for (std::uint32_t tileIndex = 0; tileIndex < scores.size(); ++tileIndex) {
            if (!(scores[tileIndex] > 0.0)) continue;
            const int sceneId = MapViewportCandidates::TileScene(*resources, tileIndex);
            if (!Scene::IsRuntimeApproved(sceneId)) continue;
            auto& entry = best[sceneId];
            entry = std::max(entry, scores[tileIndex]);
        }
        if (best.empty()) continue;
        // Built explicitly: constructing a pair<double,int> vector from a map<int,double> compiles
        // and silently swaps the members, which reads as every score being zero.
        std::vector<std::pair<double, int>> ranked;
        ranked.reserve(best.size());
        for (const auto& [sceneId, score] : best) ranked.emplace_back(score, sceneId);
        std::sort(ranked.begin(), ranked.end(), [](const auto& l, const auto& r) {
            if (l.first != r.first) return l.first > r.first;
            return l.second < r.second;
        });
        int rank = 0;
        double own = 0.0;
        for (std::size_t index = 0; index < ranked.size(); ++index) {
            if (ranked[index].second == querySceneId) { rank = static_cast<int>(index) + 1; own = ranked[index].first; }
        }
        ++total;
        if (rank > 1) ++worseThanSecond;
        const double leader = ranked.front().first;
        std::cout << "  " << std::setw(5) << start << "  (" << std::setw(8) << std::fixed
            << std::setprecision(0) << centreX << "," << std::setw(8) << centreY << ")   "
            << std::setw(4) << rank << "  " << std::setw(5) << ranked.front().second << "  "
            << std::setprecision(4) << std::setw(6) << own << "  "
            << std::setw(6) << (leader > 0.0 ? own / leader : 0.0) << (rank > 2 ? "   <-- missed" : "")
            << '\n';
    }
    std::cout << "  " << worseThanSecond << " of " << total << " positions did not rank the true scene first\n";
    return 0;
}

// What the HUD probes say about one recorded frame.
//
// The region-switch panel is decided by a colour fraction over a fixed box, and a box read off a
// single capture is exactly the kind of thing that looks certain until it meets a second one. This
// runs the real detectors over the captures the repository already carries, so a threshold can be
// moved against six negatives instead of against the one frame that suggested it.
int CheckUiProbes(const std::filesystem::path& imagePath, int clientWidth, int clientHeight) {
    const cv::Mat snapshot = cv::imread(imagePath.string());
    if (snapshot.empty()) {
        std::cerr << "Cannot read " << imagePath.string() << '\n';
        return 1;
    }
    if (clientWidth <= 0 || clientHeight <= 0) { clientWidth = snapshot.cols; clientHeight = snapshot.rows; }
    const RECT rect{ 0, 0, clientWidth, clientHeight };
    const auto panel = MapUiVisualDetector::DetectMapPanel(snapshot, rect);
    const auto compass = MapUiVisualDetector::DetectBigMapCompass(snapshot, rect);
    const auto controls = MapUiVisualDetector::DetectBigMapControlLayout(snapshot, rect);
    std::cout << imagePath.filename().string() << "  " << snapshot.cols << "x" << snapshot.rows
        << "  client " << clientWidth << "x" << clientHeight << '\n'
        << "  panel   visible=" << panel.visible
        << "  neutral=" << std::fixed << std::setprecision(4) << panel.neutralFraction
        << "  darkRows=" << panel.darkSeparatorRows
        << "  edge=" << std::setprecision(4) << panel.verticalEdgeFraction
        << "  sampled=" << panel.sampledPixels << '\n'
        << "  compass       visible=" << compass.visible << "  gold=" << compass.goldPixels
        << "  verified=" << compass.templateVerified << "  agreement="
        << std::setprecision(4) << compass.templateAgreement << '\n'
        << "  controls      visible=" << controls.visible
        << "  layout=" << (controls.mouse ? "mouse" : (controls.controller ? "controller" : "none")) << '\n';
    // The panel verdict is what the exit code answers, so a batch of captures can be checked by a
    // script: 0 means "no panel here", 3 means "panel", 1 means the frame could not be read.
    return panel.visible ? 3 : 0;
}

// Rank a real recorded screenshot, at every zoom the product tries.
//
// The synthetic checks rank a genuine query first everywhere, so whatever goes wrong in the field
// is not the scoring rule and not the scene. The remaining difference is the query itself: the
// product ranks from the central crop taken at its native scale, while the screenshot the player
// hands it is rendered at whatever zoom the map is on. If the zoom is not the one the index was
// built at, the ranking is being asked about a picture the index has never seen - and the search
// itself would still succeed, because it tries four zooms while the ranking only ever sees one.
int CheckRankingOnImage(const std::filesystem::path& repositoryRoot, const std::filesystem::path& imagePath,
    int clientWidth, int clientHeight) {
    std::string error;
    RuntimeFeatureRepository::Instance().BeginPreload(repositoryRoot / "Assets");
    const auto resources = RuntimeFeatureRepository::Instance().AwaitReady(error);
    if (!resources || !resources->visualIndexReady) {
        std::cerr << "Visual resources failed to load: " << error << '\n';
        return 1;
    }
    auto vocabulary = VisualIndexRetrieval::BuildVocabularyIndex(resources->visualIndex.vocabulary);
    if (!vocabulary) {
        std::cerr << "The vocabulary could not build a search.\n";
        return 1;
    }
    const cv::Mat snapshot = cv::imread(imagePath.string());
    if (snapshot.empty()) {
        std::cerr << "Cannot read " << imagePath.string() << '\n';
        return 1;
    }
    std::cout << "image " << snapshot.cols << "x" << snapshot.rows << ", client "
        << clientWidth << "x" << clientHeight << '\n';
    RECT rect{ 0, 0, clientWidth, clientHeight };
    const cv::Mat mapCrop = ImageProcessing::CropToMapCenterArea(snapshot, rect);
    if (mapCrop.empty()) {
        std::cerr << "The map centre area is empty - client size does not match the image.\n";
        return 1;
    }
    const int centralWidth = std::max(1, cvRound(mapCrop.cols * 350.0 / 1280.0));
    const int centralHeight = std::max(1, cvRound(mapCrop.rows * 350.0 / 630.0));
    const cv::Rect centre((mapCrop.cols - centralWidth) / 2, (mapCrop.rows - centralHeight) / 2,
        centralWidth, centralHeight);
    const cv::Mat centralCrop = mapCrop(centre);
    auto surf = cv::xfeatures2d::SURF::create(100, 4, 3, true, true);

    for (const double factor : { 1.0, 1.5, 2.0, 0.75, 0.5, 0.25 }) {
        cv::Mat query = centralCrop;
        if (factor != 1.0) {
            cv::resize(centralCrop, query, {}, factor, factor,
                factor > 1.0 ? cv::INTER_CUBIC : cv::INTER_AREA);
        }
        auto features = FeatureMatch::ExtractSurfFeatures(surf, query);
        std::vector<double> scores;
        if (!VisualIndexRetrieval::ScoreTiles(*resources, *vocabulary, features.imgDescriptors, scores)) {
            std::cout << "  factor " << factor << ": " << features.imgKeypoints.size()
                << " keypoints, no weights at all\n";
            continue;
        }
        std::map<int, double> best;
        for (std::uint32_t tileIndex = 0; tileIndex < scores.size(); ++tileIndex) {
            if (!(scores[tileIndex] > 0.0)) continue;
            const int sceneId = MapViewportCandidates::TileScene(*resources, tileIndex);
            if (!Scene::IsRuntimeApproved(sceneId)) continue;
            auto& entry = best[sceneId];
            entry = std::max(entry, scores[tileIndex]);
        }
        std::vector<std::pair<double, int>> ranked;
        for (const auto& [sceneId, score] : best) ranked.emplace_back(score, sceneId);
        std::sort(ranked.begin(), ranked.end(), [](const auto& l, const auto& r) {
            if (l.first != r.first) return l.first > r.first;
            return l.second < r.second;
        });
        std::cout << "  factor " << factor << ": " << features.imgKeypoints.size()
            << " keypoints from " << query.cols << "x" << query.rows << " -> ranked ";
        for (std::size_t index = 0; index < ranked.size() && index < 5; ++index) {
            if (index) std::cout << " > ";
            std::cout << ranked[index].second << "(" << std::fixed << std::setprecision(3)
                << ranked[index].first << ")";
        }
        std::cout << '\n';
    }
    return 0;
}

// A fresh-process component probe: no OCR, capture or overlay threads are started.
// Process deltas here isolate this pipeline; they are not allocation census data.
int MeasureMinimapMemory(const std::filesystem::path& snapshotPath,
    const std::filesystem::path& imagePath, const std::wstring& operation,
    int scene = 0, Coordinate center = {}) {
    if (operation != L"prepare" && operation != L"global" && !(operation == L"tracking" && scene > 0)) {
        std::cerr << "Minimap memory operation must be prepare or global.\n";
        return 2;
    }
    const auto memory = [](const char* stage) {
        PROCESS_MEMORY_COUNTERS_EX c{}; c.cb = sizeof(c);
        if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof(c)))
            throw std::runtime_error("Minimap probe process memory query failed");
        std::cout << nlohmann::json{{"stage", stage}, {"wsBytes", c.WorkingSetSize},
            {"rowCacheBytes", FrameStorage::featureRowBytes.load()},
            {"privateBytes", c.PrivateUsage}, {"peakWsBytes", c.PeakWorkingSetSize}}.dump() << std::endl;
    };
    try {
        memory("baseline");
        std::string error;
        nlohmann::json snapshot;
        if (!ResourceSnapshotValidation::ReadAndValidate(snapshotPath, snapshot, error))
            throw std::runtime_error("Invalid memory probe snapshot: " + error);
        ResourceSnapshotContext::Initialize(std::move(snapshot));
        RuntimeFeatureRepository::Instance().BeginPreload(ResourceSnapshotContext::BaselineRoot());
        auto resources = RuntimeFeatureRepository::Instance().AwaitReady(error);
        if (!resources) throw std::runtime_error(error);
        memory("resources-ready");
        if (operation == L"tracking") {
            cv::Mat normalized;
            ImageFeatureData features;
            {
                const auto full = cv::imread(imagePath.string(), cv::IMREAD_UNCHANGED);
                if (full.empty()) throw std::runtime_error("Missing tracking screenshot");
                Coordinate bottom;
                const RECT client{0, 0, full.cols, full.rows};
                const auto mini = ImageProcessing::CropToMinMapAreaImg(full, client, bottom);
                if (!GlobalVisualLocalizer::PrepareMinimap(mini, normalized, features))
                    throw std::runtime_error("No tracking features");
            }
            const auto initial = FrameStorage::featureRowBytes.load();
            for (int cycle = 0; cycle < 3; ++cycle) {
                if (!GlobalVisualLocalizer::Initialize(resources, error)) throw std::runtime_error(error);
                memory("localizer-ready");
                {
                    VisualTrackingContext context(resources);
                    memory("readout-ready");
                    VisualLocalizationCandidate main, background;
                    const auto track = [&] {
                        if (!GlobalVisualLocalizer::TrackNearby(normalized, features, scene, center, 256, main))
                            throw std::runtime_error("No supported tracking fix");
                    };
                    const auto check = [&] {
                        if (!context.Track(normalized, features, scene, center, background, 256) ||
                            main.sceneId != background.sceneId || main.inlierCount != background.inlierCount ||
                            main.mapCenter.x != background.mapCenter.x || main.mapCenter.y != background.mapCenter.y)
                            throw std::runtime_error("Readout and foreground tracking disagree");
                    };
                    track();
                    memory("foreground-warm");
                    check();
                    memory("readout-warm");
                    // Each side owns its output. Compare only after joining.
                    auto other = std::async(std::launch::async, [&] {
                        for (int i = 0; i < 8; ++i)
                            if (!context.Track(normalized, features, scene, center, background, 256))
                                throw std::runtime_error("Concurrent readout tracking failed");
                    });
                    for (int i = 0; i < 8; ++i) track();
                    other.get();
                    if (main.sceneId != background.sceneId || main.inlierCount != background.inlierCount ||
                        main.mapCenter.x != background.mapCenter.x || main.mapCenter.y != background.mapCenter.y)
                        throw std::runtime_error("Concurrent readout and foreground tracking disagree");
                    std::cout << nlohmann::json{{"cycle",cycle},{"scene",main.sceneId},{"inliers",main.inlierCount},
                        {"x",main.mapCenter.x},{"y",main.mapCenter.y}}.dump() << std::endl;
                }
                memory("readout-released");
                GlobalVisualLocalizer::Shutdown();
                memory("localizer-released");
                if (FrameStorage::featureRowBytes.load() != initial)
                    throw std::runtime_error("Tracking cache retained after shutdown");
            }
            return 0;
        }
        if (!GlobalVisualLocalizer::Initialize(resources, error)) throw std::runtime_error(error);
        memory("localizer-ready");
        {
            const auto image = cv::imread(imagePath.string(), cv::IMREAD_UNCHANGED);
            if (image.empty()) throw std::runtime_error("Minimap probe image missing");
            memory("image-loaded");
            for (int iteration = 1; iteration <= 3; ++iteration) {
                cv::Mat normalized;
                ImageFeatureData features;
                const bool prepared = GlobalVisualLocalizer::PrepareMinimap(image, normalized, features);
                memory("minimap-prepared");
                std::cout << nlohmann::json{{"iteration", iteration}, {"prepared", prepared},
                    {"descriptorBytes", features.imgDescriptors.total() * features.imgDescriptors.elemSize()}}.dump() << std::endl;
                if (operation == L"global" && prepared) {
                    VisualLocalizationRequest request;
                    request.sessionId = request.uiGeneration = 1;
                    request.frameId = request.requestId = iteration;
                    request.normalizedMinimap = normalized; request.minimapFeatures = features;
                    if (!GlobalVisualLocalizer::Submit(std::move(request))) throw std::runtime_error("Probe submit failed");
                    VisualLocalizationResult result;
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
                    bool received = false;
                    while (std::chrono::steady_clock::now() < deadline) {
                        if (GlobalVisualLocalizer::TryTakeLatestResult(result)) { received = true; break; }
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    if (!received) throw std::runtime_error("Minimap probe request timed out");
                    memory("global-complete");
                    std::cout << nlohmann::json{{"iteration", iteration}, {"durationMs", result.totalMilliseconds},
                        {"quality", GlobalVisualLocalizer::QualityName(result.quality)},
                        {"candidates", result.candidates.size()}}.dump() << std::endl;
                }
            }
        }
        memory("query-released");
        GlobalVisualLocalizer::Shutdown();
        memory("localizer-released");
        resources.reset(); RuntimeFeatureRepository::Instance().Shutdown();
        memory("resources-released");
        return 0;
    } catch (const std::exception& e) {
        GlobalVisualLocalizer::Shutdown(); RuntimeFeatureRepository::Instance().Shutdown();
        std::cerr << e.what() << '\n'; return 1;
    }
}

// Same resource loader and workers as normal replay, without capture/OCR/D3D.
// Untracked private bytes include vectors, libraries, heaps and probe overhead;
// private minus Mat bytes must never be labelled "allocator retained bytes".
int MeasureMemoryLedger(const std::filesystem::path& root, const std::filesystem::path& manifestPath,
    const std::filesystem::path& outputPrefix) {
    std::filesystem::create_directories(outputPrefix.parent_path());
    FrameStorage::InstallFromEnvironment();
    auto ledger = std::make_unique<MatMemoryLedger>(outputPrefix.wstring() + L".jsonl");
    cv::Mat::setDefaultAllocator(ledger.get());
    int exitCode = 1;
    try {
        ledger->Record("baseline");
        // Verify ownership accounting before measuring the real pipeline.
        {
            const auto before = ledger->Live();
            cv::Mat image(32, 64, CV_8U);
            cv::Mat alias = image(cv::Rect(0, 0, 16, 16));
            if (ledger->Live() != before + 2048) throw std::runtime_error("Ledger alias double counted");
            auto copy = alias.clone();
            image.release(); alias.release();
            if (ledger->Live() != before + 256) throw std::runtime_error("Ledger did not observe owner release");
        }
        if (ledger->Live() != 0) throw std::runtime_error("Ledger self check leaked a matrix");
        ledger->Record("self-check-complete");
        std::ifstream input(manifestPath);
        const auto manifest = nlohmann::json::parse(input);
        nlohmann::json snapshot; std::string error;
        if (!ResourceSnapshotValidation::ReadAndValidate(
            ResourceSnapshotContext::Path(manifest.at("resourceSnapshot").get<std::string>()), snapshot, error))
            throw std::runtime_error("Invalid ledger resource snapshot: " + error);
        ResourceSnapshotContext::Initialize(std::move(snapshot));
        const auto floorStart = std::chrono::steady_clock::now();
        LayeredMap::Install(ResourceSnapshotContext::BaselineRoot() / "FeaturesDatas",
            manifest.value("memoryHeapFloorControl", false) ? LayeredMap::DescriptorStorage::HeapControl :
            LayeredMap::DescriptorStorage::FileBacked);
        const auto floorStorage = MappedDescriptorStorage::Read();
        ledger->Record("floors-ready", {{"mappedBytes", floorStorage.bytes}, {"mappings", floorStorage.mappings},
            {"mappingFailures", floorStorage.failures}, {"loadMs", std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - floorStart).count()}});
        if (manifest.value("memoryDisableDescriptorMapping", false)) SetEnvironmentVariableW(L"IMAO_DESCRIPTOR_MAPPING", L"0");
        if (manifest.value("memoryDisableRuntimeIndexPacking", false)) SetEnvironmentVariableW(L"IMAO_RUNTIME_INDEX_COMPACT", L"0");
        RuntimeFeatureRepository::Instance().BeginPreload(ResourceSnapshotContext::BaselineRoot());
        auto resources = RuntimeFeatureRepository::Instance().AwaitReady(error);
        if (!resources) throw std::runtime_error(error);
        if (manifest.value("memoryRequireRuntimeIndexPacked", false) &&
            (!resources->runtimeIndex.Ready() || resources->visualIndex.featureRows.capacity() || resources->visualIndex.postings.capacity()))
            throw std::runtime_error("Repository did not release original row/posting allocations");
        ledger->Record("runtime-index-storage", {{"packed", resources->runtimeIndex.Ready()},
            {"rowBytes", resources->runtimeIndex.RowBytes()}, {"postingBytes", resources->runtimeIndex.PostingBytes()}});
        if (manifest.value("memoryRequireRuntimeIndexCompacted", false) &&
            (!resources->visualIndex.histograms.empty() || resources->visualIndex.histograms.capacity() != 0))
            throw std::runtime_error("Repository published a retained build histogram");
        const bool descriptorsMapped = MappedDescriptorStorage::IsMapped(resources->map.imgDescriptors);
        if (manifest.value("memoryRequireMappedDescriptors", false) && !descriptorsMapped)
            throw std::runtime_error("Repository descriptors were not mapped");
        size_t descriptorResident = 0; std::string residentError;
        if (descriptorsMapped && !MappedDescriptorStorage::ResidentBytes(resources->map.imgDescriptors, descriptorResident, residentError))
            throw std::runtime_error(residentError);
        ledger->Record("descriptor-storage-ready", {{"mapped", descriptorsMapped},
            {"logicalBytes", resources->map.imgDescriptors.total() * resources->map.imgDescriptors.elemSize()},
            {"residentBytes", descriptorResident}});
        const auto featureBytes = [](const ImageFeatureData& data) {
            return nlohmann::json{{"descriptorBytes", data.imgDescriptors.total() * data.imgDescriptors.elemSize()},
                {"keypointCapacityBytes", data.imgKeypoints.capacity() * sizeof(cv::KeyPoint)}};
        };
        const auto& index = resources->visualIndex;
        ledger->Record("resources-ready", {{"map", featureBytes(resources->map)},
            {"curated", featureBytes(resources->curatedCandidates)}, {"iconTask", featureBytes(resources->iconTask)},
            {"wavePlate", featureBytes(resources->wavePlateCrystal)},
            {"indexVectorCapacityBytes", resources->runtimeIndex.Bytes() + index.tiles.capacity() * sizeof(MapVisualTile) +
                index.histograms.capacity() * sizeof(MapVisualHistogramEntry) +
                index.featureRows.capacity() * sizeof(uint32_t) + index.postings.capacity() * sizeof(MapVisualPosting) +
                index.postingOffsets.capacity() * sizeof(uint32_t)},
            {"vocabularyBytes", index.vocabulary.total() * index.vocabulary.elemSize()}});
        ledger->Record("index-vectors", {
            {"tiles", {{"size", index.tiles.size()}, {"capacity", index.tiles.capacity()}, {"itemBytes", sizeof(MapVisualTile)}}},
            {"histograms", {{"size", index.histograms.size()}, {"capacity", index.histograms.capacity()}, {"itemBytes", sizeof(MapVisualHistogramEntry)}}},
            {"featureRows", {{"size", index.featureRows.size()}, {"capacity", index.featureRows.capacity()}, {"itemBytes", sizeof(uint32_t)}}},
            {"postings", {{"size", index.postings.size()}, {"capacity", index.postings.capacity()}, {"itemBytes", sizeof(MapVisualPosting)}}},
            {"postingOffsets", {{"size", index.postingOffsets.size()}, {"capacity", index.postingOffsets.capacity()}, {"itemBytes", sizeof(uint32_t)}}}});
        if (manifest.contains("memoryMinimap")) {
            if (!GlobalVisualLocalizer::Initialize(resources, error)) throw std::runtime_error(error);
            ledger->Record("minimap-ready");
            {
                const auto image = cv::imread((root / manifest.at("memoryMinimap").get<std::string>()).string());
                if (image.empty()) throw std::runtime_error("Ledger minimap image missing");
                if (manifest.contains("memoryFloorScenes")) {
                    cv::Mat normalized;
                    ImageFeatureData features;
                    if (!GlobalVisualLocalizer::PrepareMinimap(image, normalized, features))
                        throw std::runtime_error("No minimap features for floor replay");
                    for (const int scene : manifest.at("memoryFloorScenes").get<std::vector<int>>()) {
                        // Respect the synchronous classifier's idle cadence between votes.
                        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
                        const auto begin = std::chrono::steady_clock::now();
                        LayeredMap::ObserveMinimap(features, scene, 0, 0);
                        const auto elapsed = std::chrono::steady_clock::now() - begin;
                        const auto floor = LayeredMap::Read();
                        const auto scope = LayeredMap::ScopeHint();
                        ledger->Record("floor-vote", {{"scene", scene}, {"floor", floor.floorId},
                            {"active", floor.active}, {"scopeValid", scope.valid}, {"scopeFloor", scope.floorId},
                            {"durationMs", std::chrono::duration<double, std::milli>(elapsed).count()}});
                    }
                }
                for (int iteration = 1; iteration <= 3; ++iteration) {
                    cv::Mat normalized; ImageFeatureData features;
                    if (!GlobalVisualLocalizer::PrepareMinimap(image, normalized, features))
                        throw std::runtime_error("Ledger minimap has no features");
                    VisualLocalizationRequest request;
                    request.sessionId = request.uiGeneration = 1; request.frameId = request.requestId = iteration;
                    request.normalizedMinimap = normalized; request.minimapFeatures = features;
                    if (!GlobalVisualLocalizer::Submit(std::move(request))) throw std::runtime_error("Ledger submit failed");
                    VisualLocalizationResult result; bool received = false;
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
                    while (std::chrono::steady_clock::now() < deadline) {
                        if (GlobalVisualLocalizer::TryTakeLatestResult(result)) { received = true; break; }
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    if (!received) throw std::runtime_error("Ledger minimap timed out");
                    nlohmann::json candidates = nlohmann::json::array();
                    for (const auto& candidate : result.candidates) candidates.push_back(SerializeCandidate(candidate));
                    ledger->Record("minimap-result", {{"iteration", iteration}, {"durationMs", result.totalMilliseconds},
                        {"quality", GlobalVisualLocalizer::QualityName(result.quality)}, {"ambiguous", result.ambiguous},
                        {"searchIncomplete", result.searchIncomplete}, {"candidates", candidates}});
                }
            }
            GlobalVisualLocalizer::CancelPending(); ledger->Record("minimap-cancelled");
            if (!manifest.value("memoryKeepMinimapAlive", false)) {
                GlobalVisualLocalizer::Shutdown(); ledger->Record("minimap-released");
            }
        }
        exitCode = manifest.value("viewport", false)
            ? ReplayViewports(root, manifest, outputPrefix.wstring() + L".report.json", resources, ledger.get()) : 0;
        if (descriptorsMapped) {
            if (!MappedDescriptorStorage::ResidentBytes(resources->map.imgDescriptors, descriptorResident, residentError))
                throw std::runtime_error(residentError);
            ledger->Record("descriptor-storage-after-replay", {{"logicalBytes", resources->map.imgDescriptors.total() * resources->map.imgDescriptors.elemSize()},
                {"residentBytes", descriptorResident}});
        }
        GlobalVisualLocalizer::Shutdown(); ledger->Record("all-localizers-released");
        resources.reset(); RuntimeFeatureRepository::Instance().Shutdown();
        ledger->Record("resources-released");
        LayeredMap::Reset(); ledger->Record("floors-released");
        FrameStorage::Report("memory-ledger-end");
        if (FrameStorage::ActiveAllocator() && FrameStorage::ActiveAllocator()->Read().matLiveBytes != 0)
            throw std::runtime_error("Census allocator chain still has matrix owners after teardown");
        const auto mappedFinal = MappedDescriptorStorage::Read();
        ledger->Record("descriptor-storage-released", {{"bytes", mappedFinal.bytes}, {"mappings", mappedFinal.mappings},
            {"failures", mappedFinal.failures}, {"closeErrors", mappedFinal.closeErrors}});
        if (mappedFinal.bytes || mappedFinal.mappings || mappedFinal.closeErrors)
            throw std::runtime_error("Mapped descriptor ownership did not drain cleanly");
        if (ledger->Live() != 0) throw std::runtime_error("Ledger still has matrix owners after teardown");
    } catch (const std::exception& e) {
        std::cerr << "Memory ledger failed: " << e.what() << '\n'; exitCode = 1;
        MapViewportLocalizer::Shutdown(); GlobalVisualLocalizer::Shutdown();
        RuntimeFeatureRepository::Instance().Shutdown(); LayeredMap::Reset();
        ledger->Record("failed-after-cleanup", {{"error", e.what()}});
    }
    cv::Mat::setDefaultAllocator(ledger->Base());
    // A failing probe may have static Mat owners. Keep their allocator alive
    // until process exit rather than introduce a dangling allocator pointer.
    if (ledger->Live() != 0) (void)ledger.release();
    return exitCode;
}

#include "../../tests/ResourceSessionTests.h"

int RunVideoReplay(const std::filesystem::path&, const std::filesystem::path&, const std::filesystem::path&);

int wmain(int argumentCount, wchar_t** arguments) {
    if (argumentCount == 5 && std::wstring(arguments[1]) == L"--video-replay")
        return RunVideoReplay(arguments[2], arguments[3], arguments[4]);
    if (argumentCount == 3 && (std::wstring(arguments[1]) == L"--check-resource-sessions" ||
        std::wstring(arguments[1]) == L"--check-snapshot-sessions"))
        return ResourceSessionTests::Run(arguments[2], std::wstring(arguments[1]) == L"--check-snapshot-sessions");
    if (argumentCount == 4 && std::wstring(arguments[1]) == L"--dense-memory") {
        // The production tile cache is process-static. Its allocator deliberately
        // outlives main so cached Mats can still be destroyed safely at exit.
        auto* ledger = new MatMemoryLedger(arguments[3]);
        cv::Mat::setDefaultAllocator(ledger);
        try {
            ledger->Record("dense-baseline");
            const std::filesystem::path root(arguments[2]);
            std::vector<std::filesystem::path> paths;
            for (const auto& entry : std::filesystem::directory_iterator(root / "8"))
                if (entry.is_regular_file() && entry.path().extension() == ".png") paths.push_back(entry.path());
            std::sort(paths.begin(), paths.end());
            if (paths.size() < 64) throw std::runtime_error("Dense probe requires 64 real World tiles");
            {
                cv::Mat query(184, 184, CV_8U, cv::Scalar(127));
                const auto* scene = Scene::Find(1);
                if (!scene) throw std::runtime_error("Dense probe World scene unavailable");
                for (int pass = 0; pass < 3; ++pass) {
                    for (int i = 0; i < 64; ++i) {
                        auto stem = paths[i].stem().string(); std::replace(stem.begin(), stem.end(), '_', ' ');
                        std::istringstream coordinates(stem); int state = 0, x = 0, y = 0;
                        if (!(coordinates >> state >> x >> y) || state != 8) throw std::runtime_error("Dense tile coordinate invalid");
                        const cv::Point2d prior(scene->originX + (x - .5) * 850.0 * scene->scale,
                            scene->originY + (.5 - y) * 850.0 * scene->scale);
                        const auto result = DenseMapConfirmer::Confirm(query, 1, prior, 1.0, root);
                        if (!result.available) throw std::runtime_error("Dense tile confirmation unavailable: " + result.detail);
                        if (i == 0 || i == 15 || i == 31 || i == 47 || i == 63)
                            ledger->Record("dense-cache", {{"pass", pass}, {"tilesVisited", i + 1}, {"accepted", result.accepted}});
                    }
                }
            }
            ledger->Record("dense-query-released");
            cv::Mat::setDefaultAllocator(ledger->Base());
            return 0;
        } catch (const std::exception& e) {
            std::cerr << "Dense memory probe failed: " << e.what() << '\n';
            cv::Mat::setDefaultAllocator(ledger->Base()); return 1;
        }
    }
    if (argumentCount == 5 && std::wstring(arguments[1]) == L"--memory-ledger")
        return MeasureMemoryLedger(arguments[2], arguments[3], arguments[4]);
    if (argumentCount == 3 && std::wstring(arguments[1]) == L"--subset-memory") {
        try {
            const auto memory = [](const char* stage) {
                PROCESS_MEMORY_COUNTERS_EX c{}; c.cb = sizeof(c);
                if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof(c)))
                    throw std::runtime_error("Subset probe memory query failed");
                std::cout << nlohmann::json{{"stage", stage}, {"wsBytes", c.WorkingSetSize},
                    {"privateBytes", c.PrivateUsage}, {"peakWsBytes", c.PeakWorkingSetSize}}.dump() << std::endl;
            };
            memory("baseline");
            ImageFeatureData source;
            std::string error;
            if (!FeatureBinaryCodec::Load(arguments[2], source, error, nullptr, nullptr, true))
                throw std::runtime_error(error);
            memory("source-ready");
            std::vector<uint32_t> rows(source.imgKeypoints.size());
            std::iota(rows.begin(), rows.end(), uint32_t{});
            for (int iteration = 0; iteration < 3; ++iteration) {
                const auto start = std::chrono::steady_clock::now();
                {
                    const auto subset = UniqueFeatureSubset(source, rows);
                    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                    memory("subset-ready");
                    // Hash all output bytes/order, outside the measured preparation time.
                    uint64_t hash = 14695981039346656037ull;
                    const auto add = [&](const unsigned char* bytes, size_t count) {
                        for (size_t i = 0; i < count; ++i) { hash ^= bytes[i]; hash *= 1099511628211ull; }
                    };
                    for (const auto& keypoint : subset.imgKeypoints) {
                        add(reinterpret_cast<const unsigned char*>(&keypoint.pt.x), sizeof(float));
                        add(reinterpret_cast<const unsigned char*>(&keypoint.pt.y), sizeof(float));
                    }
                    for (int row = 0; row < subset.imgDescriptors.rows; ++row)
                        add(subset.imgDescriptors.ptr(row), subset.imgDescriptors.cols * sizeof(float));
                    std::cout << nlohmann::json{{"iteration", iteration}, {"inputRows", rows.size()},
                        {"uniqueRows", subset.imgKeypoints.size()}, {"outputHash", hash}, {"durationMs", ms}}.dump() << std::endl;
                }
                memory("subset-released");
            }
            source.Release(); memory("source-released"); return 0;
        } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    }
    if (argumentCount == 7 && std::wstring(arguments[1]) == L"--tracking-memory") {
        try {
            return MeasureMinimapMemory(arguments[2], arguments[3], L"tracking", std::stoi(arguments[4]),
                Coordinate{std::stod(arguments[5]), std::stod(arguments[6])});
        } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    }
    if (argumentCount == 5 && std::wstring(arguments[1]) == L"--minimap-memory")
        return MeasureMinimapMemory(arguments[2], arguments[3], arguments[4]);
    if (argumentCount == 2 && std::wstring(arguments[1]) == L"--scene-self-test") return RunMultiSceneViewportTests();
    if (argumentCount == 3 && std::wstring(arguments[1]) == L"--check-minimap-preparation")
        return TestMinimapPreparation(arguments[2]);
    if (argumentCount == 3 && std::wstring(arguments[1]) == L"--viewport-storage")
        return MeasureViewportCost(std::filesystem::path(arguments[2]), 0, true);
    if (argumentCount >= 3 && std::wstring(arguments[1]) == L"--viewport-cost") {
        const int sceneId = argumentCount >= 4 ? std::stoi(arguments[3]) : Scene::SceneNameToId("World");
        return MeasureViewportCost(std::filesystem::path(arguments[2]), sceneId);
    }
    if (argumentCount >= 3 && std::wstring(arguments[1]) == L"--ranking-check") {
        const int sceneId = argumentCount >= 4 ? std::stoi(arguments[3]) : Scene::SceneNameToId("World");
        const int querySize = argumentCount >= 5 ? std::stoi(arguments[4]) : 3000;
        return CheckSceneRanking(std::filesystem::path(arguments[2]), sceneId, querySize);
    }
    if (argumentCount >= 3 && std::wstring(arguments[1]) == L"--ranking-sweep") {
        const int sceneId = argumentCount >= 4 ? std::stoi(arguments[3]) : Scene::SceneNameToId("World");
        const int querySize = argumentCount >= 5 ? std::stoi(arguments[4]) : 3000;
        return SweepSceneRanking(std::filesystem::path(arguments[2]), sceneId, querySize);
    }
    if (argumentCount >= 4 && std::wstring(arguments[1]) == L"--ranking-image") {
        const int width = argumentCount >= 5 ? std::stoi(arguments[4]) : 2560;
        const int height = argumentCount >= 6 ? std::stoi(arguments[5]) : 1440;
        return CheckRankingOnImage(std::filesystem::path(arguments[2]),
            std::filesystem::path(arguments[3]), width, height);
    }
    if (argumentCount >= 3 && std::wstring(arguments[1]) == L"--ui-probe") {
        const int width = argumentCount >= 4 ? std::stoi(arguments[3]) : 0;
        const int height = argumentCount >= 5 ? std::stoi(arguments[4]) : 0;
        return CheckUiProbes(std::filesystem::path(arguments[2]), width, height);
    }
    if (argumentCount != 4) {
        std::wcerr << L"Usage: IMaoVisualRegression <repo-root> <manifest.json> <report.json>\n";
        return 2;
    }
    const std::filesystem::path repositoryRoot(arguments[1]);
    const std::filesystem::path manifestPath(arguments[2]);
    const std::filesystem::path reportPath(arguments[3]);
    std::ifstream manifestFile(manifestPath);
    if (!manifestFile) {
        std::cerr << "Visual regression manifest cannot be opened.\n";
        return 1;
    }
    const auto manifest = nlohmann::json::parse(manifestFile);
    if (!manifest.contains("samples") || !manifest.at("samples").is_array() || manifest.at("samples").empty()) {
        std::cerr << "Visual regression requires a non-empty sample list.\n";
        return 2;
    }
    std::string error;
    const auto loadStart = std::chrono::steady_clock::now();
    const auto workingSetBeforeLoad = WorkingSetBytes();
    std::shared_ptr<const RuntimeFeatureResources> resources;
    if (manifest.contains("resourceSnapshot")) {
        if (manifest.contains("diagnosticPacks")) {
            std::cerr << "Runtime snapshots cannot be mixed with diagnostic packs.\n";
            return 2;
        }
        nlohmann::json snapshot;
        if (!ResourceSnapshotValidation::ReadAndValidate(
                ResourceSnapshotContext::Path(manifest.at("resourceSnapshot").get<std::string>()), snapshot, error)) {
            std::cerr << "Invalid runtime snapshot: " << error << '\n';
            return 1;
        }
        ResourceSnapshotContext::Initialize(std::move(snapshot));
        RuntimeFeatureRepository::Instance().BeginPreload(ResourceSnapshotContext::BaselineRoot());
        resources = RuntimeFeatureRepository::Instance().AwaitReady(error);
    } else if (manifest.contains("diagnosticPacks")) {
        resources = LoadResources(repositoryRoot, error,
            manifest.at("diagnosticPacks").get<std::vector<std::string>>());
    } else {
        // The repository's own Assets, the same loader the probes and the product use. The staging
        // path above is the only one that still wants LoadResources: it exists to read a fixture's
        // own feature binaries. Everything else - every manifest under Tests/VisualLocalization -
        // was written against the base atlas, which has since been retired, so LoadResources could
        // only ever answer "feature binary cannot be opened: Map_features.imf". That is why the
        // viewport replay had quietly stopped being runnable at all.
        RuntimeFeatureRepository::Instance().BeginPreload(repositoryRoot / "Assets");
        resources = RuntimeFeatureRepository::Instance().AwaitReady(error);
    }
    if (!resources) {
        std::cerr << "Visual resources failed to load: " << error << '\n';
        return 1;
    }
    if (manifest.value("viewport", false)) return ReplayViewports(repositoryRoot, manifest, reportPath, resources);
    if (manifest.value("recoverySequence", false)) return ReplayRecoverySequence(repositoryRoot, manifest, reportPath, resources);
    const double resourceLoadMilliseconds = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - loadStart).count();
    const auto workingSetAfterLoad = WorkingSetBytes();
    std::vector<VisualMapHint> beacons;
    if (manifest.contains("sparseTiles")) {
        beacons = MinimapBeaconHints([](int scene) {
            const auto path = ResourceSnapshotContext::MapDataRoot() / "runtime" /
                ("itemsData_" + Scene::SceneIdToName(scene) + ".json");
            std::ifstream input(path);
            if (!input) throw std::runtime_error("Missing runtime markers");
            nlohmann::json metadata;
            return MarkerCatalog::Read(input, scene, Scene::Find(scene)->kuroStateId, metadata);
        });
    }
    if (!GlobalVisualLocalizer::Initialize(resources, error, beacons)) {
        std::cerr << "Visual localizer failed to initialize: " << error << '\n';
        return 1;
    }

    if (manifest.contains("sparseTiles")) {
        int status = 1;
        try {
            status = SparseTerrainReplay::Run(manifest, reportPath);
        } catch (const std::exception& e) {
            std::cerr << "Sparse terrain replay failed: " << e.what() << '\n';
        }
        GlobalVisualLocalizer::Shutdown();
        return status;
    }
    const int requiredPublications = static_cast<int>(std::count_if(manifest.at("samples").begin(), manifest.at("samples").end(),
        [](const auto& sample) { return sample.value("mustPublish", false); }));
    int requiredPublished = 0, latencyViolations = 0;
    int processed = 0;
    int missing = 0;
    int featureless = 0;
    int labeled = 0;
    int strong = 0;
    int labeledStrong = 0;
    int strongCorrect = 0;
    int rawStrong = 0;
    int labeledRawStrong = 0;
    int rawStrongCorrect = 0;
    int finalAccepted = 0;
    int labeledAccepted = 0;
    int unlabeledAccepted = 0;
    int finalAcceptedCorrect = 0;
    int falseAccepted = 0;
    int ambiguous = 0;
    std::vector<double> coarseTimes;
    std::vector<double> verificationTimes;
    std::vector<double> totalTimes;
    std::vector<double> acceptedTotalTimes;
    std::vector<double> preparationTimes;
    std::vector<double> localTrackingTimes;
    // This mirrors App's publisher policy: a Strong global result is a good
    // candidate, not a one-frame position.  Only a current OCR-bounded result
    // may publish immediately; all other global candidates need a consistent
    // next frame.
    std::unordered_map<std::string, RegionRecovery> regions;
    std::unordered_map<std::string, PendingMarginal> pendingConfirmations;
    nlohmann::json samples = nlohmann::json::array();
    std::uint64_t frameId = 0;

    for (const auto& sample : manifest.at("samples")) {
        ++frameId;
        const auto imagePath = repositoryRoot / sample.at("image").get<std::string>();
        const auto loadedImage = cv::imread(imagePath.string(), cv::IMREAD_UNCHANGED);
        if (loadedImage.empty()) {
            ++missing;
            continue;
        }
        cv::Mat sampleImage = loadedImage;
        if (sample.value("fullSnapshot", false)) {
            Coordinate minimapBottomPoint;
            const RECT clientRect{ 0, 0, sampleImage.cols, sampleImage.rows };
            sampleImage = ImageProcessing::CropToMinMapAreaImg(sampleImage, clientRect, minimapBottomPoint);
        }
        const auto image = ApplyTransform(sampleImage, sample);
        cv::Mat trustedReference;
        if (sample.contains("trustedReferenceImage") && !sample.at("trustedReferenceImage").is_null()) {
            const auto referencePath = repositoryRoot /
                sample.at("trustedReferenceImage").get<std::string>();
            cv::Mat referenceImage = cv::imread(referencePath.string(), cv::IMREAD_UNCHANGED);
            if (!referenceImage.empty()) {
                if (sample.value("trustedReferenceFullSnapshot", false)) {
                    Coordinate minimapBottomPoint;
                    const RECT clientRect{ 0, 0, referenceImage.cols, referenceImage.rows };
                    referenceImage = ImageProcessing::CropToMinMapAreaImg(referenceImage, clientRect,
                        minimapBottomPoint);
                }
                if (!referenceImage.empty()) {
                    cv::resize(referenceImage, trustedReference, cv::Size(184, 184), 0.0, 0.0,
                        cv::INTER_AREA);
                }
            }
        }
        ++processed;
        cv::Mat normalized;
        ImageFeatureData features;
        MinimapFeatureDiagnostics minimapDiagnostics;
        const auto preparationStart = std::chrono::steady_clock::now();
        // A fixture can supply the previous trusted minimap frame, exercising
        // the same dynamic-region rejection used by the runtime. Independent
        // samples intentionally use the fixed player/heading exclusion only.
        if (!GlobalVisualLocalizer::PrepareMinimap(image, normalized, features,
                trustedReference.empty() ? nullptr : &trustedReference, &minimapDiagnostics)) {
            ++featureless;
            samples.push_back({
                {"id", sample.at("id")}, {"image", sample.at("image")},
                {"labeled", sample.contains("expected") && !sample.at("expected").is_null()},
                {"mustReject", sample.value("mustReject", false)}, {"featureless", true},
                {"quality", "Rejected"}, {"published", false}, {"correct", sample.value("mustReject", false)}
            });
            continue;
        }
        const double preparationMilliseconds = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - preparationStart).count();
        preparationTimes.push_back(preparationMilliseconds);
        VisualLocalizationRequest request;
        request.sessionId = 1;
        request.uiGeneration = 1;
        request.frameId = frameId;
        request.requestId = frameId;
        request.normalizedMinimap = normalized;
        request.minimapFeatures = features;
        if (sample.contains("worldHint") && !sample.at("worldHint").is_null()) {
            const auto& worldHint = sample.at("worldHint");
            const int hintSceneId = sample.value("hintSceneId", 1);
            const Coordinate worldCoordinate{
                worldHint.at("x").get<double>(), worldHint.at("y").get<double>() };
            if (sample.value("projectAllScenes", false)) {
                // Mirror the live OCR search without telling the matcher which scene is correct.
                for (int scene : Scene::sceneIds) {
                    if (Scene::IsRuntimeApproved(scene))
                        request.ocrHints.push_back({scene, MapCoordinate::IdentifyCoorToImgMapCoord(worldCoordinate, scene)});
                }
            } else {
                request.ocrHints.push_back({ hintSceneId,
                    MapCoordinate::IdentifyCoorToImgMapCoord(worldCoordinate, hintSceneId) });
            }
            request.requireOcrHint = true;
        }
        nlohmann::json regionProbe;
        if (sample.contains("namedRegion")) {
            const auto id = sample.at("namedRegion").get<int>();
            const auto prior = std::find_if(request.ocrHints.begin(), request.ocrHints.end(),
                [id](const auto& h) { return h.sceneId == id; });
            if (prior == request.ocrHints.end()) {
                std::cerr << "No projection on the named plane at frame " << frameId << '\n';
                GlobalVisualLocalizer::Shutdown(); return 1;
            }
            auto [it, inserted] = regions.try_emplace(sample.at("session").get<std::string>());
            auto& probe = it->second;
            const auto at = RegionRecovery::Clock::time_point{} + std::chrono::milliseconds(frameId * 400);
            if (inserted) probe.Name(id, at);
            if (!probe.Offer({1, frameId, at, *prior}, at) || !probe.Take(1, frameId, at, at)) {
                std::cerr << "Region probe not scheduled at frame " << frameId << '\n';
                GlobalVisualLocalizer::Shutdown(); return 1;
            }
            const auto started = RegionRecovery::Clock::now();
            const auto match = GlobalVisualLocalizer::ProbeRegion(normalized, features, *prior);
            const auto elapsed = RegionRecovery::Clock::now() - started;
            regionProbe = {{"matched", RegionRecovery::Supported(match, *prior)},
                {"confirmed", probe.Verify(match, at + elapsed)}, {"inliers", match.inlierCount},
                {"x", match.mapCenter.x}, {"y", match.mapCenter.y},
                {"ms", std::chrono::duration<double, std::milli>(elapsed).count()}};
        }
        if (sample.value("cancelBeforeSubmit", false)) {
            auto obsolete = request;
            obsolete.sessionId = 9999; obsolete.requestId = 9999;
            obsolete.minimapFeatures.imgDescriptors = request.minimapFeatures.imgDescriptors.clone();
            cv::RNG random(20260907);
            random.fill(obsolete.minimapFeatures.imgDescriptors, cv::RNG::UNIFORM, 0.0, 1.0);
            if (!GlobalVisualLocalizer::Submit(std::move(obsolete))) return 1;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            GlobalVisualLocalizer::CancelPending();
            VisualLocalizationResult cancelled;
            if (GlobalVisualLocalizer::TryTakeLatestResult(cancelled)) {
                std::cerr << "Cancelled request remained visible.\n";
                GlobalVisualLocalizer::Shutdown(); return 1;
            }
        }
        if (!GlobalVisualLocalizer::Submit(std::move(request))) {
            std::cerr << "Visual request submission failed.\n";
            GlobalVisualLocalizer::Shutdown();
            return 1;
        }

        VisualLocalizationResult result;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        bool received = false;
        while (std::chrono::steady_clock::now() < deadline) {
            if (GlobalVisualLocalizer::TryTakeLatestResult(result)) {
                if (result.frameId != frameId || result.requestId != frameId || result.sessionId != 1) {
                    std::cerr << "Obsolete request published after cancellation or replacement.\n";
                    GlobalVisualLocalizer::Shutdown(); return 1;
                }
                received = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!received) {
            std::cerr << "Visual request timed out at frame " << frameId << ".\n";
            GlobalVisualLocalizer::Shutdown();
            return 1;
        }
        coarseTimes.push_back(result.coarseMilliseconds);
        verificationTimes.push_back(result.verificationMilliseconds);
        totalTimes.push_back(result.totalMilliseconds);
        const double sampleBudget = sample.value("maxSearchMilliseconds", 0.0);
        if (sampleBudget > 0.0 && result.totalMilliseconds > sampleBudget) ++latencyViolations;
        if (result.ambiguous) ++ambiguous;
        double localTrackingMilliseconds = 0.0;
        bool localTrackingAccepted = false;
        VisualLocalizationCandidate localTrackingCandidate;
        if (!result.ambiguous && !result.candidates.empty() &&
            result.quality != VisualLocalizationQuality::Rejected) {
            const auto trackingStart = std::chrono::steady_clock::now();
            // App revalidates every global candidate before publication. Test
            // the same nearby path, including fixed-scale translation votes.
            localTrackingAccepted = GlobalVisualLocalizer::TrackNearby(normalized, features,
                result.candidates.front().sceneId, result.candidates.front().mapCenter, 64.0,
                localTrackingCandidate);
            localTrackingMilliseconds = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - trackingStart).count();
            localTrackingTimes.push_back(localTrackingMilliseconds);
        }

        const bool hasExpected = sample.contains("expected") && !sample.at("expected").is_null();
        const bool mustReject = sample.value("mustReject", false);
        const bool requiresOcrHintVerification = sample.value("requiresOcrHintVerification", false);
        int expectedScene = 0;
        Coordinate expected;
        double tolerance = 24.0;
        if (hasExpected) {
            ++labeled;
            const auto& expectedJson = sample.at("expected");
            expectedScene = expectedJson.at("sceneId").get<int>();
            expected.x = expectedJson.at("mapX").get<double>();
            expected.y = expectedJson.at("mapY").get<double>();
            tolerance = expectedJson.value("tolerance", 24.0);
        }

        double localTrackingErrorDistance = 0.0;
        bool localTrackingCorrect = false;
        if (hasExpected && localTrackingAccepted) {
            localTrackingErrorDistance = Distance(localTrackingCandidate.mapCenter, expected);
            localTrackingCorrect = localTrackingCandidate.sceneId == expectedScene &&
                localTrackingErrorDistance <= tolerance;
        }

        const VisualLocalizationCandidate* published = nullptr;
        bool requiresSecondFrame = false;
        const std::string session = sample.value("session", std::string{});
        if (!result.ambiguous && !result.candidates.empty() &&
            (result.quality == VisualLocalizationQuality::Strong ||
                result.quality == VisualLocalizationQuality::Marginal) &&
            localTrackingAccepted && HasReacquisitionSupport(localTrackingCandidate.affineEstimated,
                localTrackingCandidate.inlierCount, localTrackingCandidate.inlierRatio,
                localTrackingCandidate.coveredQuadrants)) {
            localTrackingCandidate.ocrHintMatched = result.candidates.front().ocrHintMatched;
            const auto& candidate = localTrackingCandidate;
            const bool isStrong = candidate.quality == VisualLocalizationQuality::Strong;
            if (isStrong) ++rawStrong;
            // OCR selects a search region only. Every recovery requires a
            // second captured frame, including Strong OCR-bounded geometry.
            requiresSecondFrame = true;
            {
                const auto previous = pendingConfirmations.find(session);
                if (previous != pendingConfirmations.end() && previous->second.frameId + 1 == frameId &&
                    previous->second.candidate.sceneId == candidate.sceneId &&
                    Distance(previous->second.candidate.mapCenter, candidate.mapCenter) <= 12.0) {
                    published = &candidate;
                    pendingConfirmations.erase(previous);
                }
                else {
                    pendingConfirmations[session] = { frameId, candidate };
                }
            }
        }
        else {
            pendingConfirmations.erase(session);
        }

        bool correct = false;
        double errorDistance = 0.0;
        if (published != nullptr) {
            ++finalAccepted;
            acceptedTotalTimes.push_back(result.totalMilliseconds);
            if (hasExpected) {
                ++labeledAccepted;
                errorDistance = Distance(published->mapCenter, expected);
                correct = published->sceneId == expectedScene && errorDistance <= tolerance;
                if (correct) ++finalAcceptedCorrect;
                else ++falseAccepted;
            }
            else {
                ++unlabeledAccepted;
            }
            if (mustReject) ++falseAccepted;
            if (requiresOcrHintVerification && !published->ocrHintMatched) ++falseAccepted;
        }
        if (hasExpected && result.quality == VisualLocalizationQuality::Strong &&
            !result.ambiguous && !result.candidates.empty()) {
            ++labeledRawStrong;
            const auto& top = result.candidates.front();
            if (top.sceneId == expectedScene && Distance(top.mapCenter, expected) <= tolerance) ++rawStrongCorrect;
        }
        if (sample.value("mustPublish", false) && published != nullptr && correct) ++requiredPublished;
        if (published != nullptr && result.quality == VisualLocalizationQuality::Strong) {
            ++strong;
            if (hasExpected) {
                ++labeledStrong;
                if (published->sceneId == expectedScene && Distance(published->mapCenter, expected) <= tolerance) {
                    ++strongCorrect;
                }
            }
        }

        nlohmann::json candidates = nlohmann::json::array();
        for (const auto& candidate : result.candidates) candidates.push_back(SerializeCandidate(candidate));
        samples.push_back({
            {"id", sample.at("id")}, {"image", sample.at("image")},
            {"labeled", hasExpected}, {"mustReject", mustReject},
            {"requiresOcrHintVerification", requiresOcrHintVerification},
            {"quality", GlobalVisualLocalizer::QualityName(result.quality)},
            {"ambiguous", result.ambiguous}, {"searchIncomplete", result.searchIncomplete},
            {"recoveryAngle", result.recoveryAngle}, {"cancellationVerified", sample.value("cancelBeforeSubmit", false)}, {"published", published != nullptr},
            {"requiresSecondFrame", requiresSecondFrame}, {"correct", correct},
            {"errorDistance", errorDistance}, {"coarseMilliseconds", result.coarseMilliseconds},
            {"preparationMilliseconds", preparationMilliseconds},
            {"minimapRawKeypoints", minimapDiagnostics.rawKeypointCount},
            {"minimapAdaptivePlayerMaskApplied", minimapDiagnostics.adaptivePlayerMaskApplied},
            {"minimapRetainedKeypoints", minimapDiagnostics.retainedKeypointCount},
            {"minimapDynamicMaskPercent", minimapDiagnostics.dynamicMaskPercent},
            {"minimapTemporalMaskApplied", minimapDiagnostics.temporalMaskApplied},
            {"verificationMilliseconds", result.verificationMilliseconds},
            {"coarseCandidateCount", result.coarseCandidateCount},
            {"usedReadoutWindow", result.usedReadoutWindow}, {"regionProbe",regionProbe},
            {"bestMutualMatchCount", result.bestMutualMatchCount},
            {"bestInlierCount", result.bestInlierCount},
            {"bestObservedScale", result.bestObservedScale},
            {"bestAffineEstimated", result.bestAffineEstimated},
            {"bestScaleWithinExpectedRange", result.bestScaleWithinExpectedRange},
            {"bestRetrievalScore", result.bestRetrievalScore},
            {"totalMilliseconds", result.totalMilliseconds},
            {"localTrackingMilliseconds", localTrackingMilliseconds},
            {"localTrackingAccepted", localTrackingAccepted},
            {"localTrackingMapX", localTrackingCandidate.mapCenter.x},
            {"localTrackingMapY", localTrackingCandidate.mapCenter.y},
            {"localTrackingErrorDistance", localTrackingErrorDistance},
            {"localTrackingCorrect", localTrackingCorrect}, {"candidates", candidates}
        });
    }
    GlobalVisualLocalizer::Shutdown();

    const double acceptedGlobalP95 = Percentile(acceptedTotalTimes, 0.95);
    const double localTrackingP95 = Percentile(localTrackingTimes, 0.95);
    const double acceptedStrongPrecision = labeledStrong > 0
        ? static_cast<double>(strongCorrect) / labeledStrong : 0.0;
    const double rawStrongPrecision = labeledRawStrong > 0
        ? static_cast<double>(rawStrongCorrect) / labeledRawStrong : 0.0;
    // Publication is intentionally allowed for a Marginal candidate only
    // after an independent second frame confirms it.  Evaluate the safety of
    // that actual publication policy rather than requiring every accepted
    // result to originate from a one-frame Strong estimate.
    const double acceptedPrecision = labeledAccepted > 0
        ? static_cast<double>(finalAcceptedCorrect) / labeledAccepted
        : (labeled == 0 ? 1.0 : 0.0);
    const bool acceptancePassed = missing == 0 && processed > 0 && labeled > 0 &&
        requiredPublished == requiredPublications && latencyViolations == 0 &&
        falseAccepted == 0 && acceptedPrecision >= 0.95 &&
        acceptedGlobalP95 <= 250.0 && localTrackingP95 <= 50.0;
    const nlohmann::json report = {
        {"diagnosticOnly", manifest.contains("diagnosticPacks")},
        {"requiredPublications", requiredPublications}, {"requiredPublished", requiredPublished},
        {"latencyViolations", latencyViolations},
        {"processed", processed}, {"missing", missing}, {"featureless", featureless},
        {"labeled", labeled}, {"strong", strong}, {"labeledStrong", labeledStrong},
        {"strongCorrect", strongCorrect},
        {"strongPrecision", acceptedStrongPrecision},
        {"rawStrong", rawStrong}, {"labeledRawStrong", labeledRawStrong},
        {"rawStrongCorrect", rawStrongCorrect},
        {"rawStrongPrecision", rawStrongPrecision},
        {"acceptedPrecision", acceptedPrecision},
        {"acceptancePassed", acceptancePassed},
        {"finalAccepted", finalAccepted}, {"labeledAccepted", labeledAccepted},
        {"unlabeledAccepted", unlabeledAccepted}, {"finalAcceptedCorrect", finalAcceptedCorrect},
        {"falseAccepted", falseAccepted}, {"ambiguousRejected", ambiguous},
        {"resourceLoadMilliseconds", resourceLoadMilliseconds},
        {"additionalWorkingSetBytes", workingSetAfterLoad >= workingSetBeforeLoad
            ? workingSetAfterLoad - workingSetBeforeLoad : 0},
        {"preparationP50Milliseconds", Percentile(preparationTimes, 0.50)},
        {"preparationP95Milliseconds", Percentile(preparationTimes, 0.95)},
        {"coarseP50Milliseconds", Percentile(coarseTimes, 0.50)},
        {"coarseP95Milliseconds", Percentile(coarseTimes, 0.95)},
        {"verificationP50Milliseconds", Percentile(verificationTimes, 0.50)},
        {"verificationP95Milliseconds", Percentile(verificationTimes, 0.95)},
        {"globalP50Milliseconds", Percentile(totalTimes, 0.50)},
        {"globalP95Milliseconds", Percentile(totalTimes, 0.95)},
        {"acceptedGlobalP95Milliseconds", acceptedGlobalP95},
        {"localTrackingP50Milliseconds", Percentile(localTrackingTimes, 0.50)},
        {"localTrackingP95Milliseconds", localTrackingP95},
        {"samples", samples}
    };
    std::filesystem::create_directories(reportPath.parent_path());
    std::ofstream output(reportPath);
    output << report.dump(2) << '\n';
    std::cout << report.dump(2) << '\n';
    return acceptancePassed ? 0 : 3;
}
