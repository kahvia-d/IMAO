#include "../Runtime/UiLanguage.h"
#include "LegacyFeatureExclusions.h"
#include "RuntimeFeatureRepository.h"
#include "Match/AppendFeatureBatch.h"
#include "Match/MappedDescriptorStorage.h"
#include "../Runtime/FrameStorageTrace.h"

#include "CandidateFeaturePack.h"
#include "KuroTileFeaturePack.h"
#include "Processing/FeatureBinaryCodec.h"
#include "Processing/FeatureProcessing.h"
#include "VisualIndex/MapVisualIndex.h"
#include "../Diagnostics/Diagnostics.h"
#include "../Runtime/ThreadPriority.h"
#include "../Runtime/TextEncoding.h"
#include "../Runtime/RuntimeStatus.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <map>

namespace {
long long ElapsedMilliseconds(const std::chrono::steady_clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
}

// Tile-only layouts can write one verified shard at a time. Legacy atlases,
// heterogeneous descriptor types and unavailable temporary storage retain the
// ordinary merge path, including its conversion and heap fallback rules.
std::vector<KuroTileFeaturePackStatus> LoadRuntimeTiles(const std::string& root, bool stream,
    std::stop_token stopToken, ImageFeatureData& combined) {
    if (stream) {
        MappedDescriptorStorage::Batch batch;
        ImageFeatureData staged;
        size_t totalRows = 0;
        std::string fallback;
        auto packs = KuroTileFeaturePack::LoadRegistered(root, true, [&](KuroTileFeaturePackStatus& pack) {
            if (stopToken.stop_requested()) throw std::runtime_error("feature preload cancelled");
            if (!pack.loaded || !pack.runtimeApproved || !fallback.empty()) return;
            auto& source = pack.featureData;
            if (source.imgKeypoints.size() > static_cast<size_t>((std::numeric_limits<int>::max)()) -
                totalRows) throw std::runtime_error("tile descriptor row count overflow");
            if (!batch.Append(source.imgDescriptors, fallback)) return;
            const auto base = static_cast<int>(totalRows);
            for (const auto& encoding : source.descriptorEncoding)
                staged.descriptorEncoding.push_back({base + encoding.endRow, encoding.scale, encoding.offset});
            totalRows += source.imgKeypoints.size();
            source.imgDescriptors.release();
        });
        if (fallback.empty() && !totalRows) return packs;
        if (fallback.empty() && batch.Finish(staged.imgDescriptors, fallback)) {
            // Grow once at the exact final size. These keypoints stay resident
            // for the lifetime of the shared retrieval index.
            staged.imgKeypoints.reserve(totalRows);
            for (auto& pack : packs) {
                if (!pack.loaded || !pack.runtimeApproved) continue;
                auto& points = pack.featureData.imgKeypoints;
                staged.imgKeypoints.insert(staged.imgKeypoints.end(), points.begin(), points.end());
                pack.featureData.Release();
            }
            combined = std::move(staged);
            return packs;
        }
        // Never publish incomplete storage. Re-read the local packs through
        // the same integrity checks after releasing this attempt's owners.
        Diagnostics::Record("descriptor-stream-fallback", "mode=local-batch error=" + fallback);
    }
    return KuroTileFeaturePack::LoadRegistered(root, true);
}

bool MergeVisualShard(MapVisualIndex& base, const MapVisualIndex& shard,
    std::uint32_t featureRowBase, std::string& error) {
    // Every shard is built against the one shared vocabulary, so the first shard of a layout
    // that selects no base index supplies both the words and their identity. Without this a
    // base-less snapshot could never merge a pack and visual locating would stay disabled.
    if (base.vocabulary.empty()) {
        base.vocabulary = shard.vocabulary.clone();
        base.vocabularySha256 = shard.vocabularySha256;
    }
    if (base.vocabularySha256 != shard.vocabularySha256 ||
        base.vocabulary.size() != shard.vocabulary.size()) {
        error = "optional visual shard vocabulary does not match the base index";
        return false;
    }
    const auto tileBase = static_cast<std::uint32_t>(base.tiles.size());
    const auto histogramBase = static_cast<std::uint32_t>(base.histograms.size());
    const auto storedRowBase = static_cast<std::uint32_t>(base.featureRows.size());
    if (static_cast<std::uint64_t>(featureRowBase) + shard.featureCount >
        std::numeric_limits<std::uint32_t>::max()) {
        error = "optional visual shard feature row offset overflow";
        return false;
    }
    base.tiles.reserve(base.tiles.size() + shard.tiles.size());
    base.histograms.reserve(base.histograms.size() + shard.histograms.size());
    base.featureRows.reserve(base.featureRows.size() + shard.featureRows.size());
    base.postings.reserve(base.postings.size() + shard.postings.size());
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
    base.featureCount += shard.featureCount;
    return true;
}

bool FinalizeMergedVisualIndex(MapVisualIndex& index, std::string& error) {
    std::sort(index.postings.begin(), index.postings.end(), [](const auto& left, const auto& right) {
        if (left.wordId != right.wordId) return left.wordId < right.wordId;
        return left.tileIndex < right.tileIndex;
    });
    return MapVisualIndexCodec::BuildPostingOffsets(index, error);
}


}

RuntimeFeatureRepository& RuntimeFeatureRepository::Instance() {
    static RuntimeFeatureRepository repository;
    return repository;
}

RuntimeFeatureRepository::~RuntimeFeatureRepository() {
    Shutdown();
}

void RuntimeFeatureRepository::BeginPreload(const std::filesystem::path& assetRoot) {
    std::scoped_lock lock(mutex_);
    if (started_) return;
    started_ = true;
    completed_ = false;
    error_.clear();
    preloadThread_ = std::jthread([this, assetRoot](std::stop_token stopToken) {
        FrameStorage::Scope owner(FrameStorage::Origin::ResourceLoad);
        Load(stopToken, assetRoot);
    });
    ThreadPriority::MakeBackground(preloadThread_);
}

std::shared_ptr<const RuntimeFeatureResources> RuntimeFeatureRepository::AwaitReady(std::string& error) {
    std::unique_lock lock(mutex_);
    condition_.wait(lock, [this] { return completed_; });
    error = error_;
    return resources_;
}

bool RuntimeFeatureRepository::IsReady() const {
    std::scoped_lock lock(mutex_);
    return completed_ && resources_ != nullptr;
}

void RuntimeFeatureRepository::ReleaseSessionPages() {
    std::string status;
    {
        // Prevent AwaitReady from obtaining another reference between the
        // exclusivity check and the view replacement. Keep resources ready.
        std::scoped_lock lock(mutex_);
        if (!resources_) status = "skipped=not-loaded";
        else if (resources_.use_count() != 1) status = "skipped=active-readers";
        else if (!MappedDescriptorStorage::IsMapped(resources_->map.imgDescriptors)) status = "skipped=heap";
        else {
            auto& image = resources_->map.imgDescriptors;
            size_t before = 0, after = 0;
            std::string firstError, secondError, reopenError;
            const bool measured = MappedDescriptorStorage::ResidentBytes(image, before, firstError);
            const bool reopened = MappedDescriptorStorage::ReopenIdleView(image, reopenError);
            const bool verified = MappedDescriptorStorage::ResidentBytes(image, after, secondError);
            status = "reopened=" + std::to_string(reopened) + " beforeKnown=" + std::to_string(measured) +
                " beforeBytes=" + std::to_string(before) + " afterKnown=" + std::to_string(verified) +
                " afterBytes=" + std::to_string(after) + " error=" + firstError + reopenError + secondError;
        }
    }
    Diagnostics::Record("descriptor-session-idle", status);
}

void RuntimeFeatureRepository::Shutdown() {
    std::jthread thread;
    {
        std::scoped_lock lock(mutex_);
        if (preloadThread_.joinable()) preloadThread_.request_stop();
        thread = std::move(preloadThread_);
    }
    if (thread.joinable()) thread.join();
    {
        std::scoped_lock lock(mutex_);
        resources_.reset();
        FrameStorage::mapKeypointBytes.store(0, std::memory_order_relaxed);
        FrameStorage::runtimeIndexBytes.store(0, std::memory_order_relaxed);
        error_.clear();
        started_ = false;
        completed_ = false;
    }
}

void RuntimeFeatureRepository::Load(std::stop_token stopToken, std::filesystem::path assetRoot) {
    const auto totalStart = std::chrono::steady_clock::now();
    auto loaded = std::make_shared<RuntimeFeatureResources>();
    std::string failure;
    try {
        const auto featureRoot = (ResourceSnapshotContext::Configured() ? ResourceSnapshotContext::BaselineRoot() : assetRoot) / "FeaturesDatas";
        // The base map features may live in their own package; MapFeatureRoot falls back to
        // featureRoot, so this is the same directory for every layout written before the split.
        const auto mapFeatureRoot = ResourceSnapshotContext::Configured()
            ? ResourceSnapshotContext::MapFeatureRoot() : featureRoot;
        const auto mapStart = std::chrono::steady_clock::now();
        std::array<std::uint8_t, 32> sourceImfSha{};
        bool sourceImfHashReady = FeatureBinaryCodec::Load(
            mapFeatureRoot / "Map_features.imf", loaded->map, failure, nullptr, &sourceImfSha, true);
        const auto baselineRows = loaded->map.imgKeypoints.size();
        // The base atlas became optional once every region shipped as its own pack: the
        // packs carry their own features and visual index, so a snapshot that selects no
        // map-features package simply runs without the legacy atlas. Keep the error and
        // the zero baseline identity because the exclusion manifests are bound to them.
        //
        // There used to be a development-only XML fallback here, reading the retired
        // base pack's 460 MB Map_features.yml. Its source is gone and the pack it could
        // rebuild is archived, so the branch was removed rather than left switched off:
        // a fallback nobody can enable is a liability, not an option.
        if (!sourceImfHashReady) {
            Diagnostics::Record("resource-load", "stage=map-imf absent error=" + failure);
        }
        Diagnostics::Record("resource-load", "stage=map-features durationMs=" +
            std::to_string(ElapsedMilliseconds(mapStart)) + " keypoints=" +
            std::to_string(loaded->map.imgKeypoints.size()));
        RuntimeStatus::SetMessage(DisplayLanguage::Choose("基础地图特征已就绪，正在读取地图索引与图标资源", "Base map ready. Loading index and icons"));
        if (stopToken.stop_requested()) throw std::runtime_error("feature preload cancelled");

        const auto visualStart = std::chrono::steady_clock::now();
        std::string visualError;
        if (sourceImfHashReady) {
            loaded->visualIndexReady = MapVisualIndexCodec::Load(
                mapFeatureRoot / "Map_visual_index.imx", sourceImfSha,
                static_cast<std::uint32_t>(loaded->map.imgKeypoints.size()),
                loaded->visualIndex, visualError);
            if (loaded->visualIndexReady) {
                loaded->baseVisualTileCount = static_cast<std::uint32_t>(loaded->visualIndex.tiles.size());
            }
        }
        else {
            visualError = failure;
            // Without a base index there are no base tiles to distinguish, so every tile
            // that arrives later is judged by its own scene id alone.
            loaded->baseVisualTileCount = 0;
        }

        // One shared vocabulary for every region pack. Each pack's shard used to carry its own
        // copy of the same 4096x128 float matrix - 28.00 MB across 14 packs, of data zlib
        // cannot meaningfully shrink - so a shard may now omit it and name it by hash instead.
        // The file lives in featureRoot and not mapFeatureRoot because it has to be present
        // when no base atlas package is selected, and because a player may delete any single
        // region pack while the packs that remain still have to localize.
        //
        // A missing file is not fatal by itself: every release before this one shipped shards
        // that carry their own vocabulary, and those must keep loading exactly as they did. A
        // shard that needs it says so itself, with an error naming the file it wanted.
        MapVisualIndex sharedVocabulary;
        bool sharedVocabularyReady = false;
        {
            const auto vocabularyPath = featureRoot / "Map_visual_vocabulary.imx";
            std::string vocabularyError;
            sharedVocabularyReady = MapVisualIndexCodec::LoadVocabulary(
                vocabularyPath, sharedVocabulary.vocabulary, sharedVocabulary.vocabularySha256,
                vocabularyError);
            Diagnostics::Record("resource-load", "stage=shared-vocabulary ready=" +
                std::to_string(sharedVocabularyReady) + " path=" + Utf8Text(vocabularyPath) +
                " error=" + vocabularyError);
        }
        const MapVisualIndex* const vocabularySource = sharedVocabularyReady ? &sharedVocabulary : nullptr;

        if (!FeatureLoader::loadFeatures((featureRoot / "IconTask_Features.yml").string(), loaded->iconTask) ||
            !FeatureLoader::loadFeatures((featureRoot / "IconWavePlateCrystal_Features.yml").string(), loaded->wavePlateCrystal)) {
            throw std::runtime_error("icon feature resources failed to load");
        }

        RuntimeStatus::SetMessage(DisplayLanguage::Choose("正在加载扩展地图特征包，请稍候", "Loading regional map features"));
        const auto kuroLoadStart = std::chrono::steady_clock::now();
        wchar_t mappingFlag[4]{};
        const bool mappingDisabled = GetEnvironmentVariableW(L"IMAO_DESCRIPTOR_MAPPING", mappingFlag, 4) == 1 && mappingFlag[0] == L'0';
        ImageFeatureData streamed;
        const auto kuroPacks = LoadRuntimeTiles(featureRoot.string(), !mappingDisabled && !baselineRows &&
            loaded->map.imgDescriptors.empty(), stopToken, streamed);
        const bool streamReady = !streamed.imgDescriptors.empty();
        Diagnostics::Record("resource-load", "stage=kuro-feature-packs durationMs=" +
            std::to_string(ElapsedMilliseconds(kuroLoadStart)) + " packs=" + std::to_string(kuroPacks.size()) +
            " streamed=" + std::to_string(streamReady));
        std::vector<const ImageFeatureData*> mapFeatureAdditions;
        std::uint32_t mergedFeatureRows = static_cast<std::uint32_t>(loaded->map.imgKeypoints.size());
        const auto approvedKuroPackCount = static_cast<std::size_t>(std::count_if(
            kuroPacks.begin(), kuroPacks.end(), [](const auto& pack) { return pack.loaded && pack.runtimeApproved; }));
        std::size_t loadedKuroPack = 0;
        for (const auto& kuro : kuroPacks) {
            if (ResourceSnapshotContext::Configured() && (!kuro.loaded || !kuro.runtimeApproved))
                throw std::runtime_error("selected tile package failed: " + Utf8Text(kuro.directoryPath) + " " + kuro.error);
            if (kuro.loaded && kuro.runtimeApproved) {
                ++loadedKuroPack;
                RuntimeStatus::SetMessage(DisplayLanguage::Choose("正在整合扩展地图索引：", "Merging regional index · ") + kuro.directoryName + DisplayLanguage::Choose("（", " (") +
                    std::to_string(loadedKuroPack) + "/" + std::to_string(approvedKuroPackCount) + DisplayLanguage::Choose("）", ")"));
                const auto packRows = static_cast<std::uint32_t>(kuro.keypointCount);
                const auto kuroMergeStart = std::chrono::steady_clock::now();
                const auto rowBase = mergedFeatureRows;
                MapVisualIndex shard;
                const auto firstShardTile = static_cast<std::uint32_t>(loaded->visualIndex.tiles.size());
                std::string shardError;
                const bool shardReady =
                    MapVisualIndexCodec::Load(kuro.directoryPath / "visual-index.imx",
                        kuro.sourceSha256, packRows,
                        shard, shardError, nullptr, vocabularySource) &&
                    MergeVisualShard(loaded->visualIndex, shard, rowBase, shardError);
                if (!shardReady) {
                    loaded->visualIndexReady = false;
                    visualError += " Kuro shard " + kuro.directoryName + ": " + shardError;
                }
                else {
                    loaded->kuroVisualShards.push_back({
                        kuro.sceneId, firstShardTile, static_cast<std::uint32_t>(shard.tiles.size()) });
                    // The pack shards are self-contained: when no base index was selected the
                    // first merged shard becomes the whole index, and without this the
                    // repository would report no visual index at all and disable locating.
                    loaded->visualIndexReady = true;
                }
                if (packRows >
                    std::numeric_limits<std::uint32_t>::max() - mergedFeatureRows) {
                    throw std::runtime_error("Kuro tile feature row count overflow");
                }
                ApplyLegacyFeatureExclusions(*loaded, kuro.directoryPath / "manifest.json", sourceImfSha, baselineRows);
                if (!streamReady) mapFeatureAdditions.push_back(&kuro.featureData);
                loaded->packRows.push_back({kuro.directoryPath.filename().string(),
                    FeatureBinaryCodec::Sha256Hex(kuro.sourceSha256), rowBase, packRows, kuro.sceneId});
                mergedFeatureRows += packRows;
                Diagnostics::Record("kuro-tile-feature-index", "id=" + kuro.packId +
                    " durationMs=" + std::to_string(ElapsedMilliseconds(kuroMergeStart)) +
                    " visualIndexReady=" + std::to_string(shardReady) +
                    " keypoints=" + std::to_string(packRows) +
                    " error=" + shardError);
            }
            Diagnostics::Record("kuro-tile-feature-pack", "id=" + kuro.packId +
                " directory=" + kuro.directoryName + " scene=" + std::to_string(kuro.sceneId) +
                " loaded=" + std::to_string(kuro.loaded) + " binary=" +
                std::to_string(kuro.loadedFromBinary) + " approved=" +
                std::to_string(kuro.runtimeApproved) + " keypoints=" + std::to_string(kuro.keypointCount) +
                " error=" + kuro.error);
        }

        RuntimeStatus::SetMessage(DisplayLanguage::Choose("正在加载候选地图定位资源", "Loading candidate regions"));
        if (streamReady) {
            if (streamed.imgKeypoints.size() != mergedFeatureRows ||
                streamed.imgDescriptors.rows != static_cast<int>(mergedFeatureRows))
                throw std::runtime_error("streamed feature rows do not match index offsets");
            loaded->map = std::move(streamed);
        }
        const auto candidateLoadStart = std::chrono::steady_clock::now();
        const auto candidates = CandidateFeaturePack::LoadRegisteredCandidates(featureRoot.string());
        Diagnostics::Record("resource-load", "stage=candidate-feature-packs durationMs=" +
            std::to_string(ElapsedMilliseconds(candidateLoadStart)) + " packs=" + std::to_string(candidates.size()));
        std::size_t loadedCandidatePack = 0;
        for (const auto& candidate : candidates) {
            if (ResourceSnapshotContext::Configured() && !candidate.loaded)
                throw std::runtime_error("selected candidate package failed: " + Utf8Text(candidate.directoryPath) + " " + candidate.error);
            if (candidate.loaded) {
                ++loadedCandidatePack;
                RuntimeStatus::SetMessage(DisplayLanguage::Choose("正在整合候选地图索引：", "Merging candidate index · ") + candidate.directoryName + DisplayLanguage::Choose("（", " (") +
                    std::to_string(loadedCandidatePack) + "/" + std::to_string(candidates.size()) + DisplayLanguage::Choose("）", ")"));
                const auto candidateMergeStart = std::chrono::steady_clock::now();
                const auto rowBase = mergedFeatureRows;
                MapVisualIndex shard;
                std::string shardError;
                const auto sourcePath = candidate.directoryPath / "manifest.json";
                const bool shardReady =
                    MapVisualIndexCodec::LoadManifestShard(candidate.directoryPath / "visual-index.imx",
                        sourcePath, static_cast<std::uint32_t>(candidate.featureData.imgKeypoints.size()),
                        shard, shardError, vocabularySource) &&
                    MergeVisualShard(loaded->visualIndex, shard, rowBase, shardError);
                if (!shardReady) {
                    loaded->visualIndexReady = false;
                    visualError += " candidate shard " + candidate.packId + ": " + shardError;
                }
                else {
                    // Same rule as the tile packs: a merged shard is a usable index on its own.
                    loaded->visualIndexReady = true;
                }
                if (candidate.featureData.imgKeypoints.size() >
                    std::numeric_limits<std::uint32_t>::max() - mergedFeatureRows) {
                    throw std::runtime_error("candidate feature row count overflow");
                }
                mapFeatureAdditions.push_back(&candidate.featureData);
                mergedFeatureRows += static_cast<std::uint32_t>(candidate.featureData.imgKeypoints.size());
                CandidateFeaturePack::AppendFeatures(loaded->curatedCandidates, candidate.featureData);
                Diagnostics::Record("candidate-feature-index", "id=" + candidate.packId +
                    " durationMs=" + std::to_string(ElapsedMilliseconds(candidateMergeStart)) +
                    " visualIndexReady=" + std::to_string(shardReady) +
                    " keypoints=" + std::to_string(candidate.featureData.imgKeypoints.size()) +
                    " error=" + shardError);
            }
            Diagnostics::Record("candidate-feature-pack", "id=" + candidate.packId +
                " directory=" + candidate.directoryName + " loaded=" + std::to_string(candidate.loaded) +
                " references=" + std::to_string(candidate.referenceCount) + " keypoints=" +
                std::to_string(candidate.keypointCount) + " selfAccepted=" +
                std::to_string(candidate.selfMatchAccepted) + " error=" + candidate.error);
        }

        if (!mapFeatureAdditions.empty()) {
            RuntimeStatus::SetMessage(DisplayLanguage::Choose("正在一次性合并全部地图特征", "Combining all map features"));
            const auto mergeStart = std::chrono::steady_clock::now();
            std::string mergeError;
            if (!AppendFeatureBatch(loaded->map, mapFeatureAdditions, mergeError)) {
                throw std::runtime_error("map feature merge failed: " + mergeError);
            }
            Diagnostics::Record("resource-load", "stage=map-feature-merge durationMs=" +
                std::to_string(ElapsedMilliseconds(mergeStart)) + " additions=" +
                std::to_string(mapFeatureAdditions.size()) + " keypoints=" +
                std::to_string(loaded->map.imgKeypoints.size()));
        }

        if (loaded->visualIndexReady) {
            RuntimeStatus::SetMessage(DisplayLanguage::Choose("正在整理地图定位索引", "Organizing location index"));
            const auto finalizeStart = std::chrono::steady_clock::now();
            std::string finalizeError;
            if (!FinalizeMergedVisualIndex(loaded->visualIndex, finalizeError)) {
                loaded->visualIndexReady = false;
                visualError += " visual-index finalization: " + finalizeError;
            }
            Diagnostics::Record("resource-load", "stage=visual-index-finalize durationMs=" +
                std::to_string(ElapsedMilliseconds(finalizeStart)) + " ready=" +
                std::to_string(loaded->visualIndexReady) + " postings=" +
                std::to_string(loaded->visualIndex.postings.size()) + " error=" + finalizeError);
        }

        // Scene composition of the merged index. A layout that selects no base atlas has no
        // base tiles to retag as World, so a scene missing here is a packaging fault rather
        // than a calibration one - this is what made a duplicated first pack visible.
        {
            std::map<int, std::size_t> sceneTiles;
            for (std::size_t index = 0; index < loaded->visualIndex.tiles.size(); ++index) {
                const int tileScene = index < loaded->baseVisualTileCount ? 1
                    : loaded->visualIndex.tiles[index].sceneId;
                ++sceneTiles[tileScene];
            }
            std::string composition = "baseVisualTileCount=" + std::to_string(loaded->baseVisualTileCount) +
                " tiles=" + std::to_string(loaded->visualIndex.tiles.size()) +
                " mergedKeypoints=" + std::to_string(loaded->map.imgKeypoints.size()) +
                " shards=" + std::to_string(loaded->kuroVisualShards.size());
            for (const auto& [scene, count] : sceneTiles)
                composition += " scene" + std::to_string(scene) + "=" + std::to_string(count);
            Diagnostics::Record("resource-load", "stage=visual-index-composition " + composition);
        }

        Diagnostics::Record("resource-load", "stage=visual-index durationMs=" +
            std::to_string(ElapsedMilliseconds(visualStart)) + " ready=" +
            std::to_string(loaded->visualIndexReady) + " tiles=" +
            std::to_string(loaded->visualIndex.tiles.size()) + " error=" + visualError);
        if (!loaded->visualIndexReady) {
            throw std::runtime_error(DisplayLanguage::Choose("地图视觉索引不可用：", "Visual index unavailable. ") + visualError);
        }
        // All on-disk checks and shard merges are complete. Runtime scoring
        // uses postings; release the build histogram copy before any reader sees it.
        const auto histogramBytesReleased = loaded->ReleaseBuildOnlyIndexData();
        Diagnostics::Record("visual-index-runtime-storage", "histogramBytesReleased=" +
            std::to_string(histogramBytesReleased) + " histogramBytesRetained=" +
            std::to_string(loaded->visualIndex.histograms.capacity() * sizeof(MapVisualHistogramEntry)) +
            " postingBytes=" + std::to_string(loaded->visualIndex.postings.capacity() * sizeof(MapVisualPosting)));
        if (stopToken.stop_requested()) throw std::runtime_error("feature preload cancelled");
        FrameStorage::Mark("visual-index-ready");
        const auto indexStorageStarted = std::chrono::steady_clock::now();
        const auto originalRowBytes = loaded->visualIndex.featureRows.capacity() * sizeof(uint32_t);
        const auto originalPostingBytes = loaded->visualIndex.postings.capacity() * sizeof(MapVisualPosting);
        wchar_t indexFlag[4]{};
        const bool indexDisabled = GetEnvironmentVariableW(L"IMAO_RUNTIME_INDEX_COMPACT", indexFlag, 4) == 1 && indexFlag[0] == L'0';
        std::string indexStorageError;
        const bool indexPacked = !indexDisabled && loaded->CompactRuntimeIndex(indexStorageError);
        Diagnostics::Record("runtime-index-storage", "mode=" + std::string(indexPacked ? "packed" : indexDisabled ? "heap-disabled" : "heap-fallback") +
            " originalRowBytes=" + std::to_string(originalRowBytes) + " originalPostingBytes=" + std::to_string(originalPostingBytes) +
            " packedRowBytes=" + std::to_string(loaded->runtimeIndex.RowBytes()) +
            " packedPostingBytes=" + std::to_string(loaded->runtimeIndex.PostingBytes()) +
            " elapsedMs=" + std::to_string(ElapsedMilliseconds(indexStorageStarted)) + " error=" + indexStorageError);
        if (!indexDisabled && !indexPacked) Diagnostics::Record("runtime-index-storage-error", "fallback=heap error=" + indexStorageError);
        if (stopToken.stop_requested()) throw std::runtime_error("feature preload cancelled");
        const auto storageStarted = std::chrono::steady_clock::now();
        bool mapped = MappedDescriptorStorage::IsMapped(loaded->map.imgDescriptors);
        std::string storageError;
        if (!mappingDisabled && !mapped) {
            cv::Mat stored;
            mapped = MappedDescriptorStorage::Create(loaded->map.imgDescriptors, stored, storageError);
            if (mapped) loaded->map.imgDescriptors = std::move(stored);
        }
        size_t residentBytes = 0;
        std::string residentError;
        const bool residentKnown = mapped && MappedDescriptorStorage::ResidentBytes(loaded->map.imgDescriptors, residentBytes, residentError);
        Diagnostics::Record("descriptor-storage", "mode=" + std::string(mapped ? "mapped" : mappingDisabled ? "heap-disabled" : "heap-fallback") +
            " logicalBytes=" + std::to_string(loaded->map.imgDescriptors.total() * loaded->map.imgDescriptors.elemSize()) +
            " residentKnown=" + std::to_string(residentKnown) + " residentBytes=" + std::to_string(residentBytes) +
            " elapsedMs=" + std::to_string(ElapsedMilliseconds(storageStarted)) + " error=" + storageError + residentError);
        if (!mappingDisabled && !mapped) Diagnostics::Record("descriptor-storage-error", "point=preload fallback=heap error=" + storageError);
        if (mapped && !residentKnown) Diagnostics::Record("descriptor-storage-error", "point=preload residencyUnknown=1 error=" + residentError);
        if (stopToken.stop_requested()) throw std::runtime_error("feature preload cancelled");
        RuntimeStatus::SetMessage(DisplayLanguage::Choose("地图识别资源已就绪", "Map recognition ready"));
        // Includes temporary source pack arrays until this scope exits. Keep the
        // load peak separate from the retained shared resources below.
        Diagnostics::RecordMemory("resource-load-complete");
    }
    catch (const std::exception& exception) {
        failure = exception.what();
        Diagnostics::Record("resource-load-failed", "stage=preload error=" + failure);
        RuntimeStatus::SetCoreState("faulted", DisplayLanguage::Choose("地图资源加载失败：", "Map resources failed to load. ") + failure);
        loaded.reset();
    }

    if (loaded) {
        Diagnostics::Record("resource-storage", "mapDescriptorBytes=" +
            std::to_string(loaded->map.imgDescriptors.total() * loaded->map.imgDescriptors.elemSize()) +
            " expandedDescriptorBytes=" + std::to_string(loaded->map.imgDescriptors.total() * sizeof(float)));
        Diagnostics::RecordMemory("resource-load-retained");
        FrameStorage::mapKeypointBytes.store(loaded->map.imgKeypoints.capacity() * sizeof(cv::KeyPoint), std::memory_order_relaxed);
        FrameStorage::runtimeIndexBytes.store(loaded->runtimeIndex.Bytes(), std::memory_order_relaxed);
        FrameStorage::Mark("resources-ready");
        FrameStorage::Report("resource-load-retained", {}, {}, {}, loaded->map.imgDescriptors);
    }
    const bool ready = loaded != nullptr;
    const std::string failureForLog = failure;
    {
        std::scoped_lock lock(mutex_);
        resources_ = std::move(loaded);
        error_ = std::move(failure);
        completed_ = true;
    }
    Diagnostics::Record("resource-load", "stage=all durationMs=" +
        std::to_string(ElapsedMilliseconds(totalStart)) + " ready=" +
        std::to_string(ready) + " error=" + failureForLog);
    condition_.notify_all();
}
