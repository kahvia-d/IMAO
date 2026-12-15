#include "Runtime/UiLanguage.h"
#include "DLL_API.h"
#include "Runtime/GameCaptureTarget.h"
#include "Runtime/CaptureApartment.h"
#include "Runtime/RoutePlanningService.h"
#include <iostream>
#include"App/App.h"
#include "ImguiDraw/Items/DrawItemBase.h"
#include "Coordinate/IdentifyWorldCoordinates/IdentifyWorldCoordinates.h"
#include "Coordinate/VisualLocalization/GlobalVisualLocalizer.h"
#include "App/MapViewportLocalizer.h"
#include "Coordinate/VisualLocalization/DenseMapConfirmer.h"
#include "ImguiDraw/ImGuiOverWindows.h"
#include "WindowsCapture/BitBltCapture/BitBltCapture.h"
#include "ImguiDraw/InteractiveInterface/Notification.h"
#include "ImguiDraw/Items/DrawItemOnGameMap.h"
#include "ImguiDraw/Items/DrawItemOnMinMap.h"
#include "Diagnostics/Diagnostics.h"
#include "Feature/RuntimeFeatureRepository.h"
#include "Runtime/LayeredMapState.h"
#include "Runtime/RuntimeStatus.h"
#include "Runtime/StructuredLogger.h"
#include "Runtime/IsolationSwitches.h"
#include "Runtime/FrameStorageTrace.h"
#include "Runtime/CaptureStartup.h"
#include "util.h"
#include <condition_variable>
#include <DbgHelp.h>
#include <filesystem>
#include <mutex>
#include <thread>
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "Dbghelp.lib")
using namespace std;

HINSTANCE g_hDllInstance = NULL;
// 1 = Windows Graphics Capture, which never asks the game window to render into a device context.
// Startup falls back to BitBlt (0) when it cannot produce a first frame.
std::atomic_int CaptureWay = 1;
std::atomic_int minMapDataUpdateCycle = 100;
std::atomic_int mapDataUpdateCycle = 60;
std::atomic_int performanceProfileSetting = 1;
std::atomic_int captureMaxFpsSetting = 20;
std::atomic_int ocrUpdateCycleSetting = 150;
std::atomic_bool enabledMapShowItem = false;
std::atomic_bool enabledMinMapShowItem = true;

namespace {
std::mutex runtimeMutex;
std::condition_variable runtimeCondition;
std::jthread runtimeThread;
bool runtimeInitialized = false;
bool runRequested = false;
bool runtimeRunning = false;
bool shutdownRequested = false;
HWND requestedWindow = nullptr;
DWORD requestedProcessId = 0;
std::once_flag drawItemsInitialized;

// Session ownership also covers partial startup and exception unwinding. Route
// drawing stops before its App pointer can be destroyed.
struct OverlaySession {
    std::unique_ptr<App> app;
    std::unique_ptr<ImGuiOverWindows> overlay;
    ~OverlaySession() {
        if (overlay) overlay->Stop();
        if (app) app->StopTasks();
        RoutePlanningService::SessionStopped();
        Notification::Stop();
    }
};

// One overlay session on one capture method, including the wait until the player stops it. A failed
// attempt reports false after tearing itself down, which is what lets the caller retry with the other
// capture method instead of reporting a core fault.
bool RunOverlayAttempt(HWND hwnd, const RECT& clientRect, bool useGraphicsCapture, bool fallback, std::stop_token stopToken) {
    optional<CaptureApartment> apartment;
    if (useGraphicsCapture) apartment.emplace();
    optional<BitBltCapture> bitBltCapture;
    optional<CaptureSnapshot> graphicsCapture;
    if (useGraphicsCapture) graphicsCapture.emplace(hwnd);
    else bitBltCapture.emplace(hwnd);

    OverlaySession session;
    Notification::Start();
    session.app = make_unique<App>(graphicsCapture, bitBltCapture, hwnd, clientRect);
    auto& currentApp = session.app;
    App::SetUpdateMapDataCycleTime(mapDataUpdateCycle.load());
    App::SetUpdateMinMapDataCycleTime(minMapDataUpdateCycle.load());
    App::SetPerformanceProfile(performanceProfileSetting.load());
    App::SetCaptureMaxFps(captureMaxFpsSetting.load());
    App::SetOcrUpdateCycleTime(ocrUpdateCycleSetting.load());
    App::SetEnabledMapShowItem(enabledMapShowItem.load());
    App::SetEnabledMinMapShowItem(enabledMinMapShowItem.load());
    session.overlay = make_unique<ImGuiOverWindows>(hwnd, *currentApp);

    if (!currentApp->StartTasks()) return false;

    if (fallback) {
        Notification::AddInfo(NotificationDatas(DisplayLanguage::Choose("Windows Graphics Capture 启动失败，已自动改用 BitBlt 捕获画面", "Windows Graphics Capture failed. Switched to BitBlt."), 10));
    }
    RuntimeStatus::SetCoreState("running", DisplayLanguage::Choose("核心正在运行", "Core running"));
    {
        std::unique_lock lock(runtimeMutex);
        while (!stopToken.stop_requested() && !shutdownRequested && runRequested && !currentApp->HasStopped() &&
            !session.overlay->HasStopped())
            runtimeCondition.wait_for(lock, std::chrono::milliseconds(100));
        if (runRequested && (currentApp->HasStopped() || session.overlay->HasStopped()) && !shutdownRequested &&
            RuntimeStatus::Snapshot().coreState != "faulted")
            RuntimeStatus::SetCoreState("faulted", DisplayLanguage::Choose("运行任务意外停止，请检查游戏窗口后重试", "Task stopped unexpectedly. Check the game window and try again."));
        runRequested = false;
    }
    return true;
}

std::string WideToUtf8(const std::wstring& value) {
	if (value.empty()) return {};
	const int count = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
		nullptr, 0, nullptr, nullptr);
	std::string result(static_cast<size_t>(count), '\0');
	if (count > 0) {
		WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
			result.data(), count, nullptr, nullptr);
	}
	return result;
}

// Native access violations bypass the managed WinUI exception handler.  Keep
// the normal crash behavior, but leave a minidump next to the app so a repeat
// fault can be mapped to the exact native call chain instead of only a DLL
// offset from Windows Event Viewer.
LONG WINAPI WriteNativeCrashDump(EXCEPTION_POINTERS* exceptionPointers) {
	static volatile LONG writing = 0;
	if (InterlockedCompareExchange(&writing, 1, 0) != 0) {
		return EXCEPTION_CONTINUE_SEARCH;
	}

	const std::filesystem::path crashDirectory = StructuredLogger::CrashDirectory();
	std::error_code directoryError;
	std::filesystem::create_directories(crashDirectory, directoryError);
	if (directoryError) return EXCEPTION_CONTINUE_SEARCH;

	SYSTEMTIME now{};
	GetLocalTime(&now);
	const std::wstring dumpName = L"IMao-Core-" + std::to_wstring(now.wYear) + L"-" +
		std::to_wstring(now.wMonth) + L"-" + std::to_wstring(now.wDay) + L"-" +
		std::to_wstring(now.wHour) + L"-" + std::to_wstring(now.wMinute) + L"-" +
		std::to_wstring(now.wSecond) + L".dmp";
	const std::wstring dumpPath = (crashDirectory / dumpName).wstring();
	const HANDLE file = CreateFileW(dumpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return EXCEPTION_CONTINUE_SEARCH;
	}
	MINIDUMP_EXCEPTION_INFORMATION exceptionInfo{};
	exceptionInfo.ThreadId = GetCurrentThreadId();
	exceptionInfo.ExceptionPointers = exceptionPointers;
	exceptionInfo.ClientPointers = FALSE;
	MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
		static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules |
			MiniDumpWithIndirectlyReferencedMemory),
		exceptionPointers == nullptr ? nullptr : &exceptionInfo, nullptr, nullptr);
	CloseHandle(file);
	StructuredLogger::Record("fatal", "crash", "native-unhandled-exception", WideToUtf8(dumpPath));
	return EXCEPTION_CONTINUE_SEARCH;
}
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    switch (ul_reason_for_call) {
    case DLL_PROCESS_ATTACH:
        g_hDllInstance = hModule;
        break;
    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH:
    case DLL_PROCESS_DETACH:
        break;
    }
    return TRUE;
}

void GetMyMessage(char* buffer, int bufferSize)
{
    const char* message = "Hello from C++ DLL!";
    if (buffer != nullptr && bufferSize > 0) {
        // 安全复制字符串，防止缓冲区溢出
        strncpy_s(buffer, bufferSize, message, _TRUNCATE);
    }
}

void SetMinMapDataUpdateCycle(int cycleTime){
    App::SetUpdateMinMapDataCycleTime(cycleTime);
    minMapDataUpdateCycle = cycleTime;
}

void SetMapDataUpdateCycle(int cycleTime){
    App::SetUpdateMapDataCycleTime(cycleTime);
    mapDataUpdateCycle = cycleTime;
}

void SetPerformanceProfile(int profile){
    App::SetPerformanceProfile(profile);
    performanceProfileSetting = profile;
}

void SetCaptureMaxFps(int maxFps){
    App::SetCaptureMaxFps(maxFps);
    captureMaxFpsSetting = maxFps;
}

void SetOcrUpdateCycle(int cycleTime){
    App::SetOcrUpdateCycleTime(cycleTime);
    ocrUpdateCycleSetting = cycleTime;
}

void RuntimeMain(std::stop_token stopToken) {
	for (;;) {
		HWND hwnd = nullptr;
		{
			std::unique_lock lock(runtimeMutex);
			runtimeCondition.wait(lock, [&] {
				return stopToken.stop_requested() || shutdownRequested || runRequested;
			});
			if (stopToken.stop_requested() || shutdownRequested) return;
			hwnd = requestedWindow;
			runtimeRunning = true;
		}
        FrameStorage::Mark("recognition-start");
		RuntimeStatus::SetCoreState("startingOverlay", DisplayLanguage::Choose("正在初始化游戏叠加层", "Preparing overlay"));

		RECT clientRect{};
		if (!GetUsableClientRect(hwnd, clientRect) || !GameCaptureTarget::Client(hwnd, clientRect)) {
			Diagnostics::Initialize();
			Diagnostics::Record("core-start-rejected", "game window was no longer usable when startup began");
			std::scoped_lock lock(runtimeMutex);
			runRequested = false;
			runtimeRunning = false;
			RuntimeStatus::SetCoreState("waitingForGame", DisplayLanguage::Choose("未找到可用的游戏窗口", "No game window available"));
			continue;
		}

        bool started = false;
        bool cancelled = false;
        try {
        const auto cloud = GameCaptureTarget::Read();
        const bool preferGraphics = PreferGraphicsCapture();
        const auto canStart = [&] {
            std::scoped_lock lock(runtimeMutex);
            cancelled = stopToken.stop_requested() || shutdownRequested || !runRequested;
            return !cancelled;
        };
        const auto attempt = [&](bool graphics) {
            if (!canStart()) return false;
            return RunOverlayAttempt(hwnd,clientRect,graphics,preferGraphics && !graphics,stopToken);
        };
        const auto report = [&](bool graphics, const std::string& reason) {
            Diagnostics::Record("capture-attempt-failed", std::string("capture=") +
                (graphics ? "wgc" : cloud ? "printwindow" : "bitblt") + " error=" + reason);
        };
        const auto retry = [&] {
            if (!canStart()) return false;
            if (cloud) {
                std::string error;
                if (!GameCaptureTarget::RefreshBrowserSurface(error) || GameCaptureTarget::Revision() != cloud->revision) {
                    Diagnostics::Record("capture-retry-rejected", "browser target changed " + error);
                    return false;
                }
            }
            return true;
        };
        started = CaptureStartup::Run(preferGraphics,attempt,report,retry);
		if (!started && canStart()) {
			if (RuntimeStatus::Snapshot().coreState != "faulted") {
				RuntimeStatus::SetCoreState("faulted", cloud ?
                    DisplayLanguage::Choose("未能获取云鸣潮画面，请保持游戏标签页可见并重新选择窗口", "Keep the cloud game tab visible and select its window again.") :
                    DisplayLanguage::Choose("叠加层启动失败，请回到可见的游戏窗口后重试", "Overlay failed. Return to the visible game window and try again."));
			}
			Notification::AddError(NotificationDatas(RuntimeStatus::Snapshot().message, 10));
		}

        } catch (const std::exception& exception) {
            Diagnostics::Record("runtime-session-error", exception.what());
            RuntimeStatus::SetCoreState("faulted", DisplayLanguage::Choose("运行会话异常，已停止并释放资源", "Session stopped after an error. Resources released."));
        } catch (...) {
            Diagnostics::Record("runtime-session-error", "unknown exception");
            RuntimeStatus::SetCoreState("faulted", DisplayLanguage::Choose("运行会话异常，已停止并释放资源", "Session stopped after an error. Resources released."));
        }
        DrawItemOnGameMap::ClearNearItemsData();
        DrawItemOnMinMap::ClearNearItemsData();
        // Capture retries share the workers. Only retire them after the last
        // attempt's threads and app have exited. The next session initializes
        // fresh matchers against the same verified indices.
        MapViewportLocalizer::Shutdown();
        GlobalVisualLocalizer::Shutdown();
        IdentifyWorldCoordinates::Shutdown();
        DenseMapConfirmer::ReleaseSessionTiles();
        if (!stopToken.stop_requested()) {
            RuntimeFeatureRepository::Instance().ReleaseSessionPages();
            LayeredMap::ReleaseSessionPages();
        }
        FrameStorage::ReportCaptureStop();
        FrameStorage::Mark("session-stopped");
        FrameStorage::Report("session-stopped");

		{
			std::scoped_lock lock(runtimeMutex);
			runtimeRunning = false;
            runRequested = false;
		}
		if (!stopToken.stop_requested() && (started || cancelled) && RuntimeStatus::Snapshot().coreState != "faulted") RuntimeStatus::SetCoreState("ready", DisplayLanguage::Choose("核心已就绪", "Core ready"));
		if (stopToken.stop_requested()) return;
	}
}

void Initi()
{
    SetConsoleOutputCP(CP_UTF8);
	if (g_hDllInstance == NULL) g_hDllInstance = GetModuleHandleW(nullptr);
	StructuredLogger::Initialize();
	SetUnhandledExceptionFilter(WriteNativeCrashDump);
	std::scoped_lock lock(runtimeMutex);
	if (runtimeInitialized) return;
	if (!FrameStorage::stageSink) FrameStorage::InstallFromEnvironment();
	std::call_once(drawItemsInitialized, [] { DrawItemBase::Initi(); });
	Diagnostics::Initialize();
	// Before a single region pack is read: the floor under "what does IMAO cost", with the modules loaded and
	// the logger running but no map data yet.
	Diagnostics::RecordMemory("core-baseline");
	const auto assetRoot = ResourceSnapshotContext::BaselineRoot();
	RuntimeFeatureRepository::Instance().BeginPreload(assetRoot);
	// Layered-floor indexes travel inside the region packs; load whatever is there so the
	// marker display can tell which floor the player is standing on. Regions without layered
	// maps have no index and behave exactly as before.
	LayeredMap::Install(assetRoot / "FeaturesDatas", LayeredMap::DescriptorStorage::FileBacked, [] {
        std::string error;
        auto resources = RuntimeFeatureRepository::Instance().AwaitReady(error);
        if (!resources) Diagnostics::Record("layered-floor-index", "source unavailable: " + error);
        return resources;
    });
	Diagnostics::RecordMemory("layered-floor-index");
    FrameStorage::Mark("floor-index-ready");
	Diagnostics::Record("ocr-preload", "deferred=until-app-ready background preload");
	shutdownRequested = false;
	runRequested = false;
	runtimeRunning = false;
	runtimeThread = std::jthread(RuntimeMain);
	runtimeInitialized = true;
	RuntimeStatus::SetCoreState("ready", DisplayLanguage::Choose("核心已就绪，等待游戏启动", "Core ready. Waiting for the game"));
}

int Start() { return StartWithCaptureTarget(std::nullopt); }

int StartWithCaptureTarget(std::optional<GameCaptureTarget::Selection> target) {
    const HWND gameWindow = target ? target->window : GetWindowHandleByProcessName(L"Client-Win64-Shipping.exe");
    RECT clientRect{};
	std::scoped_lock lock(runtimeMutex);
    if (runtimeInitialized && !shutdownRequested && (runtimeRunning || runRequested)) {
        const auto active=GameCaptureTarget::Read();
        return gameWindow==requestedWindow && active.has_value()==target.has_value() &&
            (!target || (active->window==target->window && active->process==target->process && active->created==target->created)) ? 1 : 0;
    }
    if (runtimeInitialized && gameWindow && (!target || (GameCaptureTarget::Matches(*target) && GameCaptureTarget::ProcessCreated(target->process)==target->created)) && GetUsableClientRect(gameWindow, clientRect) &&
		!runtimeRunning && !runRequested && !shutdownRequested) {
		GameCaptureTarget::Set(target);
		requestedWindow = gameWindow;
        GetWindowThreadProcessId(gameWindow, &requestedProcessId);
		runRequested = true;
		runtimeCondition.notify_all();
		RuntimeStatus::SetCoreState("startingOverlay", DisplayLanguage::Choose("已找到游戏窗口，正在启动", "Game window detected. Starting"));
        return 1;
    }
    return 0;
}

bool TryGetGameWindowClientBounds(RECT* bounds) {
    if (!bounds) return false;
    *bounds = {};
    std::scoped_lock lock(runtimeMutex);
    const HWND window = requestedWindow;
    DWORD processId = 0;
    if (!runtimeInitialized || shutdownRequested || !runRequested || !window || !IsWindow(window) ||
        !IsWindowVisible(window) || IsIconic(window) || !GetWindowThreadProcessId(window, &processId) ||
        !requestedProcessId || processId != requestedProcessId) return false;

    // The IPC caller may have a different DPI context. Ask for physical client
    // coordinates explicitly, and restore its context before returning.
    using SetThreadContext = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
    const auto setContext = reinterpret_cast<SetThreadContext>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
    if (!setContext) return false;
    const auto previousContext = setContext(reinterpret_cast<DPI_AWARENESS_CONTEXT>(static_cast<INT_PTR>(-4)));
    if (!previousContext) return false;
    struct RestoreContext {
        SetThreadContext set; DPI_AWARENESS_CONTEXT previous;
        ~RestoreContext() { set(previous); }
    } restore{setContext, previousContext};
    RECT client{};
    if (!GetClientRect(window, &client) || client.right <= client.left || client.bottom <= client.top) return false;
    POINT first{client.left, client.top}, last{client.right, client.bottom};
    if (!ClientToScreen(window, &first) || !ClientToScreen(window, &last) || last.x <= first.x || last.y <= first.y) return false;
    *bounds = {first.x, first.y, last.x, last.y};
    return true;
}

void Stop(){
	std::scoped_lock lock(runtimeMutex);
	runRequested = false;
	runtimeCondition.notify_all();
	RuntimeStatus::SetCoreState(runtimeRunning ? "stopping" : "ready", runtimeRunning ? DisplayLanguage::Choose("正在停止核心", "Stopping core") : DisplayLanguage::Choose("核心已就绪", "Core ready"));
}

void Shutdown() {
	std::jthread thread;
	{
		std::scoped_lock lock(runtimeMutex);
		if (!runtimeInitialized) return;
		shutdownRequested = true;
		runRequested = false;
		runtimeThread.request_stop();
		thread = std::move(runtimeThread);
		runtimeCondition.notify_all();
	}
	if (thread.joinable()) thread.join();
	DrawItemBase::Shutdown();
	MapViewportLocalizer::Shutdown();
	GlobalVisualLocalizer::Shutdown();
	IdentifyWorldCoordinates::Shutdown();
	RuntimeFeatureRepository::Instance().Shutdown();
    FrameStorage::Mark("core-shutdown");
    FrameStorage::Report("core-shutdown");
	{
		std::scoped_lock lock(runtimeMutex);
		runtimeInitialized = false;
		runtimeRunning = false;
		shutdownRequested = false;
		requestedWindow = nullptr;
        requestedProcessId = 0;
	}
	RuntimeStatus::SetCoreState("stopped", DisplayLanguage::Choose("核心已停止", "Core stopped"));
}

void EnabledMinMapShowItem(bool setValue)
{
    App::SetEnabledMinMapShowItem(setValue);
    enabledMinMapShowItem = setValue;
}

void EnabledMapShowItem(bool setValue)
{
    App::SetEnabledMapShowItem(setValue);
    enabledMapShowItem = setValue;
}

void AddItem(const char* itemId)
{
    DrawItemBase::AddItemDataFromJson(String(itemId));
}

void ClearItem(const char* itemId)
{
    DrawItemBase::ClearItemData(String(itemId));
}

bool PreferGraphicsCapture() { return CaptureWay.load() != 0; }

void SetCaptureWay(int setValue) {
    if (setValue != 0 and setValue != 1) {
        CaptureWay = 0;
    }
    else {
        CaptureWay = setValue;
    }
}

void SetVisibleSavedPoints(bool setValue) {
    DrawItemOnGameMap::SetVisibleSavedPoints(setValue);
}

void SetKeepOverlayHidden(bool setValue) {
    ImGuiOverWindows::SetKeepWindowHidden(setValue);
}

void SetHoldOverlayPresent(bool setValue) {
    ImGuiOverWindows::SetHoldPresentEnabled(setValue);
}

void SetIsolationSwitches(int setValue) {
    const int applied = Isolation::Set(setValue);
    StructuredLogger::Record("info", "core", "isolation-switches",
        "mask=" + std::to_string(applied) + " mode=" + Isolation::DescribeAscii(applied));
}

void SetOverlayPresentMode(int setValue) {
    ImGuiOverWindows::SetPresentMode(setValue);
    StructuredLogger::Record("info", "core", "overlay-present-mode",
        std::string("requested=") + std::to_string(setValue) + " applied=" +
        std::to_string(ImGuiOverWindows::PresentMode()));
}
