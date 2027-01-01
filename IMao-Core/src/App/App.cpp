#include "../Runtime/UiLanguage.h"
#include "../Runtime/CaptureContinuity.h"
#include "../Runtime/GameCaptureTarget.h"
#include "../Diagnostics/ThreadRole.h"
#include "ScreenMotionTracker.h"
#include "../Runtime/PositionDisplayPolicy.h"
#include "../Feature/Match/SceneMapFeatures.h"
#include "App.h"
#include "../Coordinate/VisualLocalization/MinimapBeaconHints.h"
#include "../Runtime/BrowserFrame.h"
#include "ViewportSchedule.h"
#include "../Runtime/GamepadWorldActions.h"
#include "../Runtime/GuideHotkeyRouting.h"
#include "../Runtime/LayeredMapState.h"
#include "../Runtime/MinimapCoordinateLayout.h"
#include "..\Coordinate\locationCalculator\RelativeCoordinates.h"
#include "..\Coordinate\locationCalculator\ScreenCoordinate.h"
#include "..\ImguiDraw\Items\DrawItemOnMinMap.h"
#include "..\ImguiDraw\Items\DrawItemOnGameMap.h"
#include "..\Feature\Processing\FeatureProcessing.h"
#include "..\Feature\CandidateFeaturePack.h"
#include "..\Feature\KuroTileFeaturePack.h"
#include "..\WindowsCapture\WindowsGraphicsCapture\SimpleCapture.h"
#include "..\ImguiDraw\InteractiveInterface\Notification.h"
#include "../ImguiDraw/Routes/DrawRouteOnMap.h"
#include "../ImguiDraw/Routes/DrawRouteOnMinMap.h"
#include "../ImguiDraw/Items/DrawMarkerInteraction.h"
#include "../Diagnostics/Diagnostics.h"
#include "../Diagnostics/ThreadWorkTiming.h"
#include "../Diagnostics/ReproCapture.h"
#include "../Runtime/FrameStorageTrace.h"
#include "../Runtime/RuntimeStatus.h"
#include "../Runtime/DirectionMode.h"
#include "../Runtime/FramePacer.h"
#include "../Runtime/OverlayPacing.h"
#include "../Runtime/VisualPitch.h"
#include "../Runtime/MarkerElevation.h"
#include "../Runtime/RoutePlanningService.h"
#include "../Runtime/RuntimeHotkeys.h"
#include "../Runtime/IsolationSwitches.h"
#include "../WindowsCapture/ClientCaptureGeometry.h"
#include "MinimapHudEvidence.h"
#include "MapPlayerReference.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include "../Runtime/GamepadCursorGeometry.h"

using namespace std;
using namespace cv;

std::atomic_int App::updateMapDataCycleTime = 80;
std::atomic_int App::updateMinMapDataCycleTime = 80;
std::atomic_int App::performanceProfile = 1;
std::atomic_int App::captureMaxFps = 20;
std::atomic_int App::ocrUpdateCycleTime = 150;
std::atomic_bool App::enabledMapShowItem = false;
std::atomic_bool App::enabledMinMapShowItem = false;

namespace {
// How long an accepted absolute map fix keeps counting as evidence that the big map is still on
// screen. While the map is open the localizer is re-submitted about every 250 ms and an accepted
// result arrives roughly 350 ms after its request, so this tolerates two missed rounds. It also
// bounds how long a stale fix can outlive the map the player has already closed.
constexpr std::int64_t kMapViewportFixFreshnessMs = 1200;
// How long one full-screen search may stay in flight before it is abandoned and retried.
//
// Only one request is allowed at a time, so a search that never returns leaves the full-screen map
// permanently blind: the submit gate below it never opens again and the status bar says "locating"
// until the program is restarted. The field log has exactly that shape - a global request at
// 17:15:39, no result for the following minute, and the viewport worker rebuilding the same 563 MB
// of scene matchers every ten seconds in the meantime.
//
// The deadline sits above the slowest search that has ever produced an answer (a full sweep was
// measured at 11-23 s) and below the point where waiting is worse than looking again. A search that
// overruns it has already failed the player, and the retry gets a new frame, a new ranking and a
// chance to answer from the ranking's own candidates instead of the sweep.
constexpr std::int64_t kMapViewportRequestDeadlineMs = 20000;

// Whether the map has held still long enough for the full-screen rung to be worth starting lives in
// MapViewportSearchGate.h, with the two measurements that set its windows.

AutoRoute::Start PlanningStart(int sceneId, const Coordinate& mapCoordinate,
    std::chrono::steady_clock::time_point confirmed, std::uint64_t generation, bool valid) {
    const auto age = std::chrono::steady_clock::now() - confirmed;
    const auto timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch() - age).count();
    return {sceneId, RelativeCoordinates::ImgMapCoordToROC(mapCoordinate, sceneId),
        "playerSnapshot", timestamp, generation, valid && Scene::IsKnown(sceneId)};
}

double CaptureWidth(const std::vector<cv::Point2f>& corners) {
	return corners.size() == 4 ? cv::norm(corners[1] - corners[0]) : 0.0;
}

double CaptureHeight(const std::vector<cv::Point2f>& corners) {
	return corners.size() == 4 ? cv::norm(corners[3] - corners[0]) : 0.0;
}

}

Coordinate App::ImgMapToWorldCoordinate(const Coordinate& mapCoordinate, int sceneId) {
	const auto* scene = Scene::Find(sceneId);
	if (scene == nullptr || scene->scale == 0.0) return {};
	return Coordinate((mapCoordinate.x - scene->originX) / scene->scale,
		(mapCoordinate.y - scene->originY) / scene->scale);
}

void App::UpdatePlanningPlayer() {
    RoutePlanningService::UpdatePlayer(PlanningStart(playerLocationLock.sceneId, playerLocationLock.mapCoordinate,
        playerLocationLock.confirmedAt, coordinateUiGeneration, true));
}

void App::StartCoordinateReader(const char* trigger) {
    if (ocrPreloadStarted) return;
    const auto model = ResourceSnapshotContext::BaselineRoot() / "models" / "coordinate-ctc";
    IdentifyWorldCoordinates::BeginPreload(model.string());
    ocrPreloadStarted = true;
    Diagnostics::Record("ocr-preload", std::string("enabled=true trigger=") + trigger);
}

bool App::Init() {
	Diagnostics::Initialize();
	RuntimeStatus::SetCoreState("loading", DisplayLanguage::Choose("正在加载地图特征与识别资源", "Loading map features and recognition data"));
	// MainThread captured this client rectangle immediately after selecting the
	// game window. Keep that verified startup snapshot: creating the overlay can
	// transiently make a second Win32 query report a zero-size client area.
	if (hwnd == NULL || rect.right - rect.left < 640 || rect.bottom - rect.top < 360) {
		Diagnostics::Record("app-init-invalid-window", "validated startup client rectangle is unavailable");
		return false;
	}
	Diagnostics::Record("app-init", "client=" + std::to_string(rect.right) + "x" + std::to_string(rect.bottom) +
		" diagnostics=" + Diagnostics::SessionDirectory());
	imguiWindowsHeight = rect.bottom * 0.15;
	imguiWindowsWidth = rect.right * 0.3;

	Notification::AddInfo(NotificationDatas(DisplayLanguage::Choose("这是一款免费使用的软件，如果你是付钱买来的，你已经被骗了。", "IMao is free. If you paid for it, you were scammed."), 20));
	Notification::AddInfo(NotificationDatas("The resource is loading, please be patient.", 40));

	const auto assetRoot = ResourceSnapshotContext::BaselineRoot();
	RuntimeFeatureRepository::Instance().BeginPreload(assetRoot);
	std::string resourceError;
	const auto resourceWaitStart = std::chrono::steady_clock::now();
	featureResources = RuntimeFeatureRepository::Instance().AwaitReady(resourceError);
	Diagnostics::Record("resource-wait", "durationMs=" + std::to_string(
		std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - resourceWaitStart).count()) +
		" ready=" + std::to_string(featureResources != nullptr));
	if (!featureResources) {
		Notification::AddError(NotificationDatas("Resource loading failed.", 30));
		Diagnostics::Record("resource-load-error", resourceError);
		RuntimeStatus::SetCoreState("faulted", DisplayLanguage::Choose("资源加载失败：", "Could not load resources. ") + resourceError);
		return false;
	}
    // Start only in an exploration session with a validated game and loaded
    // map. Model initialization overlaps the scene detector and never blocks SURF.
    if (!Isolation::Enabled(Isolation::kLocalization) && !Isolation::Enabled(Isolation::kGameStateDetection) &&
        !Isolation::Enabled(Isolation::kCapture)) StartCoordinateReader("exploration-init");
	RuntimeStatus::SetMessage(DisplayLanguage::Choose("正在初始化全局地图定位器", "Preparing world locator"));
	const auto visualLocalizerStart = std::chrono::steady_clock::now();
	std::string visualError;
	const bool visualReady = GlobalVisualLocalizer::Initialize(featureResources, visualError,
        MinimapBeaconHints([](int scene) { return DrawItemBase::MarkerPoints(scene); }));
	Diagnostics::Record("visual-localizer-init", "ready=" + std::to_string(visualReady) +
		" durationMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - visualLocalizerStart).count()) + " error=" + visualError);
	if (!visualReady) {
		RuntimeStatus::SetCoreState("faulted", DisplayLanguage::Choose("小地图定位器初始化失败：", "Minimap initialization failed. ") + visualError);
		return false;
	}
	RuntimeStatus::SetMessage(DisplayLanguage::Choose("正在初始化大地图定位器", "Preparing map locator"));
	const auto viewportLocalizerStart = std::chrono::steady_clock::now();
	std::string viewportError;
	const bool viewportReady = MapViewportLocalizer::Initialize(featureResources, viewportError);
	Diagnostics::Record("map-viewport-localizer-init", "ready=" + std::to_string(viewportReady) +
		" durationMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - viewportLocalizerStart).count()) + " error=" + viewportError);
	if (!viewportReady) {
		GlobalVisualLocalizer::Shutdown();
		RuntimeStatus::SetCoreState("faulted", DisplayLanguage::Choose("大地图定位器初始化失败：", "World map initialization failed. ") + viewportError);
		return false;
	}
	// The World search prior itself is derived exclusively from the verified
	// player/map coordinate plus the already-loaded visual tile index.  The old
	// country.json load only supplied a human-readable region name for logs; it
	// is not a localization dependency.  On a few machines nlohmann's deep
	// parse of that optional file has faulted during startup (after both visual
	// localizers were ready), taking down the entire CoreHost.  Keep the prior
	// available without the nonessential label index so optional diagnostics can
	// never prevent overlays from starting.
	Diagnostics::Record("world-search-prior-init",
		"ready=1 durationMs=0 labels=disabled reason=optional-country-hierarchy-skipped");
#ifdef IMAO_ENABLE_DIAGNOSTICS
	char diagnosticsMode[16]{};
	size_t diagnosticsModeLength = 0;
	getenv_s(&diagnosticsModeLength, diagnosticsMode, sizeof(diagnosticsMode), "IMAO_LOCALIZATION_MODE");
	if (diagnosticsModeLength > 0) {
		localizationDiagnosticsMode = diagnosticsMode;
		std::transform(localizationDiagnosticsMode.begin(), localizationDiagnosticsMode.end(),
			localizationDiagnosticsMode.begin(), [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
	}
	if (localizationDiagnosticsMode != "visual" && localizationDiagnosticsMode != "legacy" &&
		localizationDiagnosticsMode != "compare") localizationDiagnosticsMode = "visual";
	runLegacyLocalizationDiagnostics = localizationDiagnosticsMode == "legacy" ||
		localizationDiagnosticsMode == "compare";
#endif
	Diagnostics::Record("localization-mode", "mode=" + localizationDiagnosticsMode +
		" visualPublishes=true ocrRole=search-prior-only legacyPublishes=false");


	RuntimeStatus::SetMessage(DisplayLanguage::Choose("正在验证游戏画面捕获", "Checking capture"));
	const auto initialCaptureStart = std::chrono::steady_clock::now();
	// Verification only reads the first capture. Release both aliases before
	// the next capture so the pool can reuse the backing immediately.
	const bool isReady = [&] {
		WgcFrameDelivery first;
		CapturePixels snapshot;
		GetMatSnapshot(true, snapshot, nullptr, nullptr, nullptr, &first).get();
		return !snapshot.empty();
	}();
	Diagnostics::Record("app-ready", "snapshot=" + std::string(isReady ? "available" : "empty") +
		" durationMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - initialCaptureStart).count()));
	// First measurement of a session that has a game window: everything the capture path allocates is
	// already in place here, and nothing downstream of it is yet.
	Diagnostics::RecordMemory("app-ready");
	RuntimeStatus::SetLocalization(isReady ? "waiting" : "recovering", {},
		isReady ? DisplayLanguage::Choose("等待游戏界面确认", "Waiting for the game screen") : DisplayLanguage::Choose("未能获取游戏画面", "Could not capture the game"));
	if (Diagnostics::Enabled()) {
		Notification::AddInfo(NotificationDatas("Diagnostics ready. Map detection is active; press M now.", 30));
	}
	return isReady;
}

void App::Thread_Capture() {
    const Diagnostics::ThreadRole threadRole(L"IMao.capture");
    Diagnostics::Record("exploration-capture", "state=start session=" + std::to_string(coordinateSessionId) +
        ThreadWorkTiming::Stamp());
    try {
        CaptureApartment apartment;
        FramePacer pacer;
        uint64_t published = 0;
        // App::Init already read the startup frame out of the capture session. Publishing that same
        // frame here would emit an overlay frame built from stale startup pixels, so the loop only
        // takes frames that arrived after the one it starts on. A backend that reports no sequence
        // (the BitBlt fallback) is numbered here instead - see OverlayPacing::CaptureFrameSource.
        OverlayPacing::CaptureFrameSource frameSource;
        WgcFrameDelivery delivery;
        auto reportAt = std::chrono::steady_clock::now();
        const auto startAt = reportAt;
        int nextSample = 2;
        bool firstFrameMeasured = false;
        // The window capture runs synchronously against the game, so its cost lands in the game's own
        // frame time. Report the per-call average and worst case next to the achieved rate.
        double captureTotalMs = 0, captureMaxMs = 0;
        uint64_t captureAttempts = 0, slowCaptures = 0;
        // A capture that produced no usable pixels (empty, or geometry that does not match the client
        // rect) and a capture whose frame the source numbering refused look identical from the
        // outside - both leave the overlay waiting for a game frame forever - so the two reasons are
        // counted separately and reported next to the achieved rate.
        uint64_t emptyCaptures = 0, unpublishedCaptures = 0;
        auto surfaceRefreshAt=std::chrono::steady_clock::time_point{};
        std::uint64_t surfaceRevision=GameCaptureTarget::Revision();
        while (!allThreadStopFlag.load()) {
            const auto captureStart = ThreadWorkTiming::Read();
            const auto start = captureStart.at;
            if (GameCaptureTarget::Read() && start-surfaceRefreshAt>=std::chrono::milliseconds(250)) {
                std::string surfaceError;const bool ready=GameCaptureTarget::RefreshBrowserSurface(surfaceError);
                surfaceRefreshAt=std::chrono::steady_clock::now();
                if (!ready) RuntimeStatus::SetMessage(surfaceError);
            }
            const auto revision=GameCaptureTarget::Revision();
            if (revision!=surfaceRevision) {
                delivery.DiscardPixels();
                coordinateSuspendRequested=true;mapViewportResetRequested=true;
                overlayFrames.Publish({});overlayVisibility.Publish({});capturedFrames.Publish({});
                surfaceRevision=revision;
            }
            RECT captureRect{};
            if (!GameCaptureTarget::Client(hwnd, captureRect)) {
                delivery.DiscardPixels();
                capturedFrames.Publish({});overlayVisibility.Publish({});
                coordinateSuspendRequested=true;mapViewportResetRequested=true;
                if (GameCaptureTarget::Read() && IsWindow(hwnd)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));continue;
                }
                allThreadStopFlag=true;
                RuntimeStatus::SetCoreState("faulted", DisplayLanguage::Choose("游戏窗口已关闭或不可用", "Game window closed or unavailable"));break;
            }
            const auto geometryRevision=GameCaptureTarget::Revision();
            CapturePixels image;
            uint64_t sequence = 0;
            auto capturedAt = start;
            try {
                // Diagnostic isolation: with capture switched off the loop still runs and still paces
                // itself, but never asks the game for pixels.
                if (!Isolation::Enabled(Isolation::kCapture))
                    GetMatSnapshot(false, image, &sequence, &captureRect, &capturedAt, &delivery).get();
            } catch (const std::exception& error) {
                Diagnostics::Record("capture-frame-error", error.what());
            }
            const auto captureEnd = std::chrono::steady_clock::now();
            const auto captureMs = ThreadWorkTiming::Ms(captureEnd - start);
            if (captureMs >= 50.0) {
                const auto end = ThreadWorkTiming::Read();
                Diagnostics::Record("recovery-worker-timing", "worker=capture session=" + std::to_string(coordinateSessionId) +
                    " sequence=" + std::to_string(sequence) + ThreadWorkTiming::Fields(captureStart, end));
            }
            captureTotalMs += captureMs; captureMaxMs = std::max(captureMaxMs, captureMs); ++captureAttempts;
            const bool slowCapture = captureMs > OverlayPacing::kSlowCaptureMs;
            if (slowCapture) ++slowCaptures;
            // The game can resize between our client-rect read and the capture
            // backend's read. Never publish pixels with incompatible geometry.
            if (image.empty() || image.cols != captureRect.right || image.rows != captureRect.bottom || geometryRevision!=GameCaptureTarget::Revision())
            {
                delivery.DiscardPixels();
                ++emptyCaptures;
                capturedFrames.Publish({});
            }
            else {
                const std::uint64_t frameId = frameSource.Publish(sequence);
                if (frameId == 0) ++unpublishedCaptures;
                else {
                    ReproCapture::Scope reproPublished({{"captureRun", coordinateSessionId}, {"frameId", frameId},
                        {"sourceSequence", sequence}, {"stage", "capture-published"}});
                    ReproCapture::Record("capture-published", {{"capturedSteadyMs",
                        std::chrono::duration_cast<std::chrono::milliseconds>(capturedAt.time_since_epoch()).count()}});
                    // 按当前档位与场景的采集周期动态计算帧有效期，避免低频档位误判帧过期。
                    const auto currentPacing = LocalizationPacing();
                    const auto publishScenario = viewportWindow.Open()
                        ? OverlayPacing::CaptureScenario::BigMap
                        : (isExistMinMap.load()
                            ? (readoutActiveForCapture.load()
                                ? OverlayPacing::CaptureScenario::MinimapReadout
                                : OverlayPacing::CaptureScenario::MinimapVisual)
                            : OverlayPacing::CaptureScenario::Idle);
                    const auto frameMaxAge = OverlayPacing::CaptureFrameMaxAge(
                        OverlayPacing::ResolveBaseCapturePeriod(currentPacing, publishScenario, captureRect.bottom));
                    capturedFrames.Publish({frameId, std::move(image), captureRect, capturedAt, frameMaxAge, geometryRevision});
                    localizationSignal->NotifyCapture();
                    ++published;
                    // Once per session, after a real frame has travelled the whole capture path: this is the
                    // measurement that separates "the tool costs this much to exist" from "it costs this much
                    // to watch the game".
                    if (!firstFrameMeasured) {
                        Diagnostics::RecordMemory("runtime-first-frame");
                        firstFrameMeasured = true;
                    }
                }
            }
            const auto now = std::chrono::steady_clock::now();
            // A session's cost is not settled at the first frame: the map UI, the viewport search and the
            // recognizer all allocate later. On 2026-10-02 a session went from 592 MB to 1575 MB inside ten
            // seconds of the map opening, and five-second spacing could not say which second carried it.
            // The first half minute is therefore sampled every two seconds, then every five, thirty and
            // sixty - dense enough to catch a step, sparse enough to leave the log readable.
            const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - startAt).count();
            if (elapsed >= nextSample) {
                Diagnostics::RecordMemory("runtime-" + std::to_string(elapsed) + "s");
                nextSample = elapsed < 30 ? static_cast<int>(elapsed) + 2
                    : elapsed < 60 ? static_cast<int>(elapsed) + 5
                    : elapsed < 300 ? static_cast<int>(elapsed) + 30
                    : static_cast<int>(elapsed) + 60;
            }
            // 按“性能档位 × 当前场景”动态决定采集周期，并同步下发给 WGC MinUpdateInterval 在源头限频。
            const auto presented = presentedOverlay.Read();
            const bool presentedRecent = (presented->mapVisible || presented->minimapVisible) &&
                now - presented->presentedAt < std::chrono::milliseconds(500);
            const auto scenario = (viewportWindow.Open() || (presentedRecent && presented->mapVisible))
                ? OverlayPacing::CaptureScenario::BigMap
                : ((isExistMinMap.load() || (presentedRecent && presented->minimapVisible))
                    ? (readoutActiveForCapture.load()
                        ? OverlayPacing::CaptureScenario::MinimapReadout
                        : OverlayPacing::CaptureScenario::MinimapVisual)
                    : OverlayPacing::CaptureScenario::Idle);
            const auto pacing = LocalizationPacing();
            auto baseCapturePeriod = OverlayPacing::ResolveBaseCapturePeriod(pacing, scenario, captureRect.bottom);
            if ((scenario==OverlayPacing::CaptureScenario::MinimapVisual ||
                 scenario==OverlayPacing::CaptureScenario::MinimapReadout) &&
                DirectionHud::Vision::requested.load(std::memory_order_relaxed))
                baseCapturePeriod=std::min(baseCapturePeriod,std::chrono::microseconds(33333));
            auto capture = graphicsCapture ? graphicsCapture->Getcapture() : nullptr;
            const bool sourcePaced = capture && capture->SetMinUpdateInterval(baseCapturePeriod);
            const auto capturePeriod = baseCapturePeriod +
                (slowCapture ? OverlayPacing::kSlowCaptureBackoff : std::chrono::microseconds::zero());
            if (now - reportAt >= std::chrono::seconds(2)) {
                if (FrameStorage::verboseTrace && FrameStorage::ActiveAllocator()) {
                    const auto publishedPixels = capturedFrames.Read();
                    const auto cursorPixels = GamepadCursorGeometry::Shared().Read();
                    const cv::Mat noPixels;
                    const cv::Mat& presentedPixels = presented->capture ? presented->capture->image.Storage() : noPixels;
                    const cv::Mat& cursorImage = cursorPixels && cursorPixels->capture ? cursorPixels->capture->image.Storage() : noPixels;
                    FrameStorage::Report("capture-cadence", publishedPixels->image.Storage(), presentedPixels, cursorImage,
                        featureResources ? featureResources->map.imgDescriptors : noPixels);
                }
                Diagnostics::Record("capture-cadence", "fps=" + std::to_string(published /
                    std::chrono::duration<double>(now - reportAt).count()) + " independentOfLocalization=1" +
                    " profile=" + std::string(OverlayPacing::PerformanceProfileName(pacing.profile)) +
                    " scenario=" + std::string(OverlayPacing::CaptureScenarioName(scenario)) +
                    " captureAvgMs=" + std::to_string(captureAttempts ? captureTotalMs / captureAttempts : 0.0) +
                    " captureMaxMs=" + std::to_string(captureMaxMs) +
                    " captureSlow=" + std::to_string(slowCaptures) +
                    " captureEmpty=" + std::to_string(emptyCaptures) +
                    " captureUnpublished=" + std::to_string(unpublishedCaptures) +
                    " wgcCopiesAvoided=" + std::to_string(delivery.copiesAvoided) +
                    " wgcBytesAvoided=" + std::to_string(delivery.bytesAvoided) +
                    " capturePeriodMs=" + std::to_string(capturePeriod.count() / 1000.0));
                published = 0; reportAt = now;
                captureTotalMs = 0; captureMaxMs = 0; captureAttempts = 0; slowCaptures = 0;
                emptyCaptures = 0; unpublishedCaptures = 0;
                delivery.copiesAvoided = delivery.bytesAvoided = 0;
            }
            const auto deadline = start + capturePeriod;
            // With WGC pacing the OCR source, polling on a second independent
            // timer can leave a new frame idle for an entire readout interval.
            // Keep the original timer for backoff, unsupported sessions, cloud
            // capture and other scenarios. A timeout still runs freshness checks.
            if (sourcePaced && scenario == OverlayPacing::CaptureScenario::MinimapReadout &&
                !slowCapture && sequence != 0 && !GameCaptureTarget::Read()) {
                capture->WaitForAdvance(sequence, deadline);
            } else {
                pacer.WaitForCapture(deadline, allThreadStopFlag);
            }
        }
    } catch (const std::exception& error) {
        Diagnostics::Record("capture-worker-error", error.what());
        allThreadStopFlag = true;
    } catch (...) {
        Diagnostics::Record("capture-worker-error", "unknown native exception");
        allThreadStopFlag = true;
    }
    capturedFrames.Publish({});
    overlayVisibility.Publish({});
    Diagnostics::Record("exploration-capture", "state=stop session=" + std::to_string(coordinateSessionId) +
        ThreadWorkTiming::Stamp());
}

winrt::IAsyncAction App::Start() {
	co_await winrt::resume_background();
    const Diagnostics::ThreadRole threadRole(L"IMao.localization");
	auto startTime = std::chrono::high_resolution_clock::now();
	int cycleTime = 100;
    uint64_t lastLocalizedFrame = 0;
	auto lastMapCycleReport = std::chrono::steady_clock::time_point{};
    auto lastMinimapCycleReport = std::chrono::steady_clock::time_point{};
	// The in-game status bar prints this number, so publishing it per frame made the overlay's own
	// frame content change on every iteration and defeated OverlayPacing::ShouldPresentFrame: the
	// window was then re-presented - and the whole screen recomposited for the game - even when
	// nothing else had changed. Report the window's mean instead, once per window.
	long long frameWindowTotalMs = 0;
	long long frameWindowSamples = 0;
	auto frameWindowStartedAt = std::chrono::steady_clock::now();
	while (!allThreadStopFlag) {
        localizationLatency.SetStage("loop-start", lastLocalizedFrame);
        const auto wakeVersion = localizationSignal->Snapshot();
        std::optional<CoordinateHandoff::Clock::time_point> waitDeadline;
        bool waitOnCaptures = true, cycleProcessed = false;
        {
        // End all local pixel aliases before waiting. Asynchronous and displayed
        // frame owners keep their own immutable image/geometry pairs.
        localizationLatency.SetStage("capture-read", lastLocalizedFrame);
        const auto latest = capturedFrames.Read();
        // Release the localizer's source crops even if capture has stopped.
        // Keep the last verified fix and predictor through an Unknown gap.
        if (activeViewportWindow && !viewportWindow.Current(activeViewportWindow)) {
            if (activeMapViewportRequestId) {
                Diagnostics::Record("map-viewport-retired", "session=" + std::to_string(coordinateSessionId) +
                    " request=" + std::to_string(activeMapViewportRequestId) + " reason=map-state");
            }
            ReleaseViewportRequests();
            activeViewportWindow = 0;
        }
        localizationLatency.SetStage("service-check", latest->frameId);
        auto captureReadTrace = FrameStorage::Observe(latest->image.Storage(), FrameStorage::ReaderRole::Localizer, latest->frameId);
        const auto serviceNow = CoordinateHandoff::Clock::now();
        const bool newCapture = latest->frameId != lastLocalizedFrame;
        const bool serviceContext = lastCoordinateVisible && !viewportWindow.Open() && isExistMinMap.load() &&
            CaptureContinuity::CanService(isWindowFocused.load(), coordinateSuspendRequested.load(),
                !latest->image.empty() && latest->frameId != 0, latest->capturedAt, serviceNow);
        const bool serviceCaptureFresh = CaptureContinuity::Fresh(!latest->image.empty() && latest->frameId != 0,
            latest->capturedAt, serviceNow, latest->maximumAge);
        bool resultReady = false;
        if (serviceContext) {
            LocalizationLatencyTrace::Scope phase(localizationLatency, "result-ready-check", latest->frameId);
            resultReady = IdentifyWorldCoordinates::HasLatestResult() || readoutVisualWorker.HasResult();
        }
        const auto pacing = LocalizationPacing();
        readoutActiveForCapture.store(coordinateHandoff.ReadoutActive());
        const bool timerReady = serviceContext && serviceCaptureFresh && coordinateHandoff.ReadoutActive() && !ocrRequestInFlight &&
            latest->frameId != lastOcrSubmittedFrame && serviceNow - lastOcrSubmitAt >= std::chrono::milliseconds(50) &&
            readoutWorkSchedule.SubmissionDue(serviceNow, pacing.ocrSubmissionInterval);
        if (latest->image.empty() || (!newCapture && !resultReady && !timerReady)) {
            if (latest->image.empty()) overlayFrames.Publish({});
            auto deadline = serviceNow + std::chrono::milliseconds(100);
            if (serviceContext && serviceCaptureFresh && coordinateHandoff.ReadoutActive() && !ocrRequestInFlight && latest->frameId != lastOcrSubmittedFrame)
                deadline = std::max(lastOcrSubmitAt + std::chrono::milliseconds(50),
                    readoutWorkSchedule.NextSubmission(serviceNow, pacing.ocrSubmissionInterval));
            waitDeadline = deadline;
        } else {
        localizationServiceOnly = !newCapture;
        const CapturedFrame captured = *latest;
        ReproCapture::Scope reproFrame({{"captureRun", coordinateSessionId}, {"frameId", captured.frameId},
            {"stage", "localization"}});
        const auto cycleStarted = std::chrono::steady_clock::now();
        localizationLatency.SetStage("context-update", captured.frameId);
        double mapPredictMs = 0.0, mapResultMs = 0.0, mapSearchMs = 0.0, mapFilterMs = 0.0;
        bool measuredMapCycle = false;
        double minimapPositionMs = 0.0, minimapFilterMs = 0.0;
        bool minimapPositionKnown = false, minimapFilterRan = false;
        lastLocalizedFrame = snapshotFrameId = captured.frameId;
        snapshotCapturedAt = captured.capturedAt;
        const bool geometryChanged=snapshotGeometryRevision!=captured.geometryRevision;
        snapshotGeometryRevision=captured.geometryRevision;
        rect = captured.clientRect;
        const auto& currentSnapshot = captured.image;
        MapViewportPrediction renderedViewport;
        const bool captureFresh = captured.geometryRevision==GameCaptureTarget::Revision() && !currentSnapshot.empty() &&
            std::chrono::steady_clock::now() - captured.capturedAt < captured.maximumAge;

		if (coordinateSuspendRequested.exchange(false) || geometryChanged) {
			SuspendPlayerLocationForMapTransition();
		}
		if (coordinateResumeRequested.exchange(false)) {
			BeginMinimapReacquisition();
		}
		if (mapViewportResetRequested.exchange(false) || geometryChanged) {
			ResetMapViewport();
		}
		const auto opening = viewportWindow.FirstFrame();
		if (opening && opening != activeViewportWindow && snapshotFrameId >= opening) {
			BeginMapViewportSession();
			activeViewportWindow = opening;
		}

		// The full-screen map has its own asynchronous localizer.  Main capture
		// and drawing only consume its latest accepted viewport or a lightweight
		// frame-to-frame prediction; they never wait for SURF matching.
		if (viewportWindow.Current(activeViewportWindow) and enabledMapShowItem and captureFresh and isWindowFocused.load()) {
            LocalizationLatencyTrace::Scope phase(localizationLatency, "bigmap-work", captured.frameId);
            measuredMapCycle = true;
            const auto predictStarted = std::chrono::steady_clock::now();
			RuntimeStatus::SetLocalization("mapLocating", {}, DisplayLanguage::Choose("正在识别大地图视口", "Reading map viewport"));
			imguiWindowsHeight = rect.bottom;
			imguiWindowsWidth = rect.right;

			const auto now = std::chrono::steady_clock::now();
			MapViewportPrediction prediction;
			bool viewportFrameAnchored = false;
			bool minorMapMotion = false;
			int predictionInliers = 0;
			double predictionScale = 1.0;
			const Mat mapCrop = ImageProcessing::CropToMapCenterArea(currentSnapshot, rect);
			MapViewportFrame frame;
			bool framePredictionChanged = false;
			{
				std::scoped_lock lock(mapViewportMutex);
				framePredictionChanged = mapViewportPredictor.ObserveFrame(mapCrop, prediction,
					&predictionInliers, &predictionScale);
				if (!mapCrop.empty()) frame = {mapCrop.size(), mapViewportPredictor.TrackingFrame()};
				// The predictor's answer is "this frame moved", which is what the search gate below
				// needs and is the only per-frame motion signal that costs nothing: it is computed
				// from the captured crops the predictor already compares.
				if (framePredictionChanged) lastMapViewportMotionAt = now;
				if (framePredictionChanged) {
					static auto lastFramePredictionReport = std::chrono::steady_clock::time_point{};
					if (now - lastFramePredictionReport >= std::chrono::milliseconds(250)) {
						Diagnostics::Record("map-viewport-prediction", "mode=frame inliers=" +
							std::to_string(predictionInliers) + " scale=" + std::to_string(predictionScale));
						lastFramePredictionReport = now;
					}
				}
				mapViewportPredictor.GetPrediction(prediction);
				observedMapViewportRevision = prediction.revision;
			}
            mapPredictMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - predictStarted).count();
            const auto resultStarted = std::chrono::steady_clock::now();
			ProcessMapViewportResult(currentSnapshot, frame);
			{
				std::scoped_lock lock(mapViewportMutex);
				mapViewportPredictor.GetPrediction(prediction);
				viewportFrameAnchored = mapViewportPredictor.IsCurrentFrameAnchored();
				minorMapMotion = mapViewportPredictor.SmallVerifiedMotion();
				if (mapViewportRequestFrame && mapViewportRequestFrame->frameId < snapshotFrameId)
					mapViewportRequestFrame->trail.Record(frame.tracking);
			}
            mapResultMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - resultStarted).count();
            const auto searchStarted = std::chrono::steady_clock::now();

            if (mapViewportRequestInFlight.has_value() && mapViewportRequestFrame.has_value() &&
                mapViewportFreshness.Due(lastMapViewportScope == MapViewportSearchScope::Global,
                    std::chrono::duration_cast<std::chrono::milliseconds>(now-mapViewportRequestSubmittedAt).count(),
                    std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count())) {
                const auto& source = *mapViewportRequestFrame;
                bool openingFade = false;
                const bool bridgeable = source.clientRect.right == rect.right && source.clientRect.bottom == rect.bottom &&
                    source.frame.Compatible(frame) &&
                    MapViewportPredictor::CanRetainRequestFrame(source.frame.tracking, frame.tracking,
                        mapViewportFreshness.AfterOpeningPreview() ? &openingFade : nullptr);
                if (mapViewportFreshness.Observe(bridgeable, openingFade)) {
                    Diagnostics::Record("map-viewport-cancelled-stale", "request=" +
                        std::to_string(activeMapViewportRequestId) + " frame=" + std::to_string(snapshotFrameId) +
                        " ageMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                            now-mapViewportRequestSubmittedAt).count()) +
                        (openingFade ? " reason=terrain-appeared" : " reason=bridge-lost"));
                    MapViewportLocalizer::CancelPending();
                    mapViewportRequestInFlight.reset();
                    mapViewportRequestFrame.reset();
                    activeMapViewportRequestId = 0;
                    lastMapViewportSubmitAt = {};
                }
            }

			// Abandon a search that has stopped answering. Without this the map stays blind for as
			// long as the worker takes, and the submit gate below can never reopen.
			if (mapViewportRequestInFlight.has_value() &&
				now - mapViewportRequestSubmittedAt >
					std::chrono::milliseconds(kMapViewportRequestDeadlineMs)) {
				Diagnostics::Record("map-viewport-timeout", "frame=" + std::to_string(snapshotFrameId) +
					" request=" + std::to_string(activeMapViewportRequestId) + " waitedMs=" +
					std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
						now - mapViewportRequestSubmittedAt).count()));
				MapViewportLocalizer::CancelPending();
				mapViewportRequestInFlight.reset();
				mapViewportRequestFrame.reset();
				activeMapViewportRequestId = 0;
				lastMapViewportSubmitAt = {};
			}

			if (!mapViewportRequestInFlight.has_value()) {
				const auto decision = ViewportSchedule::Decide({now, lastMapViewportSubmitAt, lastMapViewportMotionAt,
					lastMapViewportFixMilliseconds.load(), pacing.bigMapDragCalibrationInterval, viewportFrameAnchored,
					activeWorldSearchPrior.has_value(), bool(featureResources), framePredictionChanged ? predictionScale : 1.0,
					minorMapMotion, refreshOpeningPending},
					prediction, mapViewportGlobalDeferredSince);
				using Event = ViewportSchedule::Decision::Event;
				if (decision.event == Event::Moving) Diagnostics::Record("map-viewport-defer", "reason=map-moving");
				if (decision.event == Event::Limit || decision.event == Event::Settled) {
					Diagnostics::Record("map-viewport-defer", std::string(decision.event == Event::Limit ?
						"reason=limit waitedMs=" : "reason=map-settled waitedMs=") + std::to_string(decision.waited));
				}
				if (decision.submit) {
					std::optional<WorldSearchPrior> prior;
					if (decision.usePrediction) prior = worldSearchPriorIndex.Build(*featureResources,
						prediction.centerMapCoordinate, 512.0, prediction.sceneId);
					else if (decision.usePrior) prior = activeWorldSearchPrior;
					SubmitMapViewportSearch(currentSnapshot, frame, decision.global() ? MapViewportSearchScope::Global :
						MapViewportSearchScope::Local512, prior);
				}
			}

            mapSearchMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - searchStarted).count();
            const auto filterStarted = std::chrono::steady_clock::now();
			if (viewportFrameAnchored && prediction.sceneId != 0 && prediction.captureCorners.size() == 4 && prediction.confidence >= 2) {
                renderedViewport = prediction;
				const Coordinate predictedCenterROC = RelativeCoordinates::ImgMapCoordToROC(
					prediction.centerMapCoordinate, prediction.sceneId);
				DrawItemOnGameMap::UpdateCenterPointNearItemsData(predictedCenterROC,
					prediction.captureCorners, rect, prediction.sceneId);
			}
            mapFilterMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - filterStarted).count();

			cycleTime = pacing.mapUpdateCycleMs;
		}else {
			DrawItemOnGameMap::ClearNearItemsData();
		}


		// Minimap coordinate recognition is valid only while the gameplay HUD is
		// visible and focused. A UI generation change invalidates queued OCR.
		const bool coordinateVisible = isExistMinMap.load() && !viewportWindow.Open() &&
			isWindowFocused.load() && CaptureContinuity::Retain(!currentSnapshot.empty() && captured.frameId != 0,
                captured.capturedAt, std::chrono::steady_clock::now()) && !Isolation::Enabled(Isolation::kLocalization);
        if (!captureFresh) localizationServiceOnly = true;
		if (coordinateVisible != lastCoordinateVisible) {
			lastCoordinateVisible = coordinateVisible;
			++coordinateUiGeneration;
			globalVisualConfirmation.Reset();
			minimapResumePolicy.Reset();
			coordinateHandoff.Reset();
            ocrCoordinateGate.Reset();
            readoutRegion = {};
            readoutRetry = {};
            retryReadoutCapture.store(false);
            lastPositionCapturedAt = {};
            lastOcrSubmittedFrame = 0;
            if (!coordinateVisible) { coordinateRecoveryStartedAt.reset(); GlobalVisualLocalizer::CancelPending(); }
		}
		coordinateRecovery.SetVisible(coordinateVisible);
        // The very first visible frame is still Uninitialized. Waiting for
        // Recovering here would spend an entire tracking tick before starting.
        recoverySchedule.SetContext(coordinateSessionId, coordinateUiGeneration,
            coordinateVisible && playerCurrentSceneId == 0 && !coordinateHandoff.ReadoutActive() &&
            (coordinateRecovery.State() == CoordinateLockState::Uninitialized ||
                coordinateRecovery.ShouldRequestRecognition()), CoordinateHandoff::Clock::now());
		if (coordinateVisible) {
			Coordinate playerROC;
			float minMapRadius;

			imguiWindowsHeight = minMapBottomPoint.y + 10;//在绘制小地图区域 缩写imgui透明窗口范围
			imguiWindowsWidth = rect.right * 0.3;

            localizationLatency.SetStage("minimap-position", captured.frameId);
            const auto minimapPositionStarted = std::chrono::steady_clock::now();
            minimapPositionKnown = GetMinMapPlayerROC(currentSnapshot, playerROC, minMapRadius);
            localizationLatency.SetStage("minimap-layout", captured.frameId);
            minimapPositionMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - minimapPositionStarted).count();
			if (minimapPositionKnown) {
                // The accepted position and its captured image are the only layout anchor.
                // Real image tracking supplies screen motion; never predict or smooth a second center.
                const auto renderNow = std::chrono::steady_clock::now();
                if (renderNow - lastRenderPositionLogAt >= std::chrono::seconds(1)) {
                    lastRenderPositionLogAt = renderNow;
                    Diagnostics::Record("minimap-render-position", std::string("mode=") +
                        (coordinateHandoff.ReadoutActive() ? "readout-direct" : "visual-direct") +
                        " fixAgeMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                            renderNow - lastTrustedConfirmAt).count()) +
                        " drawn=" + std::to_string(enabledMinMapShowItem.load()));
                }
				if (enabledMinMapShowItem) {
                    LocalizationLatencyTrace::Scope phase(localizationLatency, "minimap-filter", captured.frameId);
                    const auto minimapFilterStarted = std::chrono::steady_clock::now();
					DrawItemOnMinMap::UpdatePlayerNearItemsData(rect, playerROC, minMapRadius, playerCurrentSceneId, minimapTerrainScale);
                    minimapFilterMs = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - minimapFilterStarted).count();
                    minimapFilterRan = true;
				}
				else {
					DrawItemOnMinMap::ClearNearItemsData();
				}
            } else {
                DrawItemOnMinMap::ClearNearItemsData();
                // This frame could not place the player, so the marker set was just thrown away.
                // A marker that appears to flicker is either this or the set itself changing;
                // one record a second is enough to tell those apart without drowning the log.
                const auto clearNow = CoordinateRecoveryController::Clock::now();
                if (clearNow - lastMinimapClearReportAt >= std::chrono::seconds(1)) {
                    lastMinimapClearReportAt = clearNow;
                    const auto status = RuntimeStatus::Snapshot();
                    Diagnostics::Record("minimap-markers-cleared", "state=" + std::string(
                        CoordinateRecoveryController::StateName(coordinateRecovery.State())) +
                        " lock=" + std::to_string(playerLocationLock.valid) + " scene=" +
                        std::to_string(playerCurrentSceneId) + " keypoints=" +
                        std::to_string(status.minimapRetainedKeypoints) + " stalling=" +
                        std::to_string(LocalTrackingStalled(clearNow)) + " trustedAgeMs=" +
                        std::to_string(coordinateRecovery.TrustedAgeMilliseconds(clearNow)));
                }
            }

            const auto serviceAt = CoordinateHandoff::Clock::now();
            const bool confirming = minimapResumePolicy.AwaitingConfirmation() || globalVisualConfirmation.Pending() ||
                visualRecoveryHints.AllowReadoutRetry(visualHintVersion, serviceAt);
            cycleTime = coordinateHandoff.ReadoutActive()
                ? static_cast<int>(ReadoutWorkSchedule::ServiceInterval().count())
                : recoverySchedule.CycleMs(pacing.minMapUpdateCycleMs, serviceAt, confirming);
		}else{
			DrawItemOnMinMap::ClearNearItemsData();
		}

        const auto publishStarted = std::chrono::steady_clock::now();
		PublishOverlayFrame(captured, renderedViewport);
        const auto publishedAt = std::chrono::steady_clock::now();
        localizationLatency.SetStage("cycle-tail", captured.frameId);
        if (coordinateVisible && publishedAt - lastMinimapCycleReport >= std::chrono::seconds(2)) {
            lastMinimapCycleReport = publishedAt;
            const auto published = overlayFrames.Read();
            Diagnostics::Record("minimap-overlay-cycle", "frame=" + std::to_string(captured.frameId) +
                " publishedFrame=" + std::to_string(published->frameId) +
                " scene=" + std::to_string(playerCurrentSceneId) +
                " positionKnown=" + std::to_string(minimapPositionKnown) +
                " positionMs=" + std::to_string(minimapPositionMs) +
                " filterRan=" + std::to_string(minimapFilterRan) +
                " filterMs=" + std::to_string(minimapFilterMs) +
                " publishMs=" + std::to_string(std::chrono::duration<double, std::milli>(publishedAt - publishStarted).count()) +
                " cycleMs=" + std::to_string(std::chrono::duration<double, std::milli>(publishedAt - cycleStarted).count()) +
                " captureAgeAtStartMs=" + std::to_string(std::chrono::duration<double, std::milli>(cycleStarted - captured.capturedAt).count()) +
                " publishedAgeMs=" + std::to_string(std::chrono::duration<double, std::milli>(publishedAt - published->capturedAt).count()) +
                " maximumAgeMs=" + std::to_string(published->maximumAge.count()) +
                " updateMinimapMs=" + std::to_string(updateMinMapDataCycleTime.load()) +
                " minimapVisible=" + std::to_string(published->minimapVisible) +
                " reliable=" + std::to_string(published->minimapMotion.reliable) +
                " markers=" + std::to_string(published->minimapMarkers.markers.size()));
        }
        if (measuredMapCycle && publishedAt - lastMapCycleReport >= std::chrono::seconds(2)) {
            lastMapCycleReport = publishedAt;
            // Sample one completed cycle, including mutex waits. The asynchronous
            // solver's durationMs is not the cost of producing this marker frame.
            const auto published = overlayFrames.Read();
            Diagnostics::Record("map-overlay-cycle", "frame=" + std::to_string(captured.frameId) +
                " publishedFrame=" + std::to_string(published->frameId) +
                " scene=" + std::to_string(renderedViewport.sceneId) +
                " confidence=" + std::to_string(renderedViewport.confidence) +
                " predictMs=" + std::to_string(mapPredictMs) +
                " resultMs=" + std::to_string(mapResultMs) +
                " searchMs=" + std::to_string(mapSearchMs) +
                " filterMs=" + std::to_string(mapFilterMs) +
                " publishMs=" + std::to_string(std::chrono::duration<double, std::milli>(publishedAt - publishStarted).count()) +
                " cycleMs=" + std::to_string(std::chrono::duration<double, std::milli>(publishedAt - cycleStarted).count()) +
                " captureAgeAtStartMs=" + std::to_string(std::chrono::duration<double, std::milli>(cycleStarted - captured.capturedAt).count()) +
                " captureAgeAtEndMs=" + std::to_string(std::chrono::duration<double, std::milli>(publishedAt - captured.capturedAt).count()) +
                " publishedAgeMs=" + std::to_string(std::chrono::duration<double, std::milli>(publishedAt - published->capturedAt).count()) +
                " maximumAgeMs=" + std::to_string(published->maximumAge.count()) +
                " updateMapMs=" + std::to_string(updateMapDataCycleTime.load()) +
                " updateMinimapMs=" + std::to_string(updateMinMapDataCycleTime.load()) +
                " mapVisible=" + std::to_string(published->mapVisible) +
                " reliable=" + std::to_string(published->mapMotion.reliable) +
                " markers=" + std::to_string(published->mapMarkers.markers.size()));
        }
		auto endTime = std::chrono::high_resolution_clock::now();
		auto elapsedTime = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();
		frameWindowTotalMs += elapsedTime;
		if (++frameWindowSamples >= 8 && endTime - frameWindowStartedAt >= std::chrono::seconds(1)) {
			RuntimeStatus::SetFrameMilliseconds(static_cast<int>(frameWindowTotalMs / frameWindowSamples));
			frameWindowTotalMs = 0; frameWindowSamples = 0; frameWindowStartedAt = endTime;
		}
		if (elapsedTime < cycleTime) {
            auto deadline = CoordinateHandoff::Clock::now() + std::chrono::milliseconds(cycleTime - elapsedTime);
            if (CaptureContinuity::Fresh(true,snapshotCapturedAt,CoordinateHandoff::Clock::now(),captured.maximumAge) &&
                coordinateHandoff.ReadoutActive() && !ocrRequestInFlight && snapshotFrameId != lastOcrSubmittedFrame)
                deadline = std::min(deadline, std::max(lastOcrSubmitAt + std::chrono::milliseconds(50),
                    readoutWorkSchedule.NextSubmission(CoordinateHandoff::Clock::now(), pacing.ocrSubmissionInterval)));
            waitDeadline = deadline;
            waitOnCaptures = coordinateHandoff.ReadoutActive();
		}
        cycleProcessed = true;
        }
        } // latest, captured, currentSnapshot and their diagnostic lease expire here.
        localizationLatency.SetStage("loop-wait", lastLocalizedFrame);
        if (waitDeadline) localizationSignal->WaitUntil(wakeVersion, *waitDeadline, waitOnCaptures);
        if (cycleProcessed) startTime = std::chrono::high_resolution_clock::now();
	}
}

winrt::IAsyncAction App::GetMatSnapshot(bool isTaketAsync, CapturePixels& result, uint64_t* frameSequence,
    const RECT* requestedRect, std::chrono::steady_clock::time_point* capturedAt, WgcFrameDelivery* delivery) {
	FrameStorage::Scope allocationOrigin(FrameStorage::Origin::CaptureDelivery);
	const auto waitStart = std::chrono::steady_clock::now();
    const RECT captureRect = requestedRect ? *requestedRect : rect;
	Mat temp;
    const auto checkBrowser = [&](const GameCaptureTarget::Selection& cloud, std::optional<RECT> content, uint64_t sequence) {
        if ((capturedAt && *capturedAt < cloud.validSince) || cloud.window != hwnd ||
            GetDpiForWindow(hwnd) != cloud.dpi) return false;
        if (GameCaptureTarget::RefineContent(cloud,content,sequence)) {
            coordinateSuspendRequested=true;mapViewportResetRequested=true;
            overlayFrames.Publish({});overlayVisibility.Publish({});capturedFrames.Publish({});
            Diagnostics::Record("capture-frame-rejected", "automatic video bounds changed");
            return false;
        }
        return true;
    };
	if (bitBltCapture.has_value()) {
        const auto cloud = GameCaptureTarget::Read();
        if (cloud) {
            result = {};
            if (capturedAt) *capturedAt = waitStart;
            RECT area{};
            std::optional<RECT> content;
            if (BrowserFrame::ReadPrintWindow(*bitBltCapture,*cloud,isTaketAsync,temp,content) &&
                checkBrowser(*cloud,content,++browserPrintSequence) &&
                GameCaptureTarget::Area(hwnd,area) && cloud->revision == GameCaptureTarget::Revision() &&
                area.right-area.left == captureRect.right && area.bottom-area.top == captureRect.bottom) {
                result = BrowserFrame::View(temp,area);
            } else if (isTaketAsync) {
                Diagnostics::Record("capture-frame-rejected", "PrintWindow failed, blank frame or changed browser geometry");
            }
        } else {
            bitBltCapture->GetSnapshot_PrintWindow(temp);
            result = std::move(temp);
        }
		if (isTaketAsync) {
			Diagnostics::Record("first-frame-wait", std::string(cloud ? "capture=printwindow" : "capture=bitblt") + " durationMs=" + std::to_string(
				std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - waitStart).count()) +
				" ready=" + std::to_string(!result.empty()));
		}
		co_return;
	}
	else if (graphicsCapture.has_value()) {
		std::uint64_t diagnosticSequence = 0;
		auto* sequenceOutput = frameSequence ? frameSequence : &diagnosticSequence;
		nlohmann::json readbackInfo;
		// Return provenance atomically with pixels even if recording starts during this read.
		auto* readbackOutput = &readbackInfo;
		const bool captured = isTaketAsync
			? graphicsCapture->WaitForFirstFrame(temp, std::chrono::milliseconds(1500), sequenceOutput, readbackOutput, delivery)
			: graphicsCapture->GetLatestFrame(temp, sequenceOutput, capturedAt, readbackOutput, delivery);
		if (!captured || temp.empty()) {
			result = {};
			if (isTaketAsync) {
				Diagnostics::Record("first-frame-wait", "capture=wgc durationMs=" + std::to_string(
					std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - waitStart).count()) +
					" ready=false");
			}
			co_return;
		}
		ReproCapture::Scope reproCapture({{"captureRun", coordinateSessionId},
			{"sourceSequence", *sequenceOutput}, {"stage", "capture"}});
		const auto directory = ReproCapture::Active() ? Diagnostics::SessionDirectory() : std::string{};
		const bool recordPixels = !directory.empty() && (directory != diagnosticLastDirectory ||
			*sequenceOutput != diagnosticLastSourceSequence);
        const auto* packedLayout = delivery && !delivery->Layout().slots.empty()
            ? &delivery->Layout() : nullptr;
        const auto frameSize = packedLayout ? packedLayout->size : temp.size();
		if (recordPixels) {
			diagnosticLastDirectory = directory;
			diagnosticLastSourceSequence = *sequenceOutput;
            cv::Mat recording;
            if (packedLayout) packedLayout->Expand(temp, recording);
            else recording = temp;
            ReproCapture::ImageShared("wgc", recording, readbackInfo);
		}
        ClientCapture::Geometry geometry;
        std::string geometryError;
        const auto rejectCrop = [&](const std::string& reason) {
            result = {};
            Diagnostics::Record("capture-frame-rejected", reason +
                " frame=" + std::to_string(frameSize.width) + "x" + std::to_string(frameSize.height) +
                " client=" + std::to_string(captureRect.right) + "x" + std::to_string(captureRect.bottom));
            if (recordPixels) ReproCapture::Record("client-crop-rejected", {{"reason",reason},{"readback",readbackInfo}});
        };
        if (!ClientCapture::Query(hwnd,geometry,geometryError)) {
            rejectCrop(geometryError);co_return;
        }
        // Configure future ROI readback even when the current frame belongs to the old
        // window size. The producer and consumer must use exactly the same client origin.
        const auto desired = ClientCapture::Resolve(geometry,
            geometry.frameBounds.right-geometry.frameBounds.left,
            geometry.frameBounds.bottom-geometry.frameBounds.top,
            geometry.clientRect.right,geometry.clientRect.bottom,geometryError);
        if (!desired) { rejectCrop(geometryError);co_return; }
        if(const auto cloud=GameCaptureTarget::Read()) {
            auto rawClient=ClientCapture::Resolve(geometry,frameSize.width,frameSize.height,geometry.clientRect.right,geometry.clientRect.bottom,geometryError);
            if(!rawClient || packedLayout || readbackInfo.value("partial",false)) {rejectCrop("browser geometry requires full frame");co_return;}
            const auto client = temp(cv::Rect(rawClient->x,rawClient->y,rawClient->width,rawClient->height));
            std::optional<RECT> content;
            if (!BrowserFrame::Inspect(client,*cloud,content) || !checkBrowser(*cloud,content,*sequenceOutput)) {
                rejectCrop("invalid browser geometry or empty video surface");co_return;
            }
        }
        RECT gameArea{};
        if (!GameCaptureTarget::Area(hwnd,gameArea)) { rejectCrop("selected game area invalidated");co_return; }
        const ClientCapture::Crop desiredGame{desired->x+gameArea.left,desired->y+gameArea.top,gameArea.right-gameArea.left,gameArea.bottom-gameArea.top};
        if (desiredGame.width!=captureRect.right || desiredGame.height!=captureRect.bottom) { rejectCrop("game viewport size changed");co_return; }
        if (auto capture = graphicsCapture->Getcapture())
            capture->SetClientGeometry(desiredGame.x,desiredGame.y,desiredGame.width,desiredGame.height);
        auto crop = ClientCapture::Resolve(geometry,frameSize.width,frameSize.height,
            geometry.clientRect.right,geometry.clientRect.bottom,geometryError);
        if (!crop) { rejectCrop(geometryError);co_return; }
        crop=ClientCapture::Crop{crop->x+gameArea.left,crop->y+gameArea.top,desiredGame.width,desiredGame.height};
        std::optional<ClientCapture::Crop> configured;
        const auto prior = readbackInfo.find("configuredClient");
        if (prior != readbackInfo.end() && prior->is_array() && prior->size() == 4)
            configured = ClientCapture::Crop{(*prior)[0].get<int>(),(*prior)[1].get<int>(),
                (*prior)[2].get<int>(),(*prior)[3].get<int>()};
        if (!ClientCapture::AcceptReadback(*crop,readbackInfo.value("partial",false),configured)) {
            rejectCrop("ROI readback geometry does not match current client crop");co_return;
        }
        const cv::Rect clientRoi(crop->x,crop->y,crop->width,crop->height);
        if (recordPixels) {
            const auto& origin=geometry.clientScreenOrigin;const auto& bounds=geometry.frameBounds;
            ReproCapture::Record("client-crop", {{"parentStage", "wgc"}, {"storage", "crop-reference"},
                {"crop", {crop->x,crop->y,crop->width,crop->height}},
                {"clientOriginKnown", true}, {"clientScreenOrigin", {origin.x, origin.y}},
                {"frameBoundsKnown", true}, {"frameBoundsHresult", 0},
                {"frameBounds", {bounds.left, bounds.top, bounds.right, bounds.bottom}},
                {"capturedSteadyMs", capturedAt ? std::chrono::duration_cast<std::chrono::milliseconds>(capturedAt->time_since_epoch()).count() : 0}});
        }
        result = packedLayout ? packedLayout->ClientView(temp, clientRoi) : CapturePixels(temp(clientRoi));
        if (result.empty()) { rejectCrop("invalid packed client storage"); co_return; }
		if (isTaketAsync) {
			Diagnostics::Record("first-frame-wait", "capture=wgc durationMs=" + std::to_string(
				std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - waitStart).count()) +
				" ready=true");
		}
	}
}


void App::Thread_DetectGameState() {
    const Diagnostics::ThreadRole threadRole(L"IMao.visibility");
    FrameStorage::Scope detectionOrigin(FrameStorage::Origin::StateDetection);
	const int cycleTime = 100;
	auto lastStateReport = std::chrono::steady_clock::time_point{};
	bool firstEntryMeasured = false, firstExitMeasured = false;
	auto lastBigMapStructureVerification = std::chrono::steady_clock::time_point{};
	auto lastMinimapHudEvidence = std::chrono::steady_clock::time_point{};
	int consecutiveBigMapCompassFrames = 0;
	bool bigMapStructureConfirmed = false;
    bool mapStructureRequiresControls = false;
    OverlayVisibilityPolicy visibilityPolicy;
    MinimapHudEvidence minimapHudEvidence;
    bool rawCompassEvidence = false, rawControlEvidence = false, rawMinimapEvidence = false, templateHudEvidence = false;
    // The compass verdict the marker policy reports; both live with the other per-frame evidence because
    // the visibility lambda above is defined once, outside the loop.
    bool compassTemplateVerified = false;
    double compassAgreement = 0.0;
    // The region-switch list, which only exists while it is open. Declared beside the compass verdict
    // for the same reason: the visibility lambda below is defined once, outside the loop.
    bool panelVisible = false;
    double panelNeutralFraction = 0.0;
    bool previousPanel = false;
    std::string rawControlLayout = "none";
    int rawControllerTriggerAnchors = 0;
    bool rawControllerSlider = false;
    const auto publishVisibility = [&](const CapturedFrame& captured, bool mapEvidence,
        bool minimapEvidence, bool focused, bool stateRefresh = false) {
        const auto previous = overlayVisibility.Read();
        const auto visible = visibilityPolicy.Observe(captured.frameId, captured.capturedAt,
            OverlayVisibilityFrame::Clock::now(), mapUiState.State(), mapEvidence, minimapEvidence, focused,
            panelVisible, stateRefresh);
        overlayVisibility.Publish(visible);
        GamepadContextSnapshot::Shared().ObserveUi(coordinateSessionId, DrawItemBase::MarkerProfile(),
            MapUiStateController::IsStableBigMap(mapUiState.State()), mapEvidence, minimapEvidence,
            focused, captured.capturedAt, captured.maximumAge);
        if (previous->mapVisible != visible.mapVisible || previous->minimapVisible != visible.minimapVisible) {
            Diagnostics::Record("overlay-visibility", "frame=" + std::to_string(captured.frameId) +
                " map=" + std::to_string(visible.mapVisible) +
                " minimap=" + std::to_string(visible.minimapVisible) +
                " rawCompass=" + std::to_string(rawCompassEvidence) + " rawControls=" + std::to_string(rawControlEvidence) +
                " compassVerified=" + std::to_string(compassTemplateVerified) +
                " compassAgreement=" + std::to_string(compassAgreement) +
                " controlLayout=" + rawControlLayout + " controllerTriggerAnchors=" + std::to_string(rawControllerTriggerAnchors) +
                " controllerSlider=" + std::to_string(rawControllerSlider) +
                " rawMinimap=" + std::to_string(rawMinimapEvidence) + " templateHud=" + std::to_string(templateHudEvidence) +
                " stableState=" + MapUiStateController::StateName(mapUiState.State()));
        }
    };
    uint64_t lastObservedFrame = 0;
    auto lastVisibilityTimingReport = std::chrono::steady_clock::time_point{};
    bool previousHudConflict = false;
    const auto invalidateFrame = [&](const char* reason) {
        GamepadContextSnapshot::Shared().Invalidate(coordinateSessionId);
        visibilityPolicy.Reset();
        overlayVisibility.Publish({});
        GoodMatchSize_IconTask = 0;
        GoodMatchSize_IconWavePlateCrystal = 0;
        mapUiState.Reset();
        viewportWindow.Close();
        isExistMinMap = false;
        coordinateSuspendRequested = true;
        mapViewportResetRequested = true;
        DrawItemOnGameMap::ClearNearItemsData();
        DrawItemOnMinMap::ClearNearItemsData();
        Diagnostics::Record("game-state-frame-error", reason);
    };
	while (!allThreadStopFlag) {
		auto start = std::chrono::high_resolution_clock::now();
		// This is a background sampling thread.  A transient capture with a
		// mismatched size must not allow an OpenCV exception to escape the thread:
		// std::thread would then terminate the whole WinUI process.
		try {
        const auto captured = capturedFrames.Read();
        auto captureReadTrace = FrameStorage::Observe(captured->image.Storage(), FrameStorage::ReaderRole::StateDetector, captured->frameId);
        const bool liveCapture = !captured->image.empty() && captured->frameId != 0 &&
            std::chrono::steady_clock::now() - captured->capturedAt < captured->maximumAge;
        if (!liveCapture || captured->frameId == lastObservedFrame) {
            isWindowFocused = DrawItemBase::IsMarkerDisplayContext(hwnd) || IsWindowFocused(ImGuiOverWindows::overWindowsHwnd);
            if (isWindowFocused.load()) NoteForegroundGame();
            if (!isWindowFocused.load()) {
                // Latch the lost epoch even without a new capture. Returning
                // focus must not authorize the pre-focus-loss OCR completion.
                coordinateSuspendRequested = true;
                // A paused capture must not preserve a visible snapshot across
                // focus loss. Only a new observed game frame may restore it -
                // and until the focus grace has run out, the last published
                // surface stays on screen instead of blinking off on this frame.
                if (FrameObserved()) {
                    captureReadTrace.Waiting();
                    std::this_thread::sleep_for(std::chrono::milliseconds(cycleTime));
                    continue;
                }
                visibilityPolicy.Reset(); minimapHudEvidence.Reset(); overlayVisibility.Publish({});
            }
            if (!CaptureContinuity::Retain(!captured->image.empty() && captured->frameId != 0,
                captured->capturedAt, std::chrono::steady_clock::now())) {
                GamepadContextSnapshot::Shared().Invalidate(coordinateSessionId);
                mapUiState.Reset(); viewportWindow.Close(); isExistMinMap = false;
                bigMapStructureConfirmed = false; consecutiveBigMapCompassFrames = 0;
                mapStructureRequiresControls = false;
                visibilityPolicy.Reset(); minimapHudEvidence.Reset(); overlayVisibility.Publish({});
                coordinateSuspendRequested = true; mapViewportResetRequested = true;
                RuntimeStatus::SetGameState("unknown", isWindowFocused.load());
            }
            captureReadTrace.Waiting();
            std::this_thread::sleep_for(std::chrono::milliseconds(cycleTime));
            continue;
        }
        lastObservedFrame = captured->frameId;
        const auto& stateSnapshot = captured->image;
        const RECT stateRect = captured->clientRect;
		ReproCapture::Scope reproState({{"captureRun", coordinateSessionId}, {"frameId", captured->frameId},
			{"stage", "game-state"}});
        int minimapMatchCount = 0, mapMatchCount = 0;
		const bool mapKeyPressed = (GetAsyncKeyState(0x4D) & 1) != 0;
		const bool manualMapCheckPressed = Diagnostics::Enabled() && (GetAsyncKeyState(VK_F10) & 1) != 0;
		const bool gameFocused = DrawItemBase::IsMarkerGameFocused(hwnd);
		const bool focused = DrawItemBase::IsMarkerDisplayContext(hwnd);
		// Every frame that sees the game in the foreground restarts the hold, so the marker layer and
		// everything that keys off FrameObserved() agree on when the player stopped watching.
		if (focused) NoteForegroundGame();
		if ((mapKeyPressed || manualMapCheckPressed) && gameFocused) {
			Diagnostics::Record("map-keypress", manualMapCheckPressed
				? "F10 detected; requesting an immediate visual map check"
				: "M detected; requesting an immediate visual map check");
		}
		// Diagnostic isolation: skip the per-frame SURF probes and HUD evidence while leaving the state
		// machine below running, so what is measured is this detection work and not the state tracking.
		// The evidence the probes would have produced stays false, which is the same shape a frame the
		// detectors reject already has.
		int compassPixels = 0;
		bool minimapVisible = false;
		bool compassVisible = false;
		bool mapControlsVisible = false;
		bool structuralMapEvidence = false;
		bool minimapHudAbsentLongEnough = false;
		// Cleared with the other per-frame inputs: a frame whose probes were skipped must not keep the
		// previous verdict alive.
		compassTemplateVerified = false;
		compassAgreement = 0.0;
		panelVisible = false;
		panelNeutralFraction = 0.0;
		// One frame's map inputs, read the same way by the marker policy below and by the state machine
		// after the (slower) canvas verification. A template-verified compass is the widget itself, so it
		// stands on its own; that is what keeps an open map alive when the zoom strip is hidden and the
		// canvas verification has no scene to work with.
		const auto frameEvidence = [&] {
			MapFrameEvidence evidence;
			evidence.controlsVisible = mapControlsVisible;
			evidence.compassVisible = compassVisible;
			evidence.compassVerified = compassTemplateVerified;
			evidence.structureConfirmed = bigMapStructureConfirmed;
			evidence.structureRequiresControls = mapStructureRequiresControls;
			evidence.minimapAbsentLongEnough = minimapHudAbsentLongEnough;
			evidence.minimapVisible = minimapVisible;
			// A recently confirmed canvas match outlives the HUD probes, which read widgets and go
			// blind the moment one is hidden, covered, or drawn a shade off the reference.
			evidence.anchorFresh = MapViewportAnchorFresh();
			// The region list, whose button column only exists while it is open. Positive evidence, so
			// it suppresses the markers on its own rather than waiting out the probe hold.
			evidence.panelVisible = panelVisible;
			return evidence;
		};
		if (Isolation::Enabled(Isolation::kGameStateDetection)) {
			GoodMatchSize_IconTask = 0;
			GoodMatchSize_IconWavePlateCrystal = 0;
		}
		else {
		if (!stateSnapshot.empty()) {
            const auto probeSample = ThreadWorkTiming::Read();
            const auto probeStarted = probeSample.at;
            const auto compass = IsBigMapCompass(stateSnapshot, stateRect);
			compassPixels = compass.goldPixels;
			compassVisible = compass.visible;
			compassTemplateVerified = compass.templateVerified;
			compassAgreement = compass.templateAgreement;
            const auto compassFinished = std::chrono::steady_clock::now();
			// Both mouse and controller layouts need their complete zoom controls.
			const auto controls = MapUiVisualDetector::DetectBigMapControlLayout(stateSnapshot, stateRect);
			mapControlsVisible = controls.visible;
			rawControlLayout = controls.mouse ? "mouse" : controls.controller ? "controller" : "none";
			rawControllerTriggerAnchors = controls.controllerTriggerAnchors;
			rawControllerSlider = controls.controllerSlider;
            const auto controlsFinished = std::chrono::steady_clock::now();
            rawMinimapEvidence = false; rawCompassEvidence = compassVisible; rawControlEvidence = mapControlsVisible;
            const auto taskArea = ScreenCoordinate::SpecifyScreenCoordinate(stateRect, hud::kTaskIcon);
            const cv::Rect taskRegion(static_cast<int>(taskArea.leftPoint.x), static_cast<int>(taskArea.topPoint.y),
                static_cast<int>(taskArea.rightPoint.x - taskArea.leftPoint.x), static_cast<int>(taskArea.bottomPoint.y - taskArea.topPoint.y));
            bool surfRan = false;
            const auto hud = minimapHudEvidence.ObserveFast(stateSnapshot, taskRegion, focused,
                mapControlsVisible || compassTemplateVerified, [&] {
                    surfRan = true;
                    rawMinimapEvidence = IsExistMinMap(stateSnapshot,stateRect,&minimapMatchCount);
                    return rawMinimapEvidence;
                });
            minimapVisible = hud.visible; templateHudEvidence = hud.usedTemplate;
            const auto hudFinished = std::chrono::steady_clock::now();
			// A menu panel over the map, measured from the frame the way the compass is. While one is
			// up the player is reading it rather than the map, so the markers for this view are in the
			// way - and after a region pick they are about to be wrong as well. BigMapMarkersVisible
			// below is what acts on it.
			// 侧边面板仅在大地图打开或存在大地图证据时才影响标点显隐；日常小地图跑图时跳过全区域像素扫描以省 CPU。
			const bool needPanelProbe = viewportWindow.Open() || mapControlsVisible || compassVisible ||
				bigMapStructureConfirmed || MapViewportAnchorFresh();
			const auto panel = needPanelProbe
				? MapUiVisualDetector::DetectMapPanel(stateSnapshot, stateRect)
				: MapPanelDetection{};
			panelVisible = panel.visible;
			panelNeutralFraction = panel.neutralFraction;
			if (panelVisible != previousPanel) {
				Diagnostics::Record("map-side-panel", "visible=" + std::to_string(panelVisible) +
					" neutral=" + std::to_string(panel.neutralFraction) +
					" darkRows=" + std::to_string(panel.darkSeparatorRows) +
					" edge=" + std::to_string(panel.verticalEdgeFraction) +
					" sampled=" + std::to_string(panel.sampledPixels) + " decision=" +
					(panelVisible ? "hide-markers" : "show-markers"));
			}
			previousPanel = panelVisible;
			// A verified map compass still identifies the current surface when
            // dragging hides the zoom strip. Do not learn or act on a task-icon
            // false hit as gameplay, which would destructively close the draft.
            minimapVisible = frameEvidence().GameplayHudVisible();
            const bool hudConflict = rawMinimapEvidence && (mapControlsVisible || compassTemplateVerified);
            if (hudConflict && !previousHudConflict)
                Diagnostics::Record("map-hud-conflict", "taskMatches=" + std::to_string(minimapMatchCount) +
                    " compassVerified=" + std::to_string(compassTemplateVerified) +
                    " controlsVisible=" + std::to_string(mapControlsVisible) + " decision=keep-big-map");
            previousHudConflict = hudConflict;
			const auto evidenceNow = std::chrono::steady_clock::now();

            // Revoke already-published marker frames before any slower map
            // verification. The stable UI state remains available to preserve
            // location hints, but must not keep an absent map on the screen.
            publishVisibility(*captured, BigMapMarkersVisible(frameEvidence()), minimapVisible, focused);
            const auto visibilityPublishedAt = std::chrono::steady_clock::now();
            const bool slowProbe = visibilityPublishedAt - probeStarted >= std::chrono::milliseconds(50);
            if(slowProbe || visibilityPublishedAt-lastVisibilityTimingReport >= std::chrono::seconds(1)) {
                const auto end = ThreadWorkTiming::Read();
                lastVisibilityTimingReport=visibilityPublishedAt;
                const auto ms=[](auto duration) {return std::chrono::duration<double,std::milli>(duration).count();};
                Diagnostics::Record("visibility-probe-timing", "frame=" + std::to_string(captured->frameId) +
                    " compassMs=" + std::to_string(ms(compassFinished-probeStarted)) +
                    " controlsMs=" + std::to_string(ms(controlsFinished-compassFinished)) +
                    " hudMs=" + std::to_string(ms(hudFinished-controlsFinished)) +
                    " panelAndPublishMs=" + std::to_string(ms(visibilityPublishedAt-hudFinished)) +
                    " surfRan=" + std::to_string(surfRan) + " templateHud=" + std::to_string(templateHudEvidence) +
                    " templateReady=" + std::to_string(hud.templateReady) + " contrastHud=" + std::to_string(hud.contrastMatched) +
                    " glyphShape=" + std::to_string(hud.shapeAgreement) + " taskMatches=" + std::to_string(minimapMatchCount) +
                    " captureAgeAtStartMs=" + std::to_string(ms(probeStarted-captured->capturedAt)) +
                    " ageAtPublishMs=" + std::to_string(ms(visibilityPublishedAt-captured->capturedAt)) +
                    " session=" + std::to_string(coordinateSessionId) + ThreadWorkTiming::Fields(probeSample, end));
            }

			// The colour-only "compass" probe intentionally has a broad crop, and
			// therefore can also see yellow gameplay UI. A live minimap is stronger
			// than colour alone. Keep a short absence interval as well
			// so a single dropped IconTask match cannot turn gameplay into BigMap.
			if (minimapVisible) {
				lastMinimapHudEvidence = evidenceNow;
				consecutiveBigMapCompassFrames = 0;
				bigMapStructureConfirmed = false;
			}
			minimapHudAbsentLongEnough =
				mapControlsVisible || !lastMinimapHudEvidence.time_since_epoch().count() ||
				evidenceNow - lastMinimapHudEvidence >= std::chrono::milliseconds(700);
			if ((compassVisible || mapControlsVisible) && minimapHudAbsentLongEnough) ++consecutiveBigMapCompassFrames;
			else if (!minimapVisible) {
				consecutiveBigMapCompassFrames = 0;
				bigMapStructureConfirmed = false;
			}
			if (mapControlsVisible) { bigMapStructureConfirmed = true; mapStructureRequiresControls = true; }

			// The old colour-only compass test overlaps ordinary gameplay HUD. It
			// may nominate a candidate, but only a sustained candidate followed by
			// a structural map-canvas match is allowed to change UI state.
			const bool shouldVerifyStructure = focused && minimapHudAbsentLongEnough &&
				(mapKeyPressed || manualMapCheckPressed || consecutiveBigMapCompassFrames >= 3) &&
				(!lastBigMapStructureVerification.time_since_epoch().count() ||
					evidenceNow - lastBigMapStructureVerification >= std::chrono::seconds(1));
			if (shouldVerifyStructure) {
				lastBigMapStructureVerification = evidenceNow;
				// A comparison that could not run - entering the map clears the player's scene id - is not
				// a rejection, so it must leave the last confirmation alone.  Letting it clear the flag is
				// what dropped an open map a second after it was recognised.
				bool structureComparable = false;
				structuralMapEvidence = IsOpenMap(stateSnapshot, stateRect, &mapMatchCount, true, &structureComparable);
				if (structureComparable) {
					bigMapStructureConfirmed = structuralMapEvidence;
					mapStructureRequiresControls = structuralMapEvidence && mapControlsVisible;
				}
				if (!structuralMapEvidence && consecutiveBigMapCompassFrames >= 3) {
					// Two different events, and only one of them is a rejection.  A comparison that ran and
					// said no overrides the confirmation; one that had no inputs - entering the map clears
					// the player's scene id - leaves the confirmation standing, so reporting it as a
					// rejection made the 2026-09-26 failure look like a normal canvas mismatch.
					const std::string payload = "reason=" +
						std::string(structureComparable ? "canvas-verification-failed" : "canvas-verification-unavailable") +
						" compassFrames=" + std::to_string(consecutiveBigMapCompassFrames) +
						" goldPixels=" + std::to_string(compassPixels) +
						" templateVerified=" + std::to_string(compassTemplateVerified ? 1 : 0);
					Diagnostics::Record(structureComparable ? "map-ui-candidate-rejected" : "map-verification-skipped", payload);
				}
			}
		}
		}

		GoodMatchSize_IconTask = minimapMatchCount;
        GoodMatchSize_IconWavePlateCrystal = mapMatchCount;
		const bool strongBigMap = compassTemplateVerified && mapControlsVisible && !minimapVisible;
		const auto update = mapUiState.Update({ BigMapEvidence(frameEvidence()), minimapVisible, strongBigMap });
		viewportWindow.Observe(update.current, captured->frameId);
		isExistMinMap = MapUiStateController::IsStableGameplay(update.current);
		// The capture reads back only the regions ordinary exploration samples. Anything the big map needs
		// - its canvas, the wave-plate glyph, the viewport - lives outside those regions, so a frame stays
		// full while that map is open; and a compass or zoom-control candidate is what precedes the canvas
		// verification, so the full readback resumes as soon as one appears and the verification never
		// waits for it. The isolation bit forces the old whole-client readback for comparison or rollback.
		if (graphicsCapture) {
			if (auto capture = graphicsCapture->Getcapture()) {
				capture->SetRoiReadback(!GameCaptureTarget::Read() && !Isolation::Enabled(Isolation::kForceFullReadback) && !viewportWindow.Open() &&
					!mapControlsVisible && !compassVisible && isExistMinMap);
			}
		}
        publishVisibility(*captured, BigMapMarkersVisible(frameEvidence()), minimapVisible, focused, true);
		std::string statusGameState = "unknown";
		switch (update.current) {
		case MapUiState::Gameplay: statusGameState = "gameplay"; break;
		case MapUiState::BigMap: statusGameState = "bigMap"; break;
		case MapUiState::EnteringBigMap: statusGameState = "enteringBigMap"; break;
		case MapUiState::LeavingBigMap: statusGameState = "leavingBigMap"; break;
		default: break;
		}
		RuntimeStatus::SetGameState(statusGameState, focused);

		const auto now = std::chrono::steady_clock::now();
        const bool captureStillFresh = captured->frameId != 0 && now >= captured->capturedAt &&
            now - captured->capturedAt < captured->maximumAge;
        const bool displayContextNow = DrawItemBase::IsMarkerDisplayContext(hwnd) &&
            IsWindowVisible(hwnd) && !IsIconic(hwnd);
        if (ConfirmedMapClosed(update.current, minimapVisible, displayContextNow, captureStillFresh))
            RoutePlanningService::MapClosed();
		if (update.changed || now - lastStateReport >= std::chrono::seconds(2)) {
			Diagnostics::Record("game-state", "state=" + std::string(MapUiStateController::StateName(update.current)) +
				" observed=" + MapUiStateController::StateName(update.observed) +
				" minimapMatches=" + std::to_string(GoodMatchSize_IconTask.load()) +
				" compassGoldPixels=" + std::to_string(compassPixels) +
				" compassVerified=" + std::to_string(compassTemplateVerified) +
				" compassAgreement=" + std::to_string(compassAgreement) +
				" mapControlsVisible=" + std::to_string(mapControlsVisible) +
				" controlLayout=" + rawControlLayout + " controllerTriggerAnchors=" + std::to_string(rawControllerTriggerAnchors) +
				" controllerSlider=" + std::to_string(rawControllerSlider) +
				" minimapHudAbsentLongEnough=" + std::to_string(minimapHudAbsentLongEnough) +
				" mapStructureConfirmed=" + std::to_string(bigMapStructureConfirmed) +
				" mapStructureMatches=" + std::to_string(GoodMatchSize_IconWavePlateCrystal.load()) +
				" focused=" + std::to_string(focused) + ThreadWorkTiming::Stamp());
			lastStateReport = now;
		}

		if (update.changed) {
			Diagnostics::Record("map-ui-transition", std::string(MapUiStateController::StateName(update.previous)) +
				"->" + MapUiStateController::StateName(update.current));
			// The full-screen map is where the viewport search, its tile images and the dense confirmer all
			// come alive, and on 2026-10-02 a session was 1.2 GB above its first-frame measurement while the
			// player sat on that map. Both directions are marked once, because the cost may be attached to
			// entering rather than to being there.
			if (MapUiStateController::IsStableBigMap(update.current) && !MapUiStateController::IsStableBigMap(update.previous)) {
				FrameStorage::Mark("map-open");
				if (!firstEntryMeasured) {
					Diagnostics::RecordMemory("bigmap-entered");
					firstEntryMeasured = true;
				}
			}
			// The pair around the full-screen map, so the readings bracket the viewport search instead of the
			// entry: on 2026-10-02 the five seconds after the map opened carried the largest single step a
			// session takes, 429 MB, and a search that frees what it allocated looks very different from one
			// that keeps it once the map is closed.
			if (!MapUiStateController::IsStableBigMap(update.current) && MapUiStateController::IsStableBigMap(update.previous)) {
				FrameStorage::Mark("map-left");
				if (!firstExitMeasured) {
					Diagnostics::RecordMemory("bigmap-left");
					firstExitMeasured = true;
				}
			}
			if (MapUiStateController::IsStableGameplay(update.current)) FrameStorage::Mark("gameplay");
			if (ReproCapture::Active()) Diagnostics::SaveImage("state-change-full", stateSnapshot.Full());
			if (!MapUiStateController::IsStableBigMap(update.current)) {
				DrawItemOnGameMap::ClearNearItemsData();
				Diagnostics::Record("map-marker-cache", "cleared because big map is no longer confirmed");
			}
			if (!MapUiStateController::IsStableGameplay(update.current)) {
				DrawItemOnMinMap::ClearNearItemsData();
			}
			if (MapUiStateController::IsStableGameplay(update.previous) &&
				!MapUiStateController::IsStableGameplay(update.current)) {
				coordinateSuspendRequested = true;
				Diagnostics::Record("map-ui-transition", "player location suspended; transition is not a teleport");
			}
			// Unknown ends eligibility for pending work, but resetting the predictor here threw away a live viewport anchor
			// and demanded a fresh absolute fix on every one of them (2026-09-28 player log: 13:08:46,
			// 13:08:56, 13:09:01 and 13:09:15 each reset the session while the canvas kept matching at
			// 74-100 inliers). Only a confirmed return to gameplay retires the session, and the next
			// BigMap entry starts a fresh one through BeginMapViewportSession - so a session that
			// outlives a blip can never be reused at a different map position.
			if (MapUiStateController::IsStableBigMap(update.previous) &&
				!MapUiStateController::IsStableBigMap(update.current) &&
				MapUiStateController::IsStableGameplay(update.current)) {
				mapViewportResetRequested = true;
				Diagnostics::Record("map-ui-transition", "viewport markers cleared; player hint preserved");
			}
			if (!MapUiStateController::IsStableBigMap(update.previous) &&
				MapUiStateController::IsStableBigMap(update.current)) {
				Diagnostics::Record("map-ui-transition", "big-map viewport session requested");
			}
			if (!MapUiStateController::IsStableGameplay(update.previous) &&
				MapUiStateController::IsStableGameplay(update.current)) {
				coordinateResumeRequested = true;
				Diagnostics::Record("map-ui-transition", "gameplay confirmed; minimap will revalidate saved hint");
			}
		}

		isWindowFocused = DrawItemBase::IsMarkerDisplayContext(hwnd) || IsWindowFocused(ImGuiOverWindows::overWindowsHwnd);
		}
        catch (const std::exception& exception) {
            invalidateFrame(exception.what());
        }
        catch (...) {
            invalidateFrame("unknown exception");
        }
		auto end = std::chrono::high_resolution_clock::now();
		auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
		if (elapsed < cycleTime) {
			std::this_thread::sleep_for(std::chrono::milliseconds(cycleTime - elapsed));
		}
	}
}

bool App::IsExistMinMap(const CapturePixels& snapshot, const RECT& captureRect, int* goodMatchSize) {
	if (goodMatchSize == nullptr) return false;
	*goodMatchSize = 0;
	if (snapshot.empty() || !featureResources || captureRect.right <= captureRect.left ||
		captureRect.bottom <= captureRect.top) return false;

	// WGC can briefly return a frame whose client crop has not caught up with
	// the window resize/map transition.  Validate the task-icon ROI against the
	// actual Mat before using OpenCV's unchecked ROI constructor.
	const auto iconArea = ScreenCoordinate::SpecifyScreenCoordinate(captureRect, hud::kTaskIcon);
	const cv::Rect iconRoi(iconArea.leftPoint.x, iconArea.topPoint.y,
		iconArea.rightPoint.x - iconArea.leftPoint.x,
		iconArea.bottomPoint.y - iconArea.topPoint.y);
	if (iconRoi.width <= 0 || iconRoi.height <= 0 || iconRoi.x < 0 || iconRoi.y < 0 ||
		iconRoi.x + iconRoi.width > snapshot.cols || iconRoi.y + iconRoi.height > snapshot.rows) {
		return false;
	}

	try {
		Mat IconTask = ImageProcessing::CropToRegion_IconTask(snapshot, captureRect);
		IconTask = ImageProcessing::increaseImageResolution(IconTask, 2.5);//2.5
		Ptr<cv::xfeatures2d::SURF> surt = cv::xfeatures2d::SURF::create(80,6,4,true,true);
		ImageFeatureData test_FeatureData_IconTask = FeatureMatch::ExtractSurfFeatures(surt, IconTask);

		if (!test_FeatureData_IconTask.imgDescriptors.empty()) {
			auto goodMatchs = FeatureMatch::FindGoodMatches(featureResources->iconTask, test_FeatureData_IconTask, 0.7f, 0.6f, DescriptorMatcher::BRUTEFORCE_SL2);
			*goodMatchSize = static_cast<int>(goodMatchs.size());
			return *goodMatchSize >= 4;
		}
	}
	catch (const cv::Exception& exception) {
		Diagnostics::Record("minimap-hud-check", std::string("rejected capture: ") + exception.what());
	}
	return false;
}

MapCompassDetection App::IsBigMapCompass(const CapturePixels& snapshot, const RECT& captureRect) {
	return MapUiVisualDetector::DetectBigMapCompass(snapshot, captureRect);
}

bool App::IsOpenMap(const CapturePixels& snapshot, const RECT& captureRect, int* goodMatchSize, bool useMapFeatureFallback,
	bool* comparable) {
	if (comparable != nullptr) *comparable = false;
	const auto controls = MapUiVisualDetector::DetectBigMapControlLayout(snapshot, captureRect);
	if (controls.visible) {
		*goodMatchSize = 2;
		if (comparable != nullptr) *comparable = true;
		Diagnostics::Record("map-open-detection", std::string("source=zoom-controls confirmed=1 layout=") +
			(controls.mouse ? "mouse" : "controller") + " controllerTriggerAnchors=" +
			std::to_string(controls.controllerTriggerAnchors) + " controllerSlider=" + std::to_string(controls.controllerSlider));
		return true;
	}
	int legacyIconMatchSize = 0;
	Mat IconWavePlateCrystal = ImageProcessing::CropToRegion_IconWavePlateCrystal(snapshot, captureRect);
	IconWavePlateCrystal = ImageProcessing::increaseImageResolution(IconWavePlateCrystal, 2.5f);//2.5
	Ptr<cv::xfeatures2d::SURF> surt = cv::xfeatures2d::SURF::create(80, 6, 4, true, true);
	ImageFeatureData IconWavePlateCrystalFeatureData = FeatureMatch::ExtractSurfFeatures(surt, IconWavePlateCrystal);

	if (!IconWavePlateCrystalFeatureData.imgDescriptors.empty()) {
		auto goodMatchs = FeatureMatch::FindGoodMatches(featureResources->wavePlateCrystal, IconWavePlateCrystalFeatureData, 0.5f, 0.5f, DescriptorMatcher::BRUTEFORCE_SL2);
		legacyIconMatchSize = static_cast<int>(goodMatchs.size());
		if (legacyIconMatchSize >= 12) {
			*goodMatchSize = legacyIconMatchSize;
			return true;
		}
	}

	*goodMatchSize = legacyIconMatchSize;
	// The legacy icon comparison above has run, so a rejection here is real.  The fallback below needs
	// the player's scene id, which entering the map clears - so when it cannot run at all, the caller
	// must not read "no inputs" as "checked and rejected".
	if (comparable != nullptr) *comparable = true;
	if (!useMapFeatureFallback || playerCurrentSceneId == 0) {
		if (comparable != nullptr) *comparable = false;
		return false;
	}

	// The original detector identifies the map by one old UI icon.  That icon is
	// no longer stable across game versions.  On an M-triggered check, compare
	// the central crop only against features near the already-known player
	// position.  This is both version-tolerant and bounded in cost.
	Mat mapCenterArea = ImageProcessing::CropToMapCenterArea(snapshot, captureRect);
	Ptr<cv::xfeatures2d::SURF> mapSurf = cv::xfeatures2d::SURF::create(100, 4, 3, true, true);
	ImageFeatureData mapCenterFeatureData = FeatureMatch::ExtractSurfFeatures(mapSurf, mapCenterArea);
	const auto nearbyMapFeatureData = SceneMapFeaturesNear(*featureResources,
        playerCurrentSceneId, lastPlayerImgMapCoordinate, 1000.0);
	int mapFeatureMatchSize = 0;
	if (!mapCenterFeatureData.imgDescriptors.empty() && !nearbyMapFeatureData.imgDescriptors.empty()) {
		auto mapMatches = FeatureMatch::FindGoodMatchesFLANN(mapCenterFeatureData, nearbyMapFeatureData, 0.62f, 0.50f);
		mapFeatureMatchSize = static_cast<int>(mapMatches.size());
	}

	*goodMatchSize = std::max(legacyIconMatchSize, mapFeatureMatchSize);
	Diagnostics::Record("map-open-detection", "legacyIconMatches=" + std::to_string(legacyIconMatchSize) +
		" nearbyMapMatches=" + std::to_string(mapFeatureMatchSize) +
		" centerKeypoints=" + std::to_string(mapCenterFeatureData.imgKeypoints.size()) +
		" candidateKeypoints=" + std::to_string(nearbyMapFeatureData.imgKeypoints.size()));

	return mapFeatureMatchSize >= 8;
}

void App::RecordReadoutLatency(const CoordinateRecognitionResult& ocrResult, bool eligible,
    CoordinateHandoff::Clock::time_point consumedAt) {
    const auto ms = [](auto duration) { return std::chrono::duration<double,std::milli>(duration).count(); };
    const auto steadyMs = [&](auto time) { return ms(time.time_since_epoch()); };
    const double readyToTakeMs = std::max(0.0, ms(ocrResult.takeStartedAt - ocrResult.completedAt));
    Diagnostics::Record("coordinate-readout-latency", "request=" + std::to_string(ocrResult.requestId) +
        " eligible=" + std::to_string(eligible) +
        " process=" + std::to_string(GetCurrentProcessId()) + " session=" + std::to_string(ocrResult.sessionId) + " generation=" + std::to_string(ocrResult.uiGeneration) +
        " frame=" + std::to_string(ocrResult.frameId) + " consumeFrame=" + std::to_string(snapshotFrameId) +
        " captureToConsumeMs=" + std::to_string(ms(consumedAt-ocrResult.capturedAt)) +
        " submitToCompleteMs=" + std::to_string(ms(ocrResult.completedAt-ocrResult.submittedAt)) +
        " completeToConsumeMs=" + std::to_string(ms(consumedAt-ocrResult.completedAt)) +
        " processingToReadyMs=" + std::to_string(ms(ocrResult.completedAt-ocrResult.processingFinishedAt)) +
        " workerPublishLockWaitMs=" + std::to_string(ocrResult.workerPublishLockWaitMilliseconds) +
        " readyToTakeStartMs=" + std::to_string(readyToTakeMs) +
        " takeStartedBeforeReady=" + std::to_string(ocrResult.takeStartedAt < ocrResult.completedAt) +
        " takeLockWaitMs=" + std::to_string(ocrResult.takeLockWaitMilliseconds) +
        " takeLockHeldMs=" + std::to_string(ms(ocrResult.dequeuedAt-ocrResult.takeLockAcquiredAt)) +
        " captureSteadyMs=" + std::to_string(steadyMs(ocrResult.capturedAt)) +
        " submitSteadyMs=" + std::to_string(steadyMs(ocrResult.submittedAt)) +
        " processingFinishedSteadyMs=" + std::to_string(steadyMs(ocrResult.processingFinishedAt)) +
        " readySteadyMs=" + std::to_string(steadyMs(ocrResult.completedAt)) +
        " takeStartSteadyMs=" + std::to_string(steadyMs(ocrResult.takeStartedAt)) +
        " takeLockAcquiredSteadyMs=" + std::to_string(steadyMs(ocrResult.takeLockAcquiredAt)) +
        " dequeuedSteadyMs=" + std::to_string(steadyMs(ocrResult.dequeuedAt)) +
        " consumeSteadyMs=" + std::to_string(steadyMs(consumedAt)) +
        " withinLegacy500ms=" + std::to_string(consumedAt >= ocrResult.capturedAt &&
            consumedAt - ocrResult.capturedAt < std::chrono::milliseconds(500)));
    // Diagnostic threshold only: no result is expired, rejected or hidden here.
    const bool slowWait = consumedAt - ocrResult.completedAt >= std::chrono::milliseconds(100) ||
        ocrResult.completedAt - ocrResult.processingFinishedAt >= std::chrono::milliseconds(100) ||
        ocrResult.takeLockWaitMilliseconds >= 100.0;
    if (slowWait) {
        if (lastReadoutWaitReportAt == CoordinateHandoff::Clock::time_point{} ||
            consumedAt - lastReadoutWaitReportAt >= std::chrono::seconds(1)) {
            lastReadoutWaitReportAt = consumedAt;
            const auto windowStarted = std::min(ocrResult.completedAt, ocrResult.takeStartedAt);
            Diagnostics::Record("coordinate-readout-wait", "request=" + std::to_string(ocrResult.requestId) +
                " process=" + std::to_string(GetCurrentProcessId()) + " session=" + std::to_string(ocrResult.sessionId) + " generation=" + std::to_string(ocrResult.uiGeneration) +
                " frame=" + std::to_string(ocrResult.frameId) + " consumeFrame=" + std::to_string(snapshotFrameId) +
                " windowStartSteadyMs=" + std::to_string(steadyMs(windowStarted)) +
                " windowEndSteadyMs=" + std::to_string(steadyMs(consumedAt)) +
                " processingToReadyMs=" + std::to_string(ms(ocrResult.completedAt-ocrResult.processingFinishedAt)) +
                " suppressedSlowReports=" + std::to_string(suppressedReadoutWaitReports) + " " +
                localizationLatency.Describe(windowStarted, consumedAt));
            suppressedReadoutWaitReports = 0;
        } else ++suppressedReadoutWaitReports;
    }
}

// Invalidate work tied to the old HUD. Retain the plane named by the big
// map and the trusted lock for route capture and independent revalidation.
void App::ResetMinimapRequests() {
    regionRecovery.BreakSequence();
    readoutRegion = {};
    readoutVisualAnchor.reset();
    readoutVisualWorker.Cancel();
    LayeredMap::CancelPending();
    pendingReadoutGlobalCandidate.reset();
    pendingReadoutGlobalRequest = latestReadoutGlobalRequest = 0;
    lastReadoutVisualSubmittedFrame = 0;
    readoutWorkSchedule.ResetSubmissions();
    coordinateRecoveryStartedAt.reset();
    globalVisualConfirmation.Reset();
    minimapResumePolicy.Reset();
    latestOcrHints.clear();
    visualRequestInFlight.reset();
    activeVisualRequestId = 0;
    ++visualHintVersion;
    ocrRequestInFlight.reset();
    navigationHeight = {};
    lastHeightSubmitAt = {};
    heightOnlyRequest = 0;
    ocrAttemptsForRecovery = 0;
    lastOcrSubmitAt = {};
    localTrackingStalledSince = {};
    lastCoordinateVisible = false;
    ++coordinateUiGeneration;
}

void App::SuspendPlayerLocationForMapTransition() {
    ResetMinimapRequests();
    ++routeFixContinuity;
    GlobalVisualLocalizer::CancelPending();
	const auto now = CoordinateRecoveryController::Clock::now();
    RoutePlanningService::CaptureMapStart(PlanningStart(playerLocationLock.sceneId, playerLocationLock.mapCoordinate,
        playerLocationLock.confirmedAt, playerLocationLock.generation,
        playerLocationLock.valid && coordinateRecovery.CanUseTrustedPosition(now)));
	coordinateRecovery.SetVisible(false, now);
    coordinateHandoff.Reset();
    ocrCoordinateGate.Reset();
    lastPositionCapturedAt = {};
    lastOcrSubmittedFrame = 0;
    trustedMinimapReference.release();
	playerCurrentSceneId = 0;
	lastPlayerImgMapCoordinate = {};
	identifyCoordinate = {};
	DrawItemOnMinMap::ClearNearItemsData();
	Diagnostics::Record("player-location-suspended", "reason=map-ui-transition lock=" +
		std::to_string(playerLocationLock.valid) + " scene=" +
		std::to_string(playerLocationLock.sceneId));
}

bool App::LocalTrackingStalled(CoordinateRecoveryController::Clock::time_point now) const {
	// Two seconds of *failed* frames is long enough that a blurred or occluded frame or two does not
	// start a readout cadence, and short enough that a walk through a feature-thin region does not
	// leave the marker pinned to the same terrain while the player moves away from it.
	const bool trackerFailing = localTrackingStalledSince != CoordinateRecoveryController::Clock::time_point{} &&
		now - localTrackingStalledSince >= std::chrono::seconds(2);
	// The second, stronger condition: nothing *independent* has placed us for two seconds.  The
	// contour tracker and the map-pixel confirmation are self-referential - they compare against the
	// frame we last believed, so over water or flat terrain they keep accepting wherever we already
	// think we are.  Counting those as tracking is what froze the position for 60 s on the 12:11
	// flight (and again on 12:19 after the pixel confirmation alone was bounded): the stall clock
	// stayed clear, the readout was never asked, and the marker of the place we left sat in the
	// middle of the minimap all the way to the far shore.
	const bool coasting = lastAbsoluteFixAt != CoordinateRecoveryController::Clock::time_point{} &&
		now - lastAbsoluteFixAt >= std::chrono::seconds(2);
	return trackerFailing || coasting;
}

void App::PrepareMinimapResumeHints(CoordinateRecoveryController::Clock::time_point now) {
	std::optional<MinimapResumeHint> trusted;
	if (playerLocationLock.valid) {
		trusted = MinimapResumeHint{ MinimapResumeSource::TrustedMinimap,
			{ playerLocationLock.sceneId, playerLocationLock.mapCoordinate.x, playerLocationLock.mapCoordinate.y },
			playerLocationLock.confirmedAt };
	}
	minimapResumePolicy.Begin(coordinateUiGeneration, trusted, viewportResumeHint,
		mapViewportGeneration, observedMapViewportRevision, now);
	Diagnostics::Record("player-location-reacquire", "hints=" +
		std::to_string(minimapResumePolicy.Size()) + " generation=" + std::to_string(coordinateUiGeneration) +
		" viewportGeneration=" + std::to_string(mapViewportGeneration) +
		" viewportRevision=" + std::to_string(observedMapViewportRevision) +
        " session=" + std::to_string(coordinateSessionId) + ThreadWorkTiming::Stamp());
}

void App::BeginMinimapReacquisition() {
    ResetMinimapRequests();
    const auto now = CoordinateRecoveryController::Clock::now();
    coordinateRecovery.Reset();
    lastVisualSubmitAt = {};
	PrepareMinimapResumeHints(now);
	DrawItemOnMinMap::ClearNearItemsData();
	RuntimeStatus::SetLocalization("recovering", {}, DisplayLanguage::Choose("小地图正在重新定位", "Relocating on the minimap"));
}

void App::BeginMapViewportSession() {
    regionRecovery = {};
	bigMapSolvePending = true;   // the player just opened the big map
	ResetMapViewport();
	// A new session starts with no evidence behind it: the previous session's fix must not keep a map
	// state alive across the gap the player spent in gameplay.
	lastMapViewportFixMilliseconds = 0;
	++mapViewportGeneration;
	observedMapViewportRevision = 0;
	viewportResumeHint.reset();
    viewportMinimapReference.release();
    viewportTerrainTrackingGeneration = 0;
	activeWorldSearchPrior.reset();
	firstViewportRequest = true;
	if (featureResources && playerLocationLock.valid &&
		Scene::IsRuntimeApproved(playerLocationLock.sceneId)) {
		// Snap the search centre to the tile grid before the prior decides which tiles it touches.
		// The prior is a 512-unit hint, but the centre is the per-frame player coordinate, so a walk of a
		// few units moved tiles in and out of the circle and changed which tile set the viewport search
		// asked for - each new set building a fresh 6-19 MB candidate matcher, measured at 53 rebuilds and
		// 778 MB in one session (2026-10-02). Snapping moves the window by at most half a stride, well
		// inside a hint whose radius is more than twice the stride, and keeps one matcher for one place.
		const auto searchCentre = ViewportSchedule::Snap(playerLocationLock.mapCoordinate);
		activeWorldSearchPrior = worldSearchPriorIndex.Build(*featureResources,
			searchCentre, 512.0, playerLocationLock.sceneId);
	}
	if (activeWorldSearchPrior.has_value() && activeWorldSearchPrior->valid) {
		Diagnostics::Record("scene-search-prior", "used=true area=" + activeWorldSearchPrior->areaName +
			" tiles=" + std::to_string(activeWorldSearchPrior->candidateTileCount) + " center=" +
			std::to_string(activeWorldSearchPrior->centerMapCoordinate.x) + "," +
			std::to_string(activeWorldSearchPrior->centerMapCoordinate.y));
	}
	else {
		Diagnostics::Record("scene-search-prior", "used=false reason=no-confirmed-player-location");
	}
}

bool App::SubmitMapViewportSearch(const CapturePixels& currentSnapshot, const MapViewportFrame& frame, MapViewportSearchScope scope,
	const std::optional<WorldSearchPrior>& prior) {
	if (!viewportWindow.Current(activeViewportWindow) || !MapViewportLocalizer::IsReady()) return false;
    if (mapViewportRequestInFlight.has_value()) return false;
    MapViewportLocalizationRequest request;
    request.sessionId = coordinateSessionId;
    request.uiGeneration = coordinateUiGeneration;
	request.viewportGeneration = mapViewportGeneration;
	request.frameId = snapshotFrameId;
	request.requestId = nextMapViewportRequestId++;
	{
		std::scoped_lock lock(mapViewportMutex);
		MapViewportPrediction prediction;
		if (mapViewportPredictor.GetPrediction(prediction)) request.viewportRevision = prediction.revision;
	}
	request.scope = scope;
	request.prior = prior;
	if (scope != MapViewportSearchScope::Global && (!request.prior.has_value() || !request.prior->valid)) {
		request.scope = MapViewportSearchScope::Global;
		request.prior.reset();
	}
	const MapViewportSearchScope effectiveScope = request.scope;
    request.afterOpeningPreview = refreshOpeningPending && effectiveScope == MapViewportSearchScope::Global;
	request.openingFrame = firstViewportRequest && effectiveScope == MapViewportSearchScope::Global;
	if (request.openingFrame && activeWorldSearchPrior && activeWorldSearchPrior->valid &&
		activeWorldSearchPrior->candidateTileCount && playerLocationLock.valid) {
		const auto age = std::chrono::steady_clock::now() - playerLocationLock.confirmedAt;
		if (age >= std::chrono::steady_clock::duration::zero() && age <= std::chrono::milliseconds(1500))
			request.openingHint = activeWorldSearchPrior;
	}
	if (effectiveScope == MapViewportSearchScope::Global)
		request.sliderY = MapUiVisualDetector::DetectBigMapControlLayout(currentSnapshot, rect).sliderY;
	const auto submittedPrior = request.prior;
	// Only the worker needs full-resolution pixels. Its crop can be released
	// as soon as matching ends, even if the UI has not consumed the result.
	{
        FrameStorage::Scope allocationOrigin(FrameStorage::Origin::ViewportRequest);
        request.mapCrop = ImageProcessing::CropToMapCenterArea(currentSnapshot, rect).clone();
    }
	const auto requestId = request.requestId;
	{
		ReproCapture::Scope reproViewport({{"captureRun", coordinateSessionId}, {"frameId", request.frameId},
			{"requestId", requestId}, {"stage", "map-viewport-submit"}});
		ReproCapture::Image("map-viewport-crop", request.mapCrop);
	}
	const auto viewportRevision = request.viewportRevision;
	// Keep the exact image represented by the asynchronous absolute result.
	// A later capture may have moved even when frame prediction failed to
	// advance its revision.
	const MapViewportRequestFrame requestFrame{ requestId, request.frameId,
		viewportRevision, rect, frame };
	if (request.mapCrop.empty() || !viewportWindow.Submit(activeViewportWindow, std::move(request))) return false;
	firstViewportRequest = false;
    mapViewportFreshness.Reset(refreshOpeningPending);
	refreshOpeningPending = false;
	mapViewportRequestInFlight = std::make_pair(mapViewportGeneration, snapshotFrameId);
	mapViewportRequestSubmittedAt = std::chrono::steady_clock::now();
	activeMapViewportRequestId = requestId;
	mapViewportRequestFrame = requestFrame;
	mapViewportRequestCapturedAt = snapshotCapturedAt;
	lastMapViewportSubmitAt = std::chrono::steady_clock::now();
	lastMapViewportScope = effectiveScope;
	Diagnostics::Record("map-viewport-submit", "scope=" +
		std::string(MapViewportLocalizer::ScopeName(effectiveScope)) + " generation=" +
		std::to_string(mapViewportGeneration) + " frame=" + std::to_string(snapshotFrameId) +
		" request=" + std::to_string(requestId) + " revision=" + std::to_string(viewportRevision) +
		" priorTiles=" + std::to_string(submittedPrior.has_value() ? submittedPrior->candidateTileCount : 0) +
		" session=" + std::to_string(coordinateSessionId) +
		" area=" + (submittedPrior.has_value() ? submittedPrior->areaName : std::string()));
	return true;
}

void App::CommitMapViewportResult(const MapViewportLocalizationResult& result,
	std::chrono::steady_clock::time_point anchoredAt, const cv::Mat& mapSnapshot) {
	const int sceneId = result.sceneId;
	if (!Scene::IsRuntimeApproved(sceneId) || result.captureCorners.size() != 4 ||
		!std::isfinite(result.centerMapCoordinate.x) || !std::isfinite(result.centerMapCoordinate.y) ||
		!std::isfinite(CaptureWidth(result.captureCorners)) || !std::isfinite(CaptureHeight(result.captureCorners)) ||
		CaptureWidth(result.captureCorners) < 1.0 || CaptureHeight(result.captureCorners) < 1.0) {
		Diagnostics::Record("map-viewport-result", "accepted=false reason=scene-unresolved");
		RuntimeStatus::SetLocalization("mapLocating", {}, DisplayLanguage::Choose("大地图场景未识别", "Map scene unknown"));
		return;
	}
	{
		std::scoped_lock lock(mapViewportMutex);
		if (hasMapViewport && mapViewportSceneId && mapViewportSceneId != sceneId)
            FrameStorage::Mark("map-scene-change");
		captrueCorners = result.captureCorners;
		hasMapViewport = true;
		mapViewportSceneId = sceneId;
		mapViewportCenterImgMapCoordinate = result.centerMapCoordinate;
		gameMapCenterCoordinateByMouseMonitoring = gameMapCenterPointImgMapCoord = result.centerMapCoordinate;
		mapViewportPredictor.Confirm(sceneId, result.centerMapCoordinate, result.captureCorners);
		++mapViewportAbsoluteRevision;
	}
	// Only an accepted absolute fix counts: the frame-to-frame predictor can coast for a moment, and
	// this timestamp is what lets the map state outlive a HUD probe that went blind.
	lastMapViewportFixMilliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
	observedMapViewportRevision = result.viewportRevision;
    viewportResumeHint.reset();
    viewportTerrainTrackingGeneration = 0;
    cv::Point2f player;
    if (MapPlayerReference(mapSnapshot, result.captureCorners, Scene::MinimapScale(sceneId),
                           player, viewportMinimapReference)) {
        viewportResumeHint = MinimapResumeHint{ MinimapResumeSource::MapViewport,
            { sceneId, player.x, player.y }, anchoredAt, result.viewportGeneration, result.viewportRevision };
        // The big map hides the minimap, so no classification runs while it is open: the player's
        // position is the only thing that can say the known floor was left behind.
        LayeredMap::ObservePosition(sceneId, player.x, player.y);
        Diagnostics::Record("map-viewport-resume-hint", "source=player-arrow scene=" + std::to_string(sceneId) +
            " map=" + std::to_string(player.x) + "," + std::to_string(player.y));
    } else Diagnostics::Record("map-viewport-resume-hint", "available=false reason=no-unique-player-arrow");
	// A certain state: the first successful solve after the big map was opened.  Later solves
	// may be the player browsing another region, so only this one may name the region.
	if (bigMapSolvePending) {
		bigMapSolvePending = false;
		const double secondsAt =
			std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		// Only the arrow knows where the player is; the viewport centre is where the player
		// dragged the map.  Recording a panned centre as a certainly-correct coordinate would
		// poison the very record the readout is validated against (in the 11:03 field log the
		// two were 700 map units apart), so without an arrow the region is named alone.
		if (viewportResumeHint.has_value() && viewportResumeHint->position.sceneId == sceneId) {
			const Coordinate playerWorld = ImgMapToWorldCoordinate(
				{ viewportResumeHint->position.x, viewportResumeHint->position.y }, sceneId);
			coordinateTrust.NoteBigMapSolve(sceneId,
				{ viewportResumeHint->position.x, viewportResumeHint->position.y }, secondsAt);
			Diagnostics::Record("coordinate-region-confirmed", "source=big-map scene=" +
				std::to_string(sceneId) + " world=" + std::to_string(playerWorld.x) + "," +
				std::to_string(playerWorld.y) + " position=player-arrow");
		}
		else {
			coordinateTrust.NoteBigMapRegion(sceneId);
            regionRecovery.Name(sceneId, RegionRecovery::Clock::now());
			Diagnostics::Record("coordinate-region-confirmed", "source=big-map scene=" +
				std::to_string(sceneId) + " world=unknown position=no-player-arrow");
		}
		RuntimeStatus::SetLocalizationHint({});
	}
	Diagnostics::Record("map-viewport-result", "accepted=true scope=" +
		std::string(MapViewportLocalizer::ScopeName(result.scope)) + " scene=" + std::to_string(sceneId) +
		" center=" + std::to_string(result.centerMapCoordinate.x) + "," +
		std::to_string(result.centerMapCoordinate.y) + " matches=" +
		std::to_string(result.goodMatchCount) + " inliers=" + std::to_string(result.inlierCount) +
		" inlierRatio=" + std::to_string(result.inlierRatio) + " quadrants=" +
		std::to_string(result.coveredQuadrants) + " reprojectionMedian=" +
		std::to_string(result.medianReprojectionError) + " durationMs=" + std::to_string(result.durationMilliseconds) +
		MapViewportRetrievalFields(result));
		// Every tenth accepted viewport result, once the search is under way, and every result for the first
		// thirty: the projection's own durationMs is the clock, and a session was measured gaining 607 MB
		// between its fifteenth and twentieth second with the map open. Pairing that climb with which
		// searches had run is what says whether it belongs to the candidate sets or to something else.
		const int viewportResultNumber = ++viewportResultsMeasured;
		if (viewportResultNumber <= 30 || viewportResultNumber % 10 == 0) {
			Diagnostics::RecordMemory("viewport-result-" + std::to_string(viewportResultNumber) +
				" atMs" + std::to_string(static_cast<long long>(result.durationMilliseconds)));
	}
	RuntimeStatus::SetLocalization("mapTracking", {}, DisplayLanguage::Choose("大地图定位正常", "World map located"));
}

void App::ProcessMapViewportResult(const CapturePixels& currentSnapshot, const MapViewportFrame& frame) {
    MapViewportLocalizationResult result;
    if (!MapViewportLocalizer::TryTakeLatestResult(result)) return;
    ReproCapture::Scope reproViewportResult({{"captureRun", result.sessionId}, {"frameId", result.frameId},
        {"requestId", result.requestId}, {"stage", "map-viewport-consume"}});
    if (result.sessionId != coordinateSessionId) {
        Diagnostics::Record("map-viewport-stale", "reason=session-mismatch session=" +
            std::to_string(result.sessionId));
        return;
    }
	if (result.requestId != activeMapViewportRequestId) {
		Diagnostics::Record("map-viewport-stale", "reason=request-mismatch request=" +
			std::to_string(result.requestId) + " active=" + std::to_string(activeMapViewportRequestId));
		return;
	}
	if (mapViewportRequestInFlight.has_value()) {
		mapViewportRequestInFlight.reset();
	}
	activeMapViewportRequestId = 0;
	const auto sourceFrame = std::move(mapViewportRequestFrame);
	mapViewportRequestFrame.reset();
	MapViewportPrediction currentPrediction;
	{
		std::scoped_lock lock(mapViewportMutex);
		mapViewportPredictor.GetPrediction(currentPrediction);
	}
	if (!viewportWindow.Current(activeViewportWindow) || result.viewportGeneration != mapViewportGeneration ||
		result.uiGeneration != coordinateUiGeneration || result.frameId > snapshotFrameId ||
		!sourceFrame.has_value() || sourceFrame->requestId != result.requestId ||
		sourceFrame->frameId != result.frameId || sourceFrame->viewportRevision != result.viewportRevision) {
		Diagnostics::Record("map-viewport-stale", "scope=" +
			std::string(MapViewportLocalizer::ScopeName(result.scope)) + " frame=" +
			std::to_string(result.frameId) + " resultRevision=" + std::to_string(result.viewportRevision) +
			" currentRevision=" + std::to_string(currentPrediction.revision));
		lastMapViewportSubmitAt = {};
		return;
	}
	if (result.accepted) {
		const auto requestFrameId = result.frameId;
		ReproCapture::Scope reproBridge({{"frameId", snapshotFrameId}, {"sourceFrameId", requestFrameId},
			{"stage", "map-viewport-bridge"}});
		const auto requestRevision = result.viewportRevision;
		MapViewportPrediction requestPrediction, bridgedPrediction;
		requestPrediction.sceneId = result.sceneId;
		requestPrediction.centerMapCoordinate = result.centerMapCoordinate;
		requestPrediction.captureCorners = result.captureCorners;
		int bridgeInliers = 0;
		double bridgeScale = 1.0;
		const bool sameClientSize = sourceFrame->clientRect.right == rect.right &&
			sourceFrame->clientRect.bottom == rect.bottom && sourceFrame->frame.Compatible(frame);
		if (ReproCapture::Active() && !frame.tracking.empty())
			ReproCapture::Image("map-viewport-current-crop", ImageProcessing::CropToMapCenterArea(currentSnapshot, rect));
		const bool direct = sameClientSize && MapViewportPredictor::TryBridgePrediction(
			sourceFrame->frame.tracking, frame.tracking,
			requestPrediction, bridgedPrediction, &bridgeInliers, &bridgeScale);
		const bool bridged = direct || (sameClientSize &&
			std::chrono::steady_clock::now() - mapViewportRequestSubmittedAt <= ViewportSchedule::MaxBridgeAge &&
			sourceFrame->trail.TryBridge(
			sourceFrame->frame.tracking, frame.tracking, requestPrediction, bridgedPrediction, &bridgeInliers, &bridgeScale));
		Diagnostics::Record("map-viewport-bridge", "accepted=" + std::to_string(bridged) +
			" viaMiddle=" + std::to_string(bridged && !direct) +
			" requestFrame=" + std::to_string(requestFrameId) + " currentFrame=" + std::to_string(snapshotFrameId) +
			" requestRevision=" + std::to_string(requestRevision) +
			" currentRevision=" + std::to_string(currentPrediction.revision) +
			" inliers=" + std::to_string(bridgeInliers) + " scale=" + std::to_string(bridgeScale) +
			" sameClientSize=" + std::to_string(sameClientSize));
		if (!bridged) {
			// Keep the existing image/pose pair. Confirming this result against
			// latestFrame_ would silently attach an old pose to the new terrain.
			//
			// Record it as a rejection rather than returning silently. The search did succeed and
			// did cost its full duration; without a line here it vanishes from the latency
			// analysis, and a seven-second search thrown away because the player had already
			// panned on looks exactly like one that never ran. The frame gap is why it failed, so
			// it belongs on the line.
			Diagnostics::Record("map-viewport-result", "accepted=false reason=bridge-rejected scope=" +
				std::string(MapViewportLocalizer::ScopeName(result.scope)) + " scene=" + std::to_string(result.sceneId) +
				" frameGap=" + std::to_string(result.frameId <= snapshotFrameId ? snapshotFrameId - result.frameId : 0) +
				" durationMs=" + std::to_string(result.durationMilliseconds) + MapViewportRetrievalFields(result));
			lastMapViewportSubmitAt = {};
			pendingMapViewportAnchor.reset();
			return;
		}
		result.centerMapCoordinate = bridgedPrediction.centerMapCoordinate;
		result.captureCorners = bridgedPrediction.captureCorners;
		result.frameId = snapshotFrameId;
		result.viewportRevision = currentPrediction.revision;
		const int resultSceneId = result.sceneId;
		const bool conflictsWithPrediction = ViewportSchedule::Conflicts(currentPrediction, bridgedPrediction);
		if (conflictsWithPrediction) {
			bool confirmedAcrossFrames = false;
			if (pendingMapViewportAnchor.has_value()) {
				const auto& pending = *pendingMapViewportAnchor;
				const bool independent = pending.result.sessionId == result.sessionId &&
					pending.result.uiGeneration == result.uiGeneration &&
					pending.result.viewportGeneration == result.viewportGeneration &&
					pending.result.requestId != result.requestId && pending.requestFrameId != requestFrameId &&
					pending.result.frameId < result.frameId && pending.sceneId == resultSceneId;
				MapViewportPrediction pendingPrediction;
				pendingPrediction.sceneId = pending.sceneId;
				pendingPrediction.centerMapCoordinate = pending.result.centerMapCoordinate;
				pendingPrediction.captureCorners = pending.result.captureCorners;
				bridgedPrediction.sceneId = resultSceneId;
				confirmedAcrossFrames = independent && pending.frame.Compatible(frame) && MapViewportPredictor::CanConfirmAfterBridge(
					pending.frame.tracking, frame.tracking, pendingPrediction, bridgedPrediction,
					ViewportSchedule::CenterTolerance, ViewportSchedule::ScaleTolerance);
				Diagnostics::Record("map-viewport-anchor-confirmation", "accepted=" +
					std::to_string(confirmedAcrossFrames) + " independent=" + std::to_string(independent) +
					" previousFrame=" + std::to_string(pending.result.frameId) +
					" currentFrame=" + std::to_string(result.frameId) +
					" previousRevision=" + std::to_string(pending.result.viewportRevision) +
					" currentRevision=" + std::to_string(result.viewportRevision));
			}
			if (confirmedAcrossFrames) {
				Diagnostics::Record("map-viewport-result", "accepted=true reason=second-frame-confirmation revision=" +
					std::to_string(result.viewportRevision));
				pendingMapViewportAnchor.reset();
				CommitMapViewportResult(result, snapshotCapturedAt, currentSnapshot.Full());
			}
			else {
				pendingMapViewportAnchor = PendingMapViewportAnchor{ result, resultSceneId,
					requestFrameId, frame };
				Diagnostics::Record("map-viewport-result", "accepted=false reason=prediction-conflict-awaiting-confirmation revision=" +
					std::to_string(result.viewportRevision));
			}
			return;
		}
		pendingMapViewportAnchor.reset();
		CommitMapViewportResult(result, snapshotCapturedAt, currentSnapshot.Full());
		return;
	}
	if (result.refreshOpening) {
		refreshOpeningPending = true;
		Diagnostics::Record("map-viewport-result", "accepted=false reason=refresh-opening durationMs=" +
			std::to_string(result.durationMilliseconds) + MapViewportRetrievalFields(result));
		return;
	}
	Diagnostics::Record("map-viewport-result", "accepted=false scope=" +
		std::string(MapViewportLocalizer::ScopeName(result.scope)) + " matches=" +
		std::to_string(result.goodMatchCount) + " cropKeypoints=" + std::to_string(result.cropKeypointCount) +
		" inliers=" + std::to_string(result.inlierCount) + " inlierRatio=" +
		std::to_string(result.inlierRatio) + " quadrants=" + std::to_string(result.coveredQuadrants) +
		" reprojectionMedian=" + std::to_string(result.medianReprojectionError) +
		" durationMs=" + std::to_string(result.durationMilliseconds) + MapViewportRetrievalFields(result));
	RuntimeStatus::SetLocalization("mapLocating", {}, DisplayLanguage::Choose("大地图匹配不足，正在重试", "Map match uncertain. Retrying"));
	// A local search that missed goes straight to the global one.
	//
	// It used to widen the window around the centre that had just failed first, on the theory that
	// a small pan only needs a bigger window. The field log says otherwise: in one session
	// local-1024 was submitted 15 times and accepted once, at a median 501 ms, while the global
	// search it stood in front of took a median 381 ms and accepted 14 of 18. It was slower than
	// the thing it was avoiding and it almost never worked, because after a region switch the
	// centre it widens around is known to be wrong - the local search just failed there.
	if (result.scope != MapViewportSearchScope::Global) {
		SubmitMapViewportSearch(currentSnapshot, frame, MapViewportSearchScope::Global, std::nullopt);
	}
}

void App::ReleaseViewportRequests() {
	mapViewportRequestFrame.reset();
	activeMapViewportRequestId = 0;
	mapViewportRequestInFlight.reset();
	pendingMapViewportAnchor.reset();
}

void App::ResetMapViewport() {
	firstViewportRequest = false;
	refreshOpeningPending = false;
    MapViewportLocalizer::CancelPending();
	ReleaseViewportRequests();
	std::scoped_lock lock(mapViewportMutex);
	hasMapViewport = false;
	mapViewportSceneId = 0;
	mapViewportCenterImgMapCoordinate = {};
	gameMapCenterPointImgMapCoord = {};
	gameMapCenterCoordinateByMouseMonitoring = {};
	captrueCorners = { cv::Point2f(0, 0), cv::Point2f(0, 0), cv::Point2f(0, 0), cv::Point2f(0, 0) };
	mapViewportPredictor.Reset();
	// A new map session starts settled by definition, and a deferral it inherited belonged to the
	// session before it. Deliberately NOT cleared where a result is handled: a discarded answer is
	// exactly the case where the map was moving, and forgetting that there would send the retry
	// straight back out into the same drag.
	lastMapViewportMotionAt = {};
	lastMapViewportSubmitAt = {};
	mapViewportGlobalDeferredSince = {};
	DrawItemOnGameMap::ClearNearItemsData();
	Diagnostics::Record("map-viewport-reset", "reason=map-ui-transition");
}

Coordinate App::GetMapCoordinatesOfMousePos() {
    Coordinate point;
    int sceneId = 0;
    if (!TryGetRoutePoint(point, sceneId)) return {};
    const auto* scene = Scene::Find(sceneId);
    return scene ? Coordinate(scene->originX + point.x, scene->originY - point.y) : Coordinate{};
}

bool App::TryGetRoutePoint(Coordinate& point, int& sceneId) {    const auto presented = presentedOverlay.Read();
    const auto frame = presented->source;
    if (!presented->Fresh() || !presented->mapVisible || !overlayVisibility.Read()->AllowsMap(frame->frameId) || !IsWindowFocused(hwnd) ||
        frame->viewportScene <= 0 || frame->mapMotion.pixelsPerUnit <= 0.0) return false;
    RECT current{};
    if (frame->geometryRevision!=GameCaptureTarget::Revision() || !GameCaptureTarget::Client(hwnd, current) || current.right != frame->clientRect.right ||
        current.bottom != frame->clientRect.bottom) return false;
    POINT cursor{};
    if (!GetCursorPos(&cursor) || !GameCaptureTarget::ScreenToGame(hwnd, cursor)) return false;
    const auto capturedPoint = presented->motion.Inverse(Coordinate(cursor.x, cursor.y));
    const Coordinate mapPoint(frame->viewportCenter.x +
        (capturedPoint.x - frame->mapMotion.screenCenter.x) / frame->mapMotion.pixelsPerUnit,
        frame->viewportCenter.y + (capturedPoint.y - frame->mapMotion.screenCenter.y) / frame->mapMotion.pixelsPerUnit);
    sceneId = frame->viewportScene;
    point = RelativeCoordinates::ImgMapCoordToROC(mapPoint, sceneId);
    return std::isfinite(point.x) && std::isfinite(point.y);
}

// The hand-drawing key. While a drawing is running it records the point under the cursor; while
// none is running it enters the drawing — starting a new one, or continuing the finished but
// unsaved one — so one key both enters the mode and records points.
void App::PollHandDrawnRoute() {
    const auto key = RuntimeHotkeys::Snapshot().manualRouteKey;
    const bool down = key > 0 && isKeyPressed(key);
    const bool fresh = down && !handDrawnKeyDown;
    handDrawnKeyDown = down;
    if (!fresh) return;
    // With the selection toolbar open the same key belongs to it, as before.
    if (RoutePlanningService::View().enabled) return;
    Coordinate roc;
    int scene = 0;
    if (!TryGetRoutePoint(roc, scene)) return;
    const auto& view = RoutePlanningService::View();
    if (!view.handDrawnActive) {
        // Entering the drawing. `handStart` resumes a finished-but-unsaved drawing instead of
        // clearing it, so this key can never be the thing that loses the player's work.
        const auto entered = RoutePlanningService::Command({{"action", "handStart"}, {"profileId", view.profileId},
            {"sceneId", scene}});
        if (!entered.value("accepted", false))
            Notification::AddError(NotificationDatas(entered.value("message", DisplayLanguage::Choose("无法进入手绘模式", "Could not start drawing")), 5));
        return;
    }
    if (scene != view.sceneId || scene != view.handDrawnSceneId) return;
    DrawMarkerInteraction::QueueHandPointAtCursor();
}

void App::Thread_KeyMonitoring_SavePlayerNearItemPoint() {
    const Diagnostics::ThreadRole threadRole(L"IMao.hotkeys");
	int monitoredKey = RuntimeHotkeys::Snapshot().nearestCompletionKey;
	bool keyWasPressed = monitoredKey > 0 && isKeyPressed(monitoredKey);
	while (!allThreadStopFlag) {
        const auto configuredKey = RuntimeHotkeys::Snapshot().nearestCompletionKey;
        const bool keyIsPressed = configuredKey > 0 && isKeyPressed(configuredKey);
        if (configuredKey != monitoredKey) {
            monitoredKey = configuredKey; keyWasPressed = keyIsPressed;
            Sleep(50); continue;
        }
        const auto presented = presentedOverlay.Read();
        const auto frame = presented->source;
        const bool plainKey = !(GetAsyncKeyState(VK_SHIFT) & 0x8000) && !(GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
            !(GetAsyncKeyState(VK_MENU) & 0x8000) && !(GetAsyncKeyState(VK_LWIN) & 0x8000) && !(GetAsyncKeyState(VK_RWIN) & 0x8000);
        const auto profile = DrawItemBase::MarkerProfile();
        const auto gamepadContext = GamepadContextSnapshot::Shared().Read(profile);
        DWORD gameProcess = 0;
        const bool liveGame = reinterpret_cast<std::uintptr_t>(hwnd) == gamepadContext.gameHwnd &&
            RuntimeStatus::Snapshot().coreState == "running" && IsWindow(hwnd) &&
            IsWindowVisible(hwnd) && !IsIconic(hwnd) && GetWindowThreadProcessId(hwnd, &gameProcess) &&
            gameProcess == gamepadContext.gameProcessId;
        // 玩家可能正聚焦在我们自己的攻略窗口上（游戏因此不在前台）：那时这两条世界和弦仍然
        // 要生效，见 WorldChordAllowed。别的程序在前台时两个条件都是 false。
        const bool worldChordAllowed = AutoRoute::WorldChordAllowed(DrawItemBase::IsMarkerGameFocused(hwnd),
            !DrawItemBase::FocusedGuideWindow().empty());
        const bool gamepadWorldVisible = presented->Fresh() && presented->minimapVisible && frame &&
            liveGame && overlayVisibility.Read()->AllowsMinimap(frame->frameId) && worldChordAllowed &&
            frame->minimapMarkers.profileId == profile && frame->minimapMarkers.sceneName == gamepadContext.sceneName;
        // Both world shortcuts resolve the current nearby observation. Explicit
        // route-guide controls use their separate markerGuideShortcut event.
        if (const auto request = GamepadWorldActions::Shared().Take(gamepadContext, liveGame && worldChordAllowed)) {
            if (gamepadWorldVisible)
                DrawItemOnMinMap::HandlePlayerNearbyAction(request->action == GamepadWorldActions::Action::ToggleGuide,
                    true, request->gameHwnd);
            else DrawItemBase::NotifyNearby(DisplayLanguage::Choose("当前位置暂不可用，请等小地图定位恢复后重试。", "Wait for minimap tracking to resume and try again."), "world-context-unavailable");
        }
		if (keyIsPressed && !keyWasPressed && !RuntimeHotkeyPressOwnership::BlocksPolling(configuredKey) &&
            plainKey && presented->Fresh() && presented->minimapVisible &&
            overlayVisibility.Read()->AllowsMinimap(frame->frameId) && DrawItemBase::IsMarkerGameFocused(hwnd)) {
			DrawItemOnMinMap::SavePlayerNearItemPoint(frame->minimapMarkers, presented->motion);
		}
        keyWasPressed = keyIsPressed;
		Sleep(50);
	}
    GamepadWorldActions::Shared().Clear();
}



void App::PublishPresentedOverlay(PresentedOverlayFrame frame) {
    // The farming ledger's 04:00 reset is discovered on a read, and this runs once per presented
    // overlay frame whether or not a route is active — so the day boundary is noticed and
    // reported even when the player is just standing there with the map open. The route's own
    // completion snapshot has to be told: otherwise it keeps skipping yesterday's targets.
    if (DrawItemBase::ReportFarmLedgerExpiry()) RoutePlanningService::OnMarkerChanged();
    const auto route=RoutePlanningService::View();
    if(route.active&&route.currentTargetIndex>=0&&route.currentTargetIndex<static_cast<int>(route.active->stops.size())){
        AutoRoute::ProximityObservation observation;
        observation.profileId=route.profileId;observation.routeId=route.active->id;observation.orderRevision=route.orderRevision;
        const auto& target=route.active->stops[route.currentTargetIndex];observation.targetKey=AutoRoute::Key(target);
        observation.presentedAt=frame.presentedAt;
        if(frame.source){
            const auto& source=*frame.source;const auto& player=source.routePlayer;
            observation.sessionId=player.sessionId;observation.sceneId=player.sceneId;
            observation.sourceFrameId=source.frameId;observation.capturedAt=source.capturedAt;
            observation.maximumAge=source.maximumAge;
            // 直接以小地图当前帧的新鲜度、可见性与可靠度为准，不再叠加额外的硬编码短过期门禁。
            observation.valid=frame.Fresh()&&frame.minimapVisible&&source.minimapMotion.reliable&&
                player.valid&&player.profileId==route.profileId&&
                player.sceneId==route.active->sceneId&&overlayVisibility.Read()->AllowsMinimap(source.frameId)&&
                DrawItemBase::IsMarkerGameFocused(hwnd);
            observation.distancePixels=AutoRoute::TargetDistancePixels(target.itemMapROC,
                RelativeCoordinates::ImgMapCoordToROC(source.playerCoordinate,source.playerScene),
                source.minimapMotion.screenCenter,source.minimapMotion.pixelsPerUnit,frame.motion);
            // Live replanning keeps the planar distance above. Only the farming
            // candidates below must also be reachable on the player's floor.
            if(route.farmMode){
                const auto floor=LayeredMap::Read();
                const auto playerROC=RelativeCoordinates::ImgMapCoordToROC(source.playerCoordinate,source.playerScene);
                for(std::size_t index=static_cast<std::size_t>(route.currentTargetIndex);index<route.active->stops.size();++index){
                    const auto& item=route.active->stops[index];const auto key=AutoRoute::Key(item);
                    if(route.completed.contains(key)||route.active->skipped.contains(key))continue;
                    if(!LayeredMap::CanComplete(LayeredMap::RoleFor(item,floor)))continue;
                    observation.nearby.push_back({key,AutoRoute::TargetDistancePixels(item.itemMapROC,playerROC,
                        source.minimapMotion.screenCenter,source.minimapMotion.pixelsPerUnit,frame.motion)});
                }
            }
        }
        RoutePlanningService::ObserveProximity(observation);
    }
    presentedOverlay.Publish(std::move(frame));
}

bool App::MapViewportAnchorFresh() const {
	const auto lastFix = lastMapViewportFixMilliseconds.load();
	if (lastFix <= 0) return false;
	const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
	return now >= lastFix && now - lastFix <= kMapViewportFixFreshnessMs;
}

void App::NoteForegroundGame() {
	lastForegroundGameMilliseconds.store(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool App::FrameObserved() const {
	const auto lastForeground = lastForegroundGameMilliseconds.load();
	if (lastForeground <= 0) return false;
	const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
	if (now < lastForeground) return false;
	// Short once the map surface is up: the hold exists to absorb a foreground that flickers, not to
	// keep an overlay on top of whatever the player switched to. Under the capture freshness window
	// either way, so a surface nobody is watching expires rather than freezing on screen.
	return now - lastForeground <= (viewportWindow.Open()
		? kFocusHandoffHold : kFocusHold).count();
}

void App::PublishOverlayFrame(const CapturedFrame& requestedCapture, const MapViewportPrediction& viewport) {
    LocalizationLatencyTrace::Scope phase(localizationLatency, "overlay-publish", requestedCapture.frameId);
    // An asynchronous visual fix is tied to its original pixels, never a newer
    // capture. Expiry is checked by the renderer, not renewed by publication.
    const bool anchored = readoutVisualAnchor && readoutVisualAnchorGeneration == coordinateUiGeneration &&
        routeVisualFix && lastPositionCapturedAt == readoutVisualAnchor->capturedAt &&
        !viewportWindow.Open() && isExistMinMap.load();
    const CapturedFrame& captured = anchored ? *readoutVisualAnchor : requestedCapture;
    ReproCapture::Scope reproLayout({{"captureRun", coordinateSessionId}, {"frameId", captured.frameId},
        {"stage", "overlay-layout"}});
    OverlayFrame frame;
    frame.geometryRevision=captured.geometryRevision;
    frame.frameId = captured.frameId; frame.clientRect = captured.clientRect; frame.capturedAt = captured.capturedAt;
    frame.positionFrameId = routeFixSequence;
    const auto pacing = CurrentEffectivePacing();
    frame.maximumAge = std::chrono::milliseconds(std::max({500,
        2 * pacing.mapUpdateCycleMs,
        2 * pacing.minMapUpdateCycleMs,
        3 * static_cast<int>(pacing.ocrSubmissionInterval.count())}));
    if (anchored) frame.maximumAge = captured.maximumAge;
    frame.focused = FrameObserved();
    // "The big map is up" is the debounced UI state's answer, exactly as it is for the minimap below.
    // Whether this frame can be *placed* is a separate question, and the renderer already asks it:
    // ImageAnchoredOverlay::Update refuses an unreliable pose. Gating this flag on the instantaneous
    // predictor confidence as well made a momentary tracking miss publish a frame that says "no map",
    // which both dropped the markers until the next publication and - through
    // ImGuiOverWindows' minimapWindowRequested - collapsed the full-screen map overlay into the small
    // minimap panel. The 2026-09-28 player log holds a 16-second window (16:51:59-16:52:15) where the
    // state was BigMap, the probes saw the map, and no marker was drawn for any of it.
    frame.mapVisible = viewportWindow.Current(activeViewportWindow) && enabledMapShowItem.load() && !captured.image.empty() &&
        FrameObserved();
    frame.minimapVisible = isExistMinMap.load() && !viewportWindow.Open() && enabledMinMapShowItem.load() && !captured.image.empty();
    frame.playerScene = playerCurrentSceneId; frame.playerCoordinate = lastPlayerImgMapCoordinate;
    frame.viewportScene = viewport.sceneId; frame.viewportCenter = viewport.centerMapCoordinate;
    frame.viewportCorners = viewport.captureCorners;
    const auto mapArea = ScreenCoordinate::SpecifyScreenCoordinate(captured.clientRect,
        hud::kMapCenterArea);
    const double mapWidth = viewport.captureCorners.size() == 4
        ? viewport.captureCorners[2].x - viewport.captureCorners[0].x : 0.0;
    frame.mapMotion = {viewport.centerMapCoordinate,
        Coordinate(captured.clientRect.right / 2, captured.clientRect.bottom / 2),
        mapWidth > 0.0 ? (mapArea.rightPoint.x - mapArea.leftPoint.x) / mapWidth : 0.0,
        viewport.sceneId, mapViewportGeneration, captured.frameId, captured.capturedAt, viewport.confidence >= 2};
    frame.mapMotion.absoluteRevision = mapViewportAbsoluteRevision;
    frame.minimapMotion = {lastPlayerImgMapCoordinate,
        ScreenCoordinate::MinMapCircleCenterScreenCoordinate(captured.clientRect),
        GetMinimapProjectionGeometry(captured.clientRect, minimapTerrainScale).pixelsPerMapUnit,
        playerCurrentSceneId, coordinateUiGeneration, captured.frameId, captured.capturedAt,
        coordinateRecovery.State() == CoordinateLockState::Tracking};
    frame.minimapReadout.active = coordinateHandoff.ReadoutActive();
    // Copy provenance only after the accepted fix has committed the lock.
    // A fresh screenshot must never refresh this fix's original capture time.
    const auto sceneScale = Scene::MinimapScale(playerCurrentSceneId);
    if (playerLocationLock.valid &&
        playerLocationLock.sceneId == playerCurrentSceneId && playerLocationLock.generation == coordinateUiGeneration &&
        coordinateTrust.HasScene() && coordinateTrust.Scene() == playerCurrentSceneId &&
        routeFixSequence != 0 && routeFixCapturedAt == playerLocationLock.confirmedAt &&
        std::isfinite(minimapTerrainScale) && sceneScale > 0.0 &&
        minimapTerrainScale >= sceneScale * 0.85 && minimapTerrainScale <= sceneScale * 1.15) {
        const MinimapCoordinateProof proof{true, playerCurrentSceneId, coordinateUiGeneration,
            routeFixSequence, routeFixCapturedAt, minimapTerrainScale};
        if (frame.minimapReadout.active && !routeVisualFix) frame.minimapReadout = proof;
        // Only a committed absolute match or a measured contour against that
        // same reference is eligible. Both clocks retain their capture times.
        if (!frame.minimapReadout.active && minimapFixUsesReference && frame.minimapMotion.reliable &&
            trustedMinimapCapturedAt == lastPositionCapturedAt && trustedMinimapSceneId == playerCurrentSceneId &&
            trustedMinimapGeneration == coordinateUiGeneration &&
            frame.minimapMotion.center.x == playerLocationLock.mapCoordinate.x &&
            frame.minimapMotion.center.y == playerLocationLock.mapCoordinate.y) {
            frame.minimapVisual = proof;
            frame.minimapVisual.referenceFrame = trustedMinimapFrame;
            frame.minimapVisual.referenceAt = trustedMinimapCapturedAt;
        }
    }
    // OCR owns its accepted fix independently of a failed background SURF
    // search. Resolve this before the old-anchor retention and all consumers.
    const auto readoutPublicationAt = std::chrono::steady_clock::now();
    AuthorizeReadoutMinimapPublication(frame, readoutPublicationAt);
    const bool heldVisualAnchor = HasDisplayPosition(playerLocationLock.valid, playerLocationLock.sceneId,
        playerCurrentSceneId, playerLocationLock.generation, coordinateUiGeneration,
        playerLocationLock.confirmedAt, readoutPublicationAt) &&
        RetainAcceptedMinimapAnchor(frame, *overlayFrames.Read());
    if (frame.minimapReadout.active) {
        if (frame.minimapMotion.reliable)
            RuntimeStatus::SetLocalization("tracking", "readout-verified", DisplayLanguage::Choose("小地图定位正常", "Minimap located"));
        static auto lastReadoutPublicationReport = std::chrono::steady_clock::time_point{};
        if (readoutPublicationAt - lastReadoutPublicationReport >= std::chrono::seconds(1)) {
            lastReadoutPublicationReport = readoutPublicationAt;
            Diagnostics::Record("minimap-readout-publication", "frame=" + std::to_string(frame.frameId) +
                " authorized=" + std::to_string(frame.minimapMotion.reliable) +
                " fixFrame=" + std::to_string(frame.minimapReadout.fixFrameId) + " fixAgeMs=" +
                std::to_string(frame.minimapReadout.fixFrameId == 0 ? -1LL :
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        readoutPublicationAt - frame.minimapReadout.capturedAt).count()) + " visualState=" +
                std::string(CoordinateRecoveryController::StateName(coordinateRecovery.State())));
        }
    }
    frame.routePlayer={DrawItemBase::MarkerProfile(),coordinateSessionId,routeFixContinuity,routeFixSequence,
        playerCurrentSceneId,RelativeCoordinates::ImgMapCoordToROC(lastPlayerImgMapCoordinate,playerCurrentSceneId),
        routeFixCapturedAt,captured.capturedAt,routeVisualFix,
        frame.minimapVisible&&frame.minimapMotion.reliable&&frame.focused&&playerLocationLock.valid&&
        playerLocationLock.sceneId==playerCurrentSceneId&&DrawItemBase::IsMarkerGameFocused(hwnd),
        frame.maximumAge};
    RoutePlanningService::ObservePlayer(frame.routePlayer);
    const bool mapRequested = viewportWindow.Current(activeViewportWindow) && enabledMapShowItem.load();
    const bool minimapRequested = isExistMinMap.load() && !viewportWindow.Open() && enabledMinMapShowItem.load();
    if ((mapRequested && !frame.mapMotion.reliable) || (minimapRequested && !frame.minimapMotion.reliable)) {
        const auto previous = overlayFrames.Read();
        if (CanRetainOverlayAnchor(*previous, frame, mapRequested, minimapRequested)) return;
        frame.mapVisible = frame.minimapVisible = false;
    }
    if ((frame.mapVisible || frame.minimapVisible) && !heldVisualAnchor) {
        const auto area = frame.mapVisible ? mapArea : ScreenCoordinate::SpecifyScreenCoordinate(
            captured.clientRect, hud::kMinimap);
        const cv::Rect region(static_cast<int>(area.leftPoint.x), static_cast<int>(area.topPoint.y),
            static_cast<int>(area.rightPoint.x - area.leftPoint.x), static_cast<int>(area.bottomPoint.y - area.topPoint.y));
        if (region.width > 0 && region.height > 0 && (region & cv::Rect(0, 0, captured.image.cols, captured.image.rows)) == region) {
            frame.motionRegion = region;
            FrameStorage::Scope allocationOrigin(FrameStorage::Origin::MotionImage);
            frame.motionSourceSize = region.size();
            frame.motionImage = ScreenMotionTracker::FreezeSource(captured.image(region));
        }
    }
    frame.mapMarkers = DrawItemOnGameMap::Snapshot(); frame.minimapMarkers = DrawItemOnMinMap::Snapshot();
    RoutePlanningService::SetPlayerAvailable(frame.minimapVisible && frame.minimapMotion.reliable && frame.focused);
    const auto routeView = RoutePlanningService::View();
    if(routeView.active && frame.minimapVisible && routeView.navigating && routeView.active->sceneId==frame.playerScene) {
        frame.minimapFreeMarkers=AutoRoute::FreeMarkers(*routeView.active,routeView.completed,routeView.currentTargetIndex,routeView.orderRevision,true);
        const auto center=RelativeCoordinates::ImgMapCoordToROC(lastPlayerImgMapCoordinate,playerCurrentSceneId);
        for(auto& marker:frame.minimapFreeMarkers) {
            marker.point.screenCoordiante=ScreenCoordinate::ItemScreenCoordinateOnMinMap(captured.clientRect,marker.point.itemMapROC,center,minimapTerrainScale);
            frame.minimapMarkers.markers.push_back(marker.point);
        }
    }
    const auto gamepadProfile = DrawItemBase::MarkerProfile();
    if (frame.minimapVisible && frame.minimapMotion.reliable && frame.focused && frame.Fresh() &&
        overlayVisibility.Read()->AllowsMinimap(frame.frameId) && playerLocationLock.valid &&
        playerLocationLock.sceneId == frame.playerScene) {
        auto gamepadMarkers = frame.minimapMarkers;
        // Read once: individual cloud lookups scan the entire remote ID list and
        // can consume the source frame's lifetime before it is even published.
        const auto completions = DrawItemBase::ReadPointRenderCompletions(gamepadMarkers.sceneName);
        if (completions.ApplyTo(gamepadMarkers) && gamepadMarkers.profileId == gamepadProfile &&
            gamepadProfile == DrawItemBase::MarkerProfile()) {
            GamepadContextSnapshot::Shared().ObserveMinimap(coordinateSessionId, gamepadProfile, gamepadMarkers,
                RelativeCoordinates::ImgMapCoordToROC(frame.playerCoordinate, frame.playerScene),
                std::min(frame.capturedAt, playerLocationLock.confirmedAt), frame.capturedAt + frame.maximumAge,
                GamepadContextSnapshot::Clock::now(), frame.minimapMotion.pixelsPerUnit);
        } else {
            GamepadContextSnapshot::Shared().Invalidate(coordinateSessionId);
        }
    }
    if (frame.mapVisible && frame.mapMotion.reliable && frame.Fresh())
        GamepadContextSnapshot::Shared().ObserveMapScene(coordinateSessionId, gamepadProfile,
            Scene::SceneIdToName(frame.viewportScene), frame.capturedAt);
    // The frame carries its own route segments now: they are projected from the route plans just
    // below, so there is no cached list to seed from and nothing that can outlive the frame.
    const auto appendRoute = [&](const AutoRoute::Plan& plan, bool preview, bool handDrawn = false) {
        const bool onMap = frame.mapVisible && plan.sceneId == frame.viewportScene;
        const bool onMini = !preview && frame.minimapVisible && plan.sceneId == frame.playerScene && routeView.navigating;
        if (!onMap && !onMini) return;
        const auto centerROC = onMap ? RelativeCoordinates::ImgMapCoordToROC(viewport.centerMapCoordinate, viewport.sceneId) :
            RelativeCoordinates::ImgMapCoordToROC(lastPlayerImgMapCoordinate, playerCurrentSceneId);
        Coordinate previous = onMini ? centerROC : !preview && routeView.mapStart.valid && routeView.mapStart.sceneId == plan.sceneId ?
            routeView.mapStart.roc : plan.start.roc;
        bool first = true;
        for (const auto& stop : plan.stops) {
            const auto key = AutoRoute::Key(stop);
            if (!preview && (routeView.completed.contains(key) || plan.skipped.contains(key))) continue;
            const auto project = [&](const Coordinate& roc) {
                return onMap ? ScreenCoordinate::ItemScreenCoordinateOnMap(centerROC, roc, viewport.captureCorners, captured.clientRect) :
                    ScreenCoordinate::ItemScreenCoordinateOnMinMap(captured.clientRect, roc, centerROC, minimapTerrainScale);
            };
            RouteDatas segment(plan.name, plan.sceneId, {previous, stop.itemMapROC}, {project(previous), project(stop.itemMapROC)});
            segment.preview = preview; segment.emphasized = !preview && !handDrawn && first;
            segment.handDrawn = handDrawn;
            segment.profileId = plan.profileId;
            segment.routePlanId = plan.id;
            segment.orderRevision=routeView.orderRevision;
            if (onMini && segment.emphasized && !onMap && DirectionHud::CurrentMode()!=DirectionHud::Mode::Off) {
                frame.direction.itemId = stop.itemId;
                frame.direction.target = stop.elevation;
                if (stop.elevation.Usable() && lastCoordinateVisible) {
                    const auto player = ImgMapToWorldCoordinate(lastPlayerImgMapCoordinate, plan.sceneId);
                    frame.direction.player = navigationHeight.Read(plan.sceneId, coordinateUiGeneration,
                        NavigationHeight::Clock::now(), player.x, player.y);
                    const auto now = NavigationHeight::Clock::now();
                    if (DirectionHud::UsesAnchor(DirectionHud::CurrentMode()) &&
                        !coordinateHandoff.NeedsReadout(now) && frame.minimapMotion.reliable &&
                        HasDisplayPosition(playerLocationLock.valid, playerLocationLock.sceneId, plan.sceneId,
                            playerLocationLock.generation, coordinateUiGeneration, playerLocationLock.confirmedAt, now) &&
                        LookupAnchorPosition(stop.itemId, stop.elevation))
                        frame.direction.visualWorld = ImgMapToWorldCoordinate(playerLocationLock.mapCoordinate, plan.sceneId);
                }
            }
            (onMap ? frame.mapRoutes : frame.minimapRoutes).push_back(std::move(segment));
            previous = stop.itemMapROC; first = false;
        }
    };
    if (routeView.active) appendRoute(*routeView.active, false);
    if(routeView.active&&routeView.previousTarget&&routeView.autoReplanEnabled&&
        (routeView.navigationStatus=="navigating"||routeView.navigationStatus=="waitingForLocation")){
        const auto& plan=*routeView.active;const auto& target=*routeView.previousTarget;
        const bool onMap=frame.mapVisible&&plan.sceneId==frame.viewportScene&&routeView.mapStart.valid&&routeView.mapStart.sceneId==plan.sceneId;
        const bool onMini=frame.minimapVisible&&plan.sceneId==frame.playerScene&&frame.routePlayer.Fresh(std::chrono::steady_clock::now());
        if(onMap||onMini){
            const auto start=onMap?routeView.mapStart.roc:frame.routePlayer.roc;
            const auto center=onMap?RelativeCoordinates::ImgMapCoordToROC(viewport.centerMapCoordinate,viewport.sceneId):start;
            const auto project=[&](Coordinate roc){return onMap?ScreenCoordinate::ItemScreenCoordinateOnMap(center,roc,viewport.captureCorners,captured.clientRect):
                ScreenCoordinate::ItemScreenCoordinateOnMinMap(captured.clientRect,roc,start,minimapTerrainScale);};
            RouteDatas hint(plan.name,plan.sceneId,{start,target.itemMapROC},{project(start),project(target.itemMapROC)});
            hint.previousTarget=true;hint.profileId=plan.profileId;hint.routePlanId=plan.id;hint.orderRevision=routeView.orderRevision;
            (onMap?frame.mapRoutes:frame.minimapRoutes).push_back(std::move(hint));
        }
    }
    if (routeView.enabled && routeView.preview) appendRoute(*routeView.preview, true);
    // The line being drawn by hand joins the frame through the same projection, but marks itself so
    // the renderer draws it as the solid, arrowed path the player is building. That covers a drawing
    // in progress and one that was finished but not saved yet — it stays on the map until the player
    // decides to keep or discard it.

    ProjectMinimapLayout(frame,
        RelativeCoordinates::ImgMapCoordToROC(frame.minimapMotion.center, frame.minimapMotion.scene));
    if (frame.minimapReadout.active && frame.minimapMotion.reliable &&
        frame.minimapReadout.fixFrameId != lastReadoutPublishedFix &&
        lastReadoutAcceptedAt != std::chrono::steady_clock::time_point{}) {
        lastReadoutPublishedFix = frame.minimapReadout.fixFrameId;
        const auto publishedAt = std::chrono::steady_clock::now();
        Diagnostics::Record("readout-commit-to-layout", "fixFrame=" + std::to_string(lastReadoutPublishedFix) +
            " layoutFrame=" + std::to_string(frame.frameId) +
            " process=" + std::to_string(GetCurrentProcessId()) + " session=" + std::to_string(coordinateSessionId) + " generation=" + std::to_string(coordinateUiGeneration) +
            " acceptedSteadyMs=" + std::to_string(std::chrono::duration<double,std::milli>(lastReadoutAcceptedAt.time_since_epoch()).count()) +
            " publishedSteadyMs=" + std::to_string(std::chrono::duration<double,std::milli>(publishedAt.time_since_epoch()).count()) +
            " durationMs=" +
            std::to_string(std::chrono::duration<double,std::milli>(publishedAt-lastReadoutAcceptedAt).count()));
    }
    overlayFrames.Publish(std::move(frame));
}
