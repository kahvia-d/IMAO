#pragma once

#include "App/MapViewportLocalizer.h"
#include "App/ViewportSearchWindow.h"
#include "App/MapViewportCandidates.h"
#include "Feature/Match/SceneMapFeatures.h"
#include "Feature/Match/OwnedFlannMatcher.h"
#include "ViewportFlannTests.h"
#include "Feature/Processing/FeatureBinaryCodec.h"
#include "Coordinate/VisualLocalization/GlobalVisualLocalizer.h"
#include <opencv2/imgproc.hpp>
#include <opencv2/xfeatures2d.hpp>
#include <chrono>
#include <iostream>
#include <thread>

// Synthetic scene identities intentionally occupy identical map coordinates.
// This tests worker routing and geometry, not real-game map calibration.
inline int RunMultiSceneViewportTests() {
    Scene::EnsureExternalConfigLoaded();
    const auto savedMinimapScales = Scene::minimapScales;
    Scene::minimapScales.clear(); // Synthetic fixtures have their own scale.
    // A scene the runtime does not approve: its features may exist in the index but must stay
    // unreachable. Asked of the runtime rather than hardcoded, because packs do get approved over
    // time - this fixture used to name scene 6, and LowerVault has been approved since 2026-09-19.
    int unapprovedScene = 9;
    while (Scene::IsRuntimeApproved(unapprovedScene)) ++unapprovedScene;
    int failures = 0;
    auto expect = [&](bool passed, const char* name) {
        std::cout << (passed ? "PASS " : "FAIL ") << name << '\n';
        if (!passed) ++failures;
    };
    auto resources = std::make_shared<RuntimeFeatureResources>();
    expect(MapViewportCandidates::TileSetKey({4,8,12,8}) == MapViewportCandidates::TileSetKey({8,12,4}) &&
           MapViewportCandidates::TileSetKey({4,8,12}) != MapViewportCandidates::TileSetKey({4,8,13}),
           "same unordered tile set reuses one matcher without merging distinct windows");
    resources->visualIndexReady = true;
    resources->baseVisualTileCount = 1;
    std::vector<cv::Mat> images;
    auto add = [&](int scene, const cv::Mat& image) {
        auto surf = cv::xfeatures2d::SURF::create(100, 4, 3, true, true);
        auto features = FeatureMatch::ExtractSurfFeatures(surf, image);
        MapVisualTile tile;
        tile.sceneId = scene;
        tile.minX = tile.minY = 100;
        tile.maxX = tile.maxY = 500;
        tile.featureRowOffset = static_cast<std::uint32_t>(resources->visualIndex.featureRows.size());
        tile.featureRowCount = static_cast<std::uint32_t>(features.imgKeypoints.size());
        for (std::size_t i = 0; i < features.imgKeypoints.size(); ++i) {
            auto point = features.imgKeypoints[i];
            point.pt += cv::Point2f(100, 100);
            resources->visualIndex.featureRows.push_back(static_cast<std::uint32_t>(resources->map.imgKeypoints.size()));
            resources->map.imgKeypoints.push_back(point);
            resources->map.imgDescriptors.push_back(features.imgDescriptors.row(static_cast<int>(i)));
        }
        resources->visualIndex.tiles.push_back(tile);
    };
    for (int id = 1; id <= 5; ++id) {
        cv::Mat image(400, 400, CV_8UC3);
        cv::RNG rng(9017 + id);
        rng.fill(image, cv::RNG::UNIFORM, 0, 256);
        cv::GaussianBlur(image, image, {5, 5}, 1.0);
        images.push_back(image);
        // Legacy base tiles can carry historical non-World partition IDs.
        add(id == 1 ? 2 : id, image);
    }
    cv::Mat gatedImage(400, 400, CV_8UC3);
    cv::RNG gatedRng(19009);
    gatedRng.fill(gatedImage, cv::RNG::UNIFORM, 0, 256);
    cv::GaussianBlur(gatedImage, gatedImage, {5, 5}, 1.0);
    add(unapprovedScene, gatedImage);
    for (int scene = 1; scene <= 5; ++scene) {
        const auto nearby = SceneMapFeaturesNear(*resources, scene, Coordinate(300, 300), 300);
        expect(nearby.imgKeypoints.size() == resources->visualIndex.tiles[scene - 1].featureRowCount,
            "OCR and map-open feature windows exclude overlapping scenes");
    }
    expect(SceneMapFeaturesNear(*resources, unapprovedScene, Coordinate(300, 300), 300).imgDescriptors.empty(),
        "OCR cannot use an unapproved scene");
    std::string error;
    expect(MapViewportLocalizer::Initialize(resources, error), "worker initializes");
    std::uint64_t serial = 0;
    auto locate = [&](const cv::Mat& image, int priorScene = 0, double radius = 512.0,
                      std::optional<WorldSearchPrior> opening = std::nullopt,
                      int sliderY = -1, bool openingFrame = false) {
        MapViewportLocalizationRequest request;
        request.requestId = ++serial;
        request.mapCrop = image;
        request.openingHint = opening;
        request.openingFrame = openingFrame;
        request.sliderY = sliderY;
        if (priorScene) {
            request.scope = MapViewportSearchScope::Local512;
            WorldSearchPrior prior;
            prior.valid = true; prior.sceneId = priorScene;
            prior.centerMapCoordinate = radius == 1.0 ? Coordinate(5000, 5000) : Coordinate(300, 300);
            prior.radius = radius;
            request.prior = prior;
        }
        MapViewportLocalizer::Submit(std::move(request));
        MapViewportLocalizationResult result;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::chrono::steady_clock::now() < deadline) {
            if (MapViewportLocalizer::TryTakeLatestResult(result) && result.requestId == serial) return result;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        expect(false, "worker returns before deadline");
        return result;
    };
    for (int scene = 1; scene <= 5; ++scene) {
        auto result = locate(images[scene - 1]);
        expect(result.accepted && result.sceneId == scene &&
            std::hypot(result.centerMapCoordinate.x - 300, result.centerMapCoordinate.y - 300) < 1,
            "global search preserves matched scene despite overlapping coordinates");
        result = locate(images[scene - 1], scene);
        expect(result.accepted && result.sceneId == scene, "local search preserves scene");
    }
    expect(!locate(gatedImage).accepted, "unapproved scene is excluded even when features exist");
    expect(!locate(images[1], 1).accepted, "wrong scene prior cannot match another scene");
    expect(!locate(images[1], 2, 1.0).accepted, "empty local coverage never falls back to all features");
    expect(!locate(cv::Mat::zeros(400, 400, CV_8UC3)).accepted, "blank map rejected");
    MapViewportLocalizer::Shutdown();
    resources->visualIndex.vocabulary = resources->map.imgDescriptors.rowRange(0, 64).clone();
    resources->visualIndex.postingOffsets.assign(MapVisualIndex::WordCount + 1, 0);
    for (std::uint32_t i = 1; i < 5; ++i) resources->kuroVisualShards.push_back({static_cast<int>(i + 1), i, 1});
    auto diagnose = [&](const cv::Mat& image) {
        VisualLocalizationRequest request;
        request.normalizedMinimap = image;
        auto surf = cv::xfeatures2d::SURF::create(100, 4, 3, true, true);
        request.minimapFeatures = FeatureMatch::ExtractSurfFeatures(surf, image);
        return GlobalVisualLocalizer::LocateForDiagnostics(resources, request);
    };
    auto recovered = diagnose(images[1]);
    expect(recovered.quality != VisualLocalizationQuality::Rejected && !recovered.candidates.empty() &&
        recovered.candidates.front().sceneId == 2, "minimap fallback searches independent shards");
    {
        // Three independent votes cannot fit an affine model in this path.
        // The shard must still consume its own forward pairs for translation.
        auto sparse = std::make_shared<RuntimeFeatureResources>();
        sparse->visualIndexReady = true;
        sparse->visualIndex.vocabulary = resources->visualIndex.vocabulary;
        sparse->visualIndex.postingOffsets.assign(MapVisualIndex::WordCount + 1, 0);
        MapVisualTile tile{};
        tile.sceneId = 2;
        tile.featureRowCount = 4;
        sparse->visualIndex.tiles.push_back(tile);
        sparse->visualIndex.featureRows = {0, 1, 2, 3};
        sparse->kuroVisualShards.push_back({2, 0, 1});
        sparse->map.imgDescriptors = cv::Mat::eye(4, 128, CV_32F);
        VisualLocalizationRequest request;
        request.normalizedMinimap = cv::Mat::zeros(184, 184, CV_8U);
        request.minimapFeatures.imgDescriptors = sparse->map.imgDescriptors.rowRange(0, 3);
        for (const auto point : {cv::Point2f(32, 64), cv::Point2f(138, 52), cv::Point2f(96, 144)}) {
            request.minimapFeatures.imgKeypoints.emplace_back(point, 1.f);
            const auto offset = (point - cv::Point2f(92, 92)) * Scene::MinimapScale(2);
            sparse->map.imgKeypoints.emplace_back(cv::Point2f(300, 300) + offset, 1.f);
        }
        sparse->map.imgKeypoints.emplace_back(250.f, 250.f, 1.f);
        const auto votes = GlobalVisualLocalizer::LocateForDiagnostics(sparse, request);
        expect(votes.quality == VisualLocalizationQuality::Marginal && votes.candidates.size() == 1 &&
            !votes.candidates.front().affineEstimated && votes.candidates.front().inlierCount == 3 &&
            votes.candidates.front().sceneId == 2, "three sparse votes survive the shard translation fallback");
    }
    expect(GlobalVisualLocalizer::Initialize(resources, error), "minimap engine initializes");
    {
        // Layer recognition can still be reading this crop during rotation recovery.
        cv::Mat crop = cv::Mat::zeros(184, 184, CV_8UC3);
        cv::rectangle(crop, {25, 40, 27, 36}, cv::Scalar(100, 128, 190), cv::FILLED);
        const auto original = crop.clone();
        VisualLocalizationResult result;
        for (int i = 1; i <= 2; ++i) {
            VisualLocalizationRequest request;
            request.sessionId = request.uiGeneration = 1;
            request.frameId = request.requestId = i;
            request.normalizedMinimap = crop;
            if (!GlobalVisualLocalizer::Submit(std::move(request))) break;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (std::chrono::steady_clock::now() < deadline && !GlobalVisualLocalizer::TryTakeLatestResult(result))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (result.requestId != i) break;
        }
        expect(result.requestId == 2 && result.attemptedRecoveryAngle != 0,
            "consecutive misses exercise minimap rotation recovery");
        expect(cv::norm(crop, original, cv::NORM_INF) == 0,
            "rotation recovery preserves shared minimap pixels for floor classification");
    }
    for (int scene = 1; scene <= 5; ++scene) {
        auto surf = cv::xfeatures2d::SURF::create(100, 4, 3, true, true);
        auto features = FeatureMatch::ExtractSurfFeatures(surf, images[scene - 1]);
        VisualLocalizationCandidate result;
        expect(GlobalVisualLocalizer::TrackLocal(images[scene - 1], features, scene,
            Coordinate(300, 300), result, 1.0) && result.sceneId == scene,
            "minimap tracking preserves independent scene");
        if (scene == 1) {
            expect(!GlobalVisualLocalizer::TrackLocal(images[0], features, 2,
                Coordinate(300, 300), result, 1.0),
                "historical World partition cannot leak into Tethys tracking");
        }
    }
    GlobalVisualLocalizer::Shutdown();
    {
        auto doubled = std::make_shared<RuntimeFeatureResources>(*resources);
        auto& tile = doubled->visualIndex.tiles[4];
        tile.maxX = tile.maxY = 900;
        for (std::uint32_t i = 0; i < tile.featureRowCount; ++i) {
            const auto row = doubled->visualIndex.featureRows[tile.featureRowOffset + i];
            auto& point = doubled->map.imgKeypoints[row].pt;
            point = cv::Point2f(100,100) + (point - cv::Point2f(100,100)) * 2.0f;
        }
        Scene::minimapScales[5] = 2.0;
        expect(GlobalVisualLocalizer::Initialize(doubled, error), "scene-scale worker initializes");
        auto surf = cv::xfeatures2d::SURF::create(100, 4, 3, true, true);
        auto features = FeatureMatch::ExtractSurfFeatures(surf, images[4]);
        VisualLocalizationCandidate scaled;
        expect(GlobalVisualLocalizer::TrackLocal(images[4], features, 5, Coordinate(500,500), scaled) &&
            std::abs(scaled.scale - 2.0) < 0.01, "scene-specific double minimap scale tracks without wider gates");
        expect(!GlobalVisualLocalizer::TrackLocal(images[4], features, 5, Coordinate(500,500), scaled, 1.0),
            "World scale is rejected in a double-scale scene");
        GlobalVisualLocalizer::Shutdown();
        Scene::minimapScales.erase(5);
    }
    // A replacement retires legacy duplicates across every matching path.
    add(2, images[0]);
    resources->kuroVisualShards.push_back({2, static_cast<std::uint32_t>(resources->visualIndex.tiles.size() - 1), 1});
    resources->excludedBaseRows.assign(resources->visualIndex.tiles[0].featureRowCount, 1);
    expect(SceneMapFeaturesNear(*resources, 1, Coordinate(300, 300), 300).imgDescriptors.empty(),
        "retired legacy rows cannot enter OCR windows");
    expect(MapViewportLocalizer::Initialize(resources, error), "replacement worker initializes");
    auto replacement = locate(images[0]);
    expect(replacement.accepted && replacement.sceneId == 2,
        "replacement scene wins only after duplicate legacy rows are retired");
    MapViewportLocalizer::Shutdown();
    auto replacementMinimap = diagnose(images[0]);
    expect(!replacementMinimap.candidates.empty() && replacementMinimap.candidates.front().sceneId == 2,
        "minimap replacement retains explicit scene identity");
    // Give a second scene the exact same image: neither identity is defensible.
    add(3, images[1]);
    resources->kuroVisualShards.push_back({3, static_cast<std::uint32_t>(resources->visualIndex.tiles.size() - 1), 1});
    const auto ambiguousMinimap = diagnose(images[1]);
    expect(ambiguousMinimap.ambiguous && ambiguousMinimap.quality == VisualLocalizationQuality::Rejected,
        "minimap identical coordinates in different scenes are ambiguous");
    expect(MapViewportLocalizer::Initialize(resources, error), "worker reinitializes");
    auto ambiguous = locate(images[1]);
    expect(!ambiguous.accepted && ambiguous.sceneId == 0, "ambiguous scenes rejected");
    MapViewportLocalizer::Shutdown();
    // Exercise the same worker acceptance and ambiguity gates with the storage
    // representation used by runtime packs, rather than only synthetic float maps.
    const auto storedPath = std::filesystem::temp_directory_path() /
        ("imao-viewport-storage-" + std::to_string(GetCurrentProcessId()) + ".imf");
    expect(FeatureBinaryCodec::Save(storedPath, resources->map, {}, error), "scene fixture saves encoded descriptors");
    expect(FeatureBinaryCodec::Load(storedPath, resources->map, error, nullptr, nullptr, true),
        "scene fixture loads runtime encoded descriptors");
    expect(MapViewportLocalizer::Initialize(resources, error), "encoded scene worker initializes");
    const auto packedAmbiguity = locate(images[1]);
    expect(!packedAmbiguity.accepted && packedAmbiguity.sceneId == 0,
        "encoded scene group checks the second accepting scene before publishing any answer");
    const WorldSearchPrior nearby{true, 1, Coordinate(300, 300), 512.0, 1};
    const auto packedPositive = locate(images[4]);
    expect(packedPositive.accepted && packedPositive.sceneId == 5,
        "encoded scene worker preserves unique positive geometry");
    MapViewportLocalizationRequest cancelled;
    cancelled.requestId = ++serial; cancelled.mapCrop = images[4];
    MapViewportLocalizer::Submit(std::move(cancelled));
    MapViewportLocalizer::CancelPending();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    MapViewportLocalizationResult stale;
    expect(!MapViewportLocalizer::TryTakeLatestResult(stale), "cancelled request cannot publish an accepting partial group");
    const auto fresh = locate(images[4]);
    expect(fresh.accepted && fresh.requestId == serial && fresh.sceneId == 5, "worker accepts fresh evidence after cancellation");
    MapViewportLocalizer::Shutdown();
    std::filesystem::remove(storedPath);
    {
        // A valid scene can exceed the cache budget; its current result must
        // still work, but that one request must not turn into permanent storage.
        auto oversized = std::make_shared<RuntimeFeatureResources>();
        oversized->visualIndexReady = true; oversized->baseVisualTileCount = 1;
        auto surf = cv::xfeatures2d::SURF::create(100,4,3,true,true);
        auto original = FeatureMatch::ExtractSurfFeatures(surf,images[0]);
        constexpr int count = 100000;
        oversized->map.imgDescriptors.create(count,128,CV_32F);
        cv::RNG(51).fill(oversized->map.imgDescriptors,cv::RNG::UNIFORM,100.,101.);
        original.imgDescriptors.copyTo(oversized->map.imgDescriptors.rowRange(0,original.imgDescriptors.rows));
        for(int i=0;i<count;++i) {
            cv::KeyPoint point(static_cast<float>(10000+i),10000.f,1.f);
            if(i<static_cast<int>(original.imgKeypoints.size())) {point=original.imgKeypoints[i];point.pt+=cv::Point2f(100,100);}
            oversized->map.imgKeypoints.push_back(point);
            oversized->visualIndex.featureRows.push_back(static_cast<uint32_t>(i));
        }
        MapVisualTile tile;tile.sceneId=1;tile.minX=tile.minY=100;tile.maxX=tile.maxY=500;
        tile.featureRowOffset=0;tile.featureRowCount=count;
        oversized->visualIndex.tiles.push_back(tile);
        expect(MapViewportLocalizer::Initialize(oversized,error),"oversized candidate worker initializes");
        const auto result=locate(images[0]);
        expect(result.accepted && result.sceneId==1,"over-budget candidates still produce their current verified result");
        expect(result.matcherCacheBytes==0,"over-budget descriptor/index data is not retained in the matcher cache");
        expect(OwnedFlannMatcher::LiveDescriptorBytes()==0 && OwnedFlannMatcher::LiveIndexBytes()==0,
            "completed request destroys its actual transient descriptor/index owners before publishing");
        MapViewportLocalizationRequest active;
        active.requestId=++serial;active.mapCrop=images[0];
        MapViewportLocalizer::Submit(std::move(active));
        auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(OwnedFlannMatcher::LiveDescriptorBytes()==0 && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        expect(OwnedFlannMatcher::LiveDescriptorBytes()>0,"cancellation fixture observes an actually allocated transient matcher");
        MapViewportLocalizer::CancelPending();
        deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(OwnedFlannMatcher::LiveDescriptorBytes()>0 && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        expect(OwnedFlannMatcher::LiveDescriptorBytes()==0 && OwnedFlannMatcher::LiveIndexBytes()==0,
            "cancelled request destroys its actual transient descriptor/index owners");
        MapViewportLocalizationResult cancelledResult;
        expect(!MapViewportLocalizer::TryTakeLatestResult(cancelledResult),"cancelled oversized work cannot publish a result");

        // Drive the production handoff while a real over-budget search is
        // running. Losing a probe and losing the debounced state differ.
        MapUiStateController ui;
        ViewportSearchWindow window;
        auto observe = [&](std::uint64_t frame, MapUiEvidence evidence) {
            window.Observe(ui.Update(evidence).current, frame);
        };
        auto request = [&](std::uint64_t frame) {
            MapViewportLocalizationRequest work;
            work.requestId = ++serial;
            work.frameId = frame;
            work.mapCrop = images[0];
            return work;
        };
        observe(10, {true, false, true});
        const auto opening = window.FirstFrame();
        auto work = request(10);
        work.experiment = std::make_shared<ViewportExperimentSample>();
        std::weak_ptr<ViewportExperimentSample> lifetime = work.experiment;
        expect(opening == 10 && window.Submit(opening, std::move(work)), "stable map admits first viewport request");
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!OwnedFlannMatcher::LiveDescriptorBytes() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        expect(OwnedFlannMatcher::LiveDescriptorBytes() > 0, "map exit fixture reaches the transient index build");
        for (int frame = 11; frame <= 13; ++frame) observe(frame, {});
        expect(window.Current(opening), "short HUD loss keeps the current viewport search");
        const auto exitAt = std::chrono::steady_clock::now();
        observe(14, {});
        expect(!window.Open() && !window.Submit(opening, request(14)), "unknown closes admission during crop preparation");
        // The request lifetime ends after the publication check, so a slow
        // worker cannot pass by simply not having published its result yet.
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!lifetime.expired() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::cout << "viewport exit to worker release (ms) " << std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - exitAt).count() << '\n';
        expect(lifetime.expired() && !OwnedFlannMatcher::LiveDescriptorBytes() && !OwnedFlannMatcher::LiveIndexBytes(),
            "unknown drains the transient search and releases its owners");
        expect(!MapViewportLocalizer::TryTakeLatestResult(cancelledResult), "unknown suppresses the old viewport result");
        observe(15, {true, false, true});
        expect(window.FirstFrame() == 15 && !window.Submit(opening, request(15)) && !window.Submit(15, request(14)),
            "rapid reopen rejects the old session and pre-entry crops");
        expect(window.Submit(15, request(15)), "rapid reopen admits a fresh viewport search");
        observe(16, {false, true});
        observe(17, {false, true});
        expect(!window.Open() && !window.Submit(15, request(17)), "confirmed gameplay closes the viewport search");
        MapViewportLocalizer::Shutdown();
    }
    {
        // 仅启用 1 个区域且视觉词典就绪时，大地图冷启动必须正常走词典瓦片粗搜并定位成功，
        // 不能因为跳过 RankScenes 而被 BuildPlans 误判为 noranking 直接丢弃。
        auto singleScene = std::make_shared<RuntimeFeatureResources>();
        singleScene->visualIndexReady = true;
        singleScene->baseVisualTileCount = 1;
        auto surf = cv::xfeatures2d::SURF::create(100, 4, 3, true, true);
        auto features = FeatureMatch::ExtractSurfFeatures(surf, images[0]);
        MapVisualTile tile;
        tile.sceneId = 1;
        tile.minX = tile.minY = 100;
        tile.maxX = tile.maxY = 500;
        tile.featureRowOffset = 0;
        tile.featureRowCount = static_cast<std::uint32_t>(features.imgKeypoints.size());
        tile.histogramNorm = 1.0f;
        for (std::size_t i = 0; i < features.imgKeypoints.size(); ++i) {
            auto point = features.imgKeypoints[i];
            point.pt += cv::Point2f(100, 100);
            singleScene->visualIndex.featureRows.push_back(static_cast<std::uint32_t>(singleScene->map.imgKeypoints.size()));
            singleScene->map.imgKeypoints.push_back(point);
            singleScene->map.imgDescriptors.push_back(features.imgDescriptors.row(static_cast<int>(i)));
        }
        singleScene->visualIndex.tiles.push_back(tile);
        singleScene->visualIndex.vocabulary = cv::Mat::zeros(
            MapVisualIndex::WordCount, MapVisualIndex::DescriptorColumns, CV_32FC1);
        const int seededWords = std::min<int>(features.imgDescriptors.rows, 16);
        for (int word = 0; word < seededWords; ++word) {
            features.imgDescriptors.row(word).copyTo(singleScene->visualIndex.vocabulary.row(word));
            singleScene->visualIndex.postings.push_back({ static_cast<std::uint32_t>(word), 0u, 1.0f });
        }
        singleScene->visualIndex.postingOffsets.assign(MapVisualIndex::WordCount + 1, static_cast<std::uint32_t>(seededWords));
        for (int word = 0; word <= seededWords; ++word) {
            singleScene->visualIndex.postingOffsets[static_cast<std::size_t>(word)] = static_cast<std::uint32_t>(word);
        }
        expect(MapViewportLocalizer::Initialize(singleScene, error), "single-scene vocabulary worker initializes");
        const auto singleResult = locate(images[0]);
        expect(singleResult.accepted && singleResult.sceneId == 1 &&
            singleResult.retrievalRankedSceneCount == 1 && singleResult.retrievalSceneCount == 1 &&
            singleResult.plansRun >= 1 && singleResult.acceptedPlan >= 0,
            "single-scene global search with vocabulary ranks tiles and localizes instead of noranking");
        const auto opened = locate(images[0], 0, 512, nearby);
        expect(opened.accepted && opened.costs.openingAccepted && opened.costs.extractions == 1 &&
            opened.sceneId == 1 && opened.inlierCount >= 32,
            "a corroborated opening uses one scale and still verifies geometry");
        auto distant = nearby;
        distant.centerMapCoordinate = Coordinate(6000, 6000);
        const auto distantResult = locate(images[0], 0, 512, distant);
        expect(!distantResult.costs.openingAccepted && distantResult.accepted && distantResult.sceneId == 1,
            "a distant hint falls through to global search without constraining the answer");
        auto wrong = nearby;
        wrong.sceneId = 2;
        const auto otherScene = locate(images[0], 0, 512, wrong);
        expect(!otherScene.costs.openingAccepted && otherScene.accepted && otherScene.sceneId == 1,
            "wrong opening scene cannot steer the global result");
        expect(!locate(cv::Mat::zeros(400, 400, CV_8UC3), 0, 512, nearby).accepted,
            "a prior alone cannot authorize a blank viewport");
        // The synthetic scene spans just 400 units, incompatible with this
        // slider. Only the first frame may defer the ordinary global search.
        const auto transition = locate(images[0], 0, 512, std::nullopt, 60, true);
        const auto settled = locate(images[0], 0, 512, std::nullopt, 60);
        expect(transition.refreshOpening && !transition.accepted && transition.costs.extractions == 1 &&
            !settled.refreshOpening && settled.accepted && settled.sceneId == 1,
            "a weak opening yields once then searches the fresh frame without trusting the slider");
        MapViewportLocalizer::Shutdown();

        // Identical terrain, word votes and geometry in two approved scenes.
        // A recent observation may reorder the search but cannot break this tie.
        tile.sceneId = 2;
        auto& index = singleScene->visualIndex;
        index.tiles.push_back(tile);
        index.postings.clear();
        for (int word = 0; word < seededWords; ++word) {
            for (std::uint32_t id : {0u, 1u})
                index.postings.push_back({static_cast<std::uint32_t>(word), id, 1.0f});
        }
        for (auto& offset : index.postingOffsets) offset *= 2;
        expect(MapViewportLocalizer::Initialize(singleScene, error), "two-scene vocabulary worker initializes");
        const auto tied = locate(images[0], 0, 512, nearby);
        expect(tied.costs.openingTried && !tied.costs.openingAccepted && !tied.accepted,
            "a recent opening hint cannot authorize visually identical scenes");
        MapViewportLocalizer::Shutdown();
    }
    Scene::minimapScales = savedMinimapScales;
    CheckViewportFlann(expect);
    return failures == 0 ? 0 : 3;
}
