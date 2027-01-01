#include "../Runtime/UiLanguage.h"
#include "../DLL_API.h"
#include "../Runtime/BrowserCapture.h"
#include "../Runtime/CaptureApartment.h"
#include "../WindowsCapture/WindowsGraphicsCapture/CaptureCallbackGate.h"
#include "../Diagnostics/Diagnostics.h"
#include "../Diagnostics/ReproCapture.h"
#include "../Runtime/RuntimeStatus.h"
#include "../Runtime/DirectionMode.h"
#include "../Runtime/ResourceSnapshotContext.h"
#include "../Runtime/StructuredLogger.h"
#include "../Runtime/TextEncoding.h"
#include "../Feature/RuntimeFeatureRepository.h"
#include "../Coordinate/VisualLocalization/GlobalVisualLocalizer.h"
#include "../App/MapViewportLocalizer.h"
#include "../ImguiDraw/Items/DrawItemBase.h"
#include "../ImguiDraw/Items/DrawItemOnMinMap.h"
#include "../Runtime/RoutePlanningService.h"
#include "../Runtime/FarmMode.h"
#include "../Runtime/MarkerLayout.h"
#include "../Runtime/OverlayUiScale.h"
#include "../Runtime/RuntimeHotkeys.h"
#include "../Runtime/MarkerGuideProtocol.h"
#include "../Runtime/GamepadContext.h"
#include "../Runtime/GuideHotkeyRouting.h"
#include "../Runtime/GamepadCursorTargets.h"
#include "../Runtime/GamepadCursorGeometry.h"
#include "../Runtime/FrameState.h"
#include "../App/GamepadMapCursorDetector.h"
#include "../Runtime/RouteGamepadBridge.h"
#include "../Runtime/MapToolsBridge.h"
#include "../Runtime/GamepadWorldActions.h"
#include "../Runtime/IsolationSwitches.h"
#include "MemoryLifecycle.h"
#include "BackgroundSession.h"
#include "Guide/NativeGuide.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <exception>
#include <future>
#include <string_view>
#include <iostream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <wil/resource.h>
#include <winrt/base.h>

using json = nlohmann::json;

namespace {
constexpr int kProtocolVersion = 1;
DWORD controllerProcessId = 0;

#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((DPI_AWARENESS_CONTEXT)-4)
#endif

// CoreHost is an independent process, so it cannot inherit WinUI's manifest.
// Enable DPI awareness before querying the game window; otherwise Windows
// virtualizes a 1920x1080 client as 1536x864 at 125% scaling and every capture,
// map-recognition ROI, and overlay coordinate is offset/scaled incorrectly.
void EnablePerMonitorDpiAwareness() {
    using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    const auto user32 = GetModuleHandleW(L"user32.dll");
    const auto setAwareness = user32 == nullptr ? nullptr : reinterpret_cast<SetProcessDpiAwarenessContextFn>(
        GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (setAwareness != nullptr && setAwareness(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        StructuredLogger::Record("info", "host", "dpi-awareness", "mode=per-monitor-v2 result=enabled");
        return;
    }

    const DWORD contextError = GetLastError();
    // ERROR_ACCESS_DENIED means a manifest or an earlier initializer already
    // selected an awareness context, which is safe and does not need fallback.
    if (contextError == ERROR_ACCESS_DENIED) {
        StructuredLogger::Record("info", "host", "dpi-awareness", "mode=already-configured result=enabled");
        return;
    }
    if (SetProcessDPIAware()) {
        StructuredLogger::Record("info", "host", "dpi-awareness", "mode=system-aware-fallback result=enabled");
        return;
    }
    StructuredLogger::Record("warning", "host", "dpi-awareness", "result=failed error=" +
        std::to_string(contextError) + " fallbackError=" + std::to_string(GetLastError()));
}

std::wstring Utf8ToWide(const std::string& value) {
    if (value.empty()) return {};
    const int count = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(count), L'\0');
    if (count > 0) MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), result.data(), count);
    return result;
}

class PipeConnection {
public:
    explicit PipeConnection(HANDLE handle) : handle(handle) {}
    ~PipeConnection() { Close(); }

    bool Send(const json& value) {
        const std::string payload = DumpJsonText(value) + "\n";
        std::scoped_lock lock(writeMutex);
        DWORD written = 0;
        return Transfer(true, const_cast<char*>(payload.data()), static_cast<DWORD>(payload.size()), written, 2000) && written == payload.size();
    }

    bool ReadLine(std::string& line) {
        for (;;) {
            const auto newline = incoming.find('\n');
            if (newline != std::string::npos) {
                line = incoming.substr(0, newline);
                incoming.erase(0, newline + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                return true;
            }
            char chunk[4096];
            DWORD received = 0;
            if (!Transfer(false, chunk, sizeof(chunk), received, INFINITE) || received == 0) return false;
            incoming.append(chunk, received);
            if (incoming.size() > 1024 * 1024) return false;
        }
    }

    void Close() {
        std::scoped_lock lock(writeMutex);
        if (handle == INVALID_HANDLE_VALUE) return;
        DisconnectNamedPipe(handle);
        CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
    }

    void Disconnect() { DisconnectNamedPipe(handle); }

private:
    bool Transfer(bool writing, void* buffer, DWORD size, DWORD& transferred, DWORD timeout) {
        if (handle == INVALID_HANDLE_VALUE) return false;
        OVERLAPPED operation{};
        operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!operation.hEvent) return false;
        const BOOL started = writing ? WriteFile(handle, buffer, size, &transferred, &operation)
                                     : ReadFile(handle, buffer, size, &transferred, &operation);
        bool succeeded = started != FALSE;
        if (!started && GetLastError() == ERROR_IO_PENDING) {
            if (WaitForSingleObject(operation.hEvent, timeout) != WAIT_OBJECT_0) {
                CancelIoEx(handle, &operation);
                // Drain cancellation before the stack OVERLAPPED and buffer disappear.
                GetOverlappedResult(handle, &operation, &transferred, TRUE);
            }
            else succeeded = GetOverlappedResult(handle, &operation, &transferred, FALSE) != FALSE;
        }
        CloseHandle(operation.hEvent);
        return succeeded;
    }
    std::string incoming;
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::mutex writeMutex;
};

json StatusEvent() {
    const auto status = RuntimeStatus::Snapshot();
    return {
        { "version", kProtocolVersion }, { "type", "status" }, { "coreVersion", ResourceSnapshotContext::AppVersion() },
        { "resourceSnapshotId", ResourceSnapshotContext::Id() },
        { "resourcesReady", RuntimeFeatureRepository::Instance().IsReady() },
        { "sequence", status.sequence }, { "coreState", status.coreState },
        { "gameState", status.gameState }, { "localization", status.localization },
        { "quality", status.quality }, { "message", status.message },
        { "hint", status.hint },
        { "ocrBackend", {{"requested", status.ocrRequested}, {"backend", status.ocrBackend},
            {"adapter", status.ocrAdapter}, {"fallback", status.ocrFallback}} },
        { "minimapMarkers", status.minimapMarkers }, { "mapMarkers", status.mapMarkers },
        { "frameMilliseconds", status.frameMilliseconds }, { "gameFocused", status.gameFocused },
        { "lastGoodAgeMilliseconds", status.lastGoodAgeMilliseconds },
        { "minimapRawKeypoints", status.minimapRawKeypoints },
        { "minimapRetainedKeypoints", status.minimapRetainedKeypoints },
        { "minimapDynamicMaskPercent", status.minimapDynamicMaskPercent },
        { "statusBarEnabled", status.statusBarEnabled },
        { "mapStatusBarEnabled", status.mapStatusBarEnabled },
        { "statusBallEnabled", status.statusBallEnabled },
        { "directionMode", static_cast<int>(DirectionHud::CurrentMode()) },
        { "diagnosticCapture", ReproCapture::Status() }
    };
}

json LogEvent(const StructuredLogEvent& event) {
    return {
        { "version", kProtocolVersion }, { "type", "log" },
        { "timestamp", event.timestamp }, { "severity", event.severity },
        { "category", event.category }, { "message", event.message }, { "details", event.details }
    };
}

// Pipe writes are synchronous.  They must never run on the resource-loading
// thread: if the UI is busy and its pipe buffer fills, a synchronous log write
// previously froze preload immediately after a visible "feature-pack loaded"
// event.  Keep only the latest status and use a bounded queue for logs/control
// replies so a slow UI cannot turn into a slow CoreHost.
class PipeEventDispatcher {
public:
    explicit PipeEventDispatcher(PipeConnection& connection)
        : connection(connection), writer([this](std::stop_token stopToken) { WriteEvents(stopToken); }) {}

    ~PipeEventDispatcher() { Stop(); }

    void PublishStatus(json status) {
        {
            std::scoped_lock lock(mutex);
            latestStatus = std::move(status);
        }
        wake.notify_one();
    }

    void PublishEvent(json event) {
        {
            std::scoped_lock lock(mutex);
            if (events.size() >= kMaximumQueuedEvents) {
                const auto oldestLog = std::find_if(events.begin(), events.end(), [](const json& queued) {
                    return queued.value("type", "") == "log";
                });
                if (oldestLog != events.end()) {
                    events.erase(oldestLog);
                }
                else if (event.value("type", "") == "log") {
                    return;
                }
                else {
                    events.pop_front();
                }
            }
            events.push_back(std::move(event));
        }
        wake.notify_one();
    }

    void PublishRoutePlanning(json event) {
        {
            std::scoped_lock lock(mutex);
            latestRoutePlanning = std::move(event);
        }
        wake.notify_one();
    }

    void Stop() {
        if (!writer.joinable()) return;
        {
            std::scoped_lock lock(mutex);
            writer.request_stop();
        }
        wake.notify_all();
        writer.join();
    }

private:
    void WriteEvents(std::stop_token stopToken) {
        while (!stopToken.stop_requested()) {
            json next;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, [&] {
                    return stopToken.stop_requested() || latestStatus.has_value() || latestRoutePlanning.has_value() || !events.empty();
                });
                if (stopToken.stop_requested()) return;
                if (latestStatus.has_value()) {
                    next = std::move(*latestStatus);
                    latestStatus.reset();
                }
                else if (!events.empty()) {
                    next = std::move(events.front());
                    events.pop_front();
                }
                else {
                    next = std::move(*latestRoutePlanning);
                    latestRoutePlanning.reset();
                }
            }
            if (!connection.Send(next)) { connection.Disconnect(); return; }
        }
    }

    static constexpr std::size_t kMaximumQueuedEvents = 256;
    PipeConnection& connection;
    std::mutex mutex;
    std::condition_variable wake;
    std::optional<json> latestStatus;
    std::optional<json> latestRoutePlanning;
    std::deque<json> events;
    std::jthread writer;
};

// The optional recorder belongs to the live session. It has a separate pipe:
// it can receive telemetry but cannot issue any command to the game or UI.
class SessionRecorder {
    struct Capture {
        wil::unique_handle child;
        PipeConnection pipe;
        PipeEventDispatcher events;
        std::atomic_bool finished{false};
        std::jthread reader;
        std::jthread heartbeat;
        explicit Capture(HANDLE process, HANDLE stream) : child(process), pipe(stream), events(pipe) {}
        ~Capture() {
            if (heartbeat.joinable()) { heartbeat.request_stop(); heartbeat.join(); }
            events.Stop();
            pipe.Disconnect();
            if (reader.joinable()) reader.join();
        }
    };
    std::mutex mutex;
    std::shared_ptr<Capture> current;
    json latest;
    uint64_t revision = 0;
    std::atomic<DWORD> ui{0}, services{0};

    void Update(json value) {
        std::scoped_lock lock(mutex);
        latest = std::move(value);
        ++revision;
    }
    std::shared_ptr<Capture> Active() {
        std::scoped_lock lock(mutex);
        return current && !current->finished ? current : nullptr;
    }
    json Target(DWORD pid) {
        const auto state = RuntimeStatus::Snapshot();
        // RuntimeStatus retains the last observation while exploration is stopped.
        const bool live = state.coreState == "running" || state.coreState == "recovering";
        return {{"type", "target"}, {"ui", pid}, {"services", services.load()},
            {"scene", live ? state.gameState : "unknown"}, {"localization", live ? state.localization : "waiting"}};
    }
public:
    void SetShell(DWORD pid) { ui = pid; }
    void SetServices(DWORD pid) { services = pid; }
    void Log(const StructuredLogEvent& event) {
        if (auto capture = Active()) capture->events.PublishEvent(LogEvent(event));
    }
    void Publish(PipeEventDispatcher& shell, uint64_t& seen) {
        std::scoped_lock lock(mutex);
        if (seen == revision) return;
        seen = revision;
        shell.PublishEvent(latest);
    }
    bool Control(const std::string& action) {
        auto capture = Active();
        if (!capture || (action != "stop" && action != "mark")) return false;
        capture->events.PublishEvent({{"type", action}});
        return true;
    }
    bool StartCapture(int seconds, bool cloud) {
        if (Active() || seconds < 0 || seconds > 86400) return false;
        Finish();
        GUID guid{};
        wchar_t id[40]{};
        if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, 40)) return false;
        const auto owner = std::to_wstring(GetCurrentProcessId());
        BackgroundSession::Listener listener(L"IMao.Recorder." + owner + L"." + id);
        const auto root = ResourceSnapshotContext::ExecutableDirectory();
        const auto exe = (root / L"IMao-GameServices.exe").wstring();
        auto args = L"\"" + exe + L"\" --session-recorder " + owner + L" " + id;
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION info{};
        if (!listener.Begin() || !CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, root.c_str(), &si, &info)) return false;
        CloseHandle(info.hThread);
        wil::unique_handle child(info.hProcess);
        const HANDLE wait[] = {listener.Ready(), child.get()};
        if (WaitForMultipleObjects(2, wait, FALSE, 5000) != WAIT_OBJECT_0) return false;
        const auto stream = listener.Accept(info.dwProcessId);
        if (stream == INVALID_HANDLE_VALUE) return false;
        auto next = std::make_shared<Capture>(child.release(), stream);
        auto initial = Target(ui.load());
        initial["seconds"] = seconds;
        initial["cloud"] = cloud;
        if (!next->pipe.Send(initial)) return false;
        Update({{"version", 1}, {"type", "recorder"}, {"active", true}, {"seconds", seconds}});
        auto* data = next.get();
        data->reader = std::jthread([this, data] {
            std::string line;
            try {
                while (data->pipe.ReadLine(line)) {
                    auto message = json::parse(line);
                    if (message.value("type", "") != "recorder" || message.value("version", 0) != 1) break;
                    const bool done = !message.at("active").get<bool>();
                    Update(std::move(message));
                    if (done) { data->finished = true; return; }
                }
            } catch (const std::exception&) {}
            Update({{"version", 1}, {"type", "recorder"}, {"active", false}, {"error", DisplayLanguage::Choose("采集进程异常断开，请检查本地报告", "Recorder disconnected. Check the local report.")}});
            data->finished = true;
        });
        next->heartbeat = std::jthread([this, data](std::stop_token stop) {
            while (!stop.stop_requested() && !data->finished) {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                data->events.PublishStatus(Target(ui.load()));
            }
        });
        std::scoped_lock lock(mutex);
        current = std::move(next);
        return true;
    }
    void Finish() {
        std::shared_ptr<Capture> old;
        {
            std::scoped_lock lock(mutex);
            old.swap(current);
        }
        if (!old) return;
        if (!old->finished) old->events.PublishEvent({{"type", "stop"}});
        if (WaitForSingleObject(old->child.get(), 10000) != WAIT_OBJECT_0)
            StructuredLogger::Record("warning", "host", "recorder-shutdown-timeout");
    }
    ~SessionRecorder() { Finish(); }
};

void SendAck(PipeEventDispatcher& events, const json& command, bool accepted, std::string message,
    const json& data = json::object()) {
    events.PublishEvent({
        { "version", kProtocolVersion }, { "type", "ack" },
        { "requestId", command.value("requestId", "") }, { "accepted", accepted }, { "message", std::move(message) },
        { "data", data }
    });
}

struct GamepadContextRead {
    GamepadContextSnapshot::View view;
    json data;
};

GamepadContextRead ReadGamepadContext() {
    auto& snapshots = GamepadContextSnapshot::Shared();
    const auto profile = DrawItemBase::MarkerProfile();
    auto view = snapshots.Read(profile);
    const auto window = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(view.gameHwnd));
    DWORD processId = 0;
    const bool live = view.running && RuntimeStatus::Snapshot().coreState == "running" && window &&
        IsWindow(window) && IsWindowVisible(window) && !IsIconic(window) &&
        GetWindowThreadProcessId(window, &processId) && view.gameProcessId != 0 && processId == view.gameProcessId;
    if (!live) { snapshots.Invalidate(view.session); view = snapshots.Read(profile); }
    const bool available = live && view.observable;
    const bool bigMap = available && view.bigMap;
    const bool nearby = bigMap && view.nearbyAvailable;
    const std::string message = !live ? DisplayLanguage::Choose("核心或游戏窗口尚未就绪", "Core or game not ready") : !available ? DisplayLanguage::Choose("当前游戏画面不可确认，请返回游戏大地图", "Game screen uncertain. Return to the world map.") :
        !bigMap ? DisplayLanguage::Choose("请先打开游戏大地图", "Open the world map first") : !nearby ? DisplayLanguage::Choose("缺少开图前的新鲜玩家定位，可使用当前路线目标", "No recent position. Try the current route target.") :
        view.candidates.empty() ? DisplayLanguage::Choose("当前筛选范围内没有附近未完成点位", "No nearby unfinished markers match the filters") : DisplayLanguage::Choose("已保留开图前的附近点位", "Kept nearby markers from before opening the map");
    json data = {{"available", available}, {"gameHwnd", static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(window))},
        {"gameFocused", live && GetForegroundWindow() == window}, {"bigMap", bigMap},
        {"gameplay", available && view.gameplay},
        {"contextGeneration", view.generation}, {"profileId", view.profileId}, {"sceneName", view.sceneName},
        {"nearbyAvailable", nearby}, {"message", message}};
    return {std::move(view), std::move(data)};
}

GamepadCursorTargets::View ReadCursorTargets(const GamepadContextRead& current) {
    static std::mutex detectorMutex;
    static GamepadMapCursorCache<CapturedFrame> cursorCache;
    std::scoped_lock detectorLock(detectorMutex);
    auto& targets = GamepadCursorTargets::Shared();
    auto& geometry = GamepadCursorGeometry::Shared();
    auto read = [&](const GamepadContextRead& state) {
        const auto window = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(state.view.gameHwnd));
        RECT client{}; POINT origin{};
        const bool live = state.data.at("available").get<bool>() && window && GameCaptureTarget::Client(window, client) &&
            GameCaptureTarget::Origin(window, origin) && DrawItemBase::IsMarkerDisplayContext(window);
        return targets.Read(state.view, DrawItemBase::MarkerFilterRevision(), client, origin, live);
    };
    if (!current.data.at("bigMap").get<bool>()) { targets.Clear(DisplayLanguage::Choose("请返回游戏大地图读取圆环点位", "Return to the map to read the cursor")); return read(current); }
    for (int attempt=0;attempt<2;++attempt) {
        const auto frame = geometry.Read();
        if (!frame || !frame->capture || !frame->evidence.frameValid || !GamepadCursorTargets::FreshFrame(frame->evidence)) {
            const auto now = GamepadCursorTargets::Clock::now();
            auto age = [now](auto at) { return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - at).count()); };
            std::string reason = !frame ? "missing" : !frame->capture ? "no-capture" :
                !frame->evidence.frameValid ? "unconfirmed" : "expired";
            if (frame) {
                const auto& e = frame->evidence;
                reason += " sourceMs=" + age(e.sourceAt) + " captureMs=" + age(e.captureAt) +
                    " presentedMs=" + age(e.presentedAt) + " filterChanged=" +
                    std::to_string(e.binding.filterRevision != DrawItemBase::MarkerFilterRevision());
            }
            StructuredLogger::Record("info", "gamepad", "map-cursor-unavailable", reason);
            targets.Clear(DisplayLanguage::Choose("地图显示帧已过期或定位尚未确认", "Map frame expired or position unconfirmed")); return read(ReadGamepadContext());
        }
        const auto detection = cursorCache.Read(frame->capture);
        const auto latest = geometry.Read();
        if (!latest || !GamepadCursorGeometry::SamePaint(*frame,*latest) ||
            !GamepadCursorTargets::FreshFrame(frame->evidence) || !GamepadCursorTargets::FreshFrame(latest->evidence)) continue;
        auto publication = frame->evidence;
        publication.cursorVisible = detection.visible;
        publication.candidates = GamepadCursorGeometry::Collect(*frame,
            {detection.visible,{detection.center.x,detection.center.y},detection.radius});
        // Do not bind old circle pixels to the latest frame or renew their age.
        targets.Publish(std::move(publication));
        const auto after = geometry.Read();
        if (!after || !GamepadCursorGeometry::SamePaint(*frame,*after)) continue;
        return read(ReadGamepadContext());
    }
    targets.Clear(DisplayLanguage::Choose("地图视图正在变化，请停稳后重新读取圆环点位", "Wait for the map to settle before reading the cursor again"));
    return read(ReadGamepadContext());
}

json CursorSelection(const GamepadCursorTargets::View& view, const GamepadCursorTargets::Candidate& candidate) {
    const auto& item = candidate.item;
    return {{"type", "markerSelected"}, {"profileId", view.binding.context.profileId},
        {"sceneName", view.binding.context.sceneName}, {"nameId", item.nameId}, {"pointId", item.itemId}, {"stopKind", item.layer.stopKind == StopKind::Free ? "free" : "catalog"}, {"routeId", item.freeRouteId}, {"freeCategory", AutoRoute::CategoryId(item.freeCategory)}, {"freeIcon", AutoRoute::IconId(item.freeIcon)}, {"localName", AutoRoute::FreePointName(item)},
        {"stateId", item.layer.stateId}, {"countryId", item.layer.countryId}, {"floorId", item.layer.floorId},
        {"level", item.layer.level}, {"completed", DrawItemBase::IsPointCompleted(view.binding.context.sceneName,item)},
        {"screenX", static_cast<int>(std::lround(view.binding.origin.x + candidate.position.x))},
        {"screenY", static_cast<int>(std::lround(view.binding.origin.y + candidate.position.y))}};
}

json ResolveGamepadCursorCandidate(const json& command, bool localWindow = false) {
    const auto profile = command.at("profileId").get<std::string>();
    const auto scene = command.at("sceneName").get<std::string>();
    const auto point = command.at("pointId").get<std::string>();
    const auto generation = MarkerGuideProtocol::Integer(command.at("contextGeneration"), false);
    const auto revision = MarkerGuideProtocol::Integer(command.at("cursorRevision"), false);
    const auto state = MarkerGuideProtocol::Integer(command.at("stateId"), false);
    const auto assistant = MarkerGuideProtocol::Integer(command.at("assistantHwnd"), false);
    const auto assistantGeneration = MarkerGuideProtocol::Integer(command.at("assistantGeneration"), false);
    if (state > INT_MAX) throw std::invalid_argument(DisplayLanguage::Choose("圆环点位 stateId 超出范围", "Cursor state ID out of range"));
    auto validAssistant = [&] {
        const auto registered = DrawItemBase::FocusedGuideWindow();
        const auto window = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(assistant));
        DWORD owner = 0;
        return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(window)) == assistant &&
            registered.value("hwnd", std::uint64_t{}) == assistant &&
            registered.value("assistantGeneration", std::uint64_t{}) == assistantGeneration &&
            GetWindowThreadProcessId(window, &owner) && owner != 0 &&
            owner == (localWindow ? GetCurrentProcessId() : controllerProcessId);
    };
    if (!validAssistant()) throw std::invalid_argument(DisplayLanguage::Choose("手柄助手窗口或焦点已变化，请重新选择点位", "Assistant window or focus changed. Select again."));
    const auto current = ReadGamepadContext();
    auto snapshot = ReadCursorTargets(current);
    auto candidate = GamepadCursorTargets::Resolve(snapshot, revision, profile, generation, scene, static_cast<int>(state), point, command.value("routeId",std::string{}),
        command.value("stopKind",std::string{})=="free"?StopKind::Free:StopKind::Catalog);
    if (!candidate) throw std::invalid_argument(DisplayLanguage::Choose("圆环下点位或地图视图已变化，请返回大地图重新读取", "Map or cursor markers changed. Read them again."));
    // A late response cannot switch to another item or another assistant window.
    snapshot = ReadCursorTargets(ReadGamepadContext());
    candidate = GamepadCursorTargets::Resolve(snapshot, revision, profile, generation, scene, static_cast<int>(state), point, command.value("routeId",std::string{}),
        command.value("stopKind",std::string{})=="free"?StopKind::Free:StopKind::Catalog);
    if (!candidate || !validAssistant())
        throw std::invalid_argument(DisplayLanguage::Choose("读取点位期间画面或助手窗口已变化，操作已取消", "Scene or assistant changed. Action canceled."));
    return {{"accepted", true}, {"data", {{"selection", CursorSelection(snapshot, *candidate)},
        {"cursorRevision", revision}, {"assistantHwnd", assistant}, {"assistantGeneration", assistantGeneration}}}};
}

json GamepadTargets(const json& command) {
    const auto generation = MarkerGuideProtocol::Integer(command.at("contextGeneration"), false);
    const auto profile = command.at("profileId").get<std::string>();
    const auto current = ReadGamepadContext();
    if (!current.data.at("bigMap").get<bool>() || generation != current.view.generation || profile != current.view.profileId)
        throw std::invalid_argument(DisplayLanguage::Choose("大地图上下文已变化，请返回游戏大地图后重新打开手柄助手", "Map context changed. Return to the map and reopen the controller assistant."));
    json data = {{"contextGeneration", generation}, {"profileId", profile}, {"sceneName", current.view.sceneName},
        {"nearbyAvailable", current.view.nearbyAvailable}, {"message", current.data.at("message")},
        {"candidates", json::array()}, {"routeTarget", nullptr}, {"routeId", ""}};
    POINT cursor{}; GetCursorPos(&cursor);
    if (current.view.nearbyAvailable) {
        for (const auto& candidate : current.view.candidates) {
            const auto& item = candidate.item;
            if (DrawItemBase::IsPointCompleted(current.view.sceneName, item)) continue;
            data["candidates"].push_back({{"type", "markerSelected"}, {"profileId", profile},
                {"sceneName", current.view.sceneName}, {"nameId", item.nameId}, {"pointId", item.itemId}, {"stopKind", item.layer.stopKind == StopKind::Free ? "free" : "catalog"}, {"routeId", item.freeRouteId}, {"freeCategory", AutoRoute::CategoryId(item.freeCategory)}, {"freeIcon", AutoRoute::IconId(item.freeIcon)}, {"localName", AutoRoute::FreePointName(item)},
                {"stateId", item.layer.stateId}, {"countryId", item.layer.countryId},
                {"floorId", item.layer.floorId}, {"level", item.layer.level}, {"completed", false},
                {"screenX", cursor.x}, {"screenY", cursor.y}, {"distance", candidate.distance}});
        }
    }
    const auto route = RoutePlanningService::GuideTarget({{"profileId", profile}, {"screenX", cursor.x}, {"screenY", cursor.y}});
    if (route.value("accepted", false)) {
        data["routeTarget"] = route.at("data").value("selection", json(nullptr));
        data["routeId"] = route.at("data").value("routeId", std::string{});
    }
    const auto after = ReadGamepadContext();
    if (!after.data.at("bigMap").get<bool>() || after.view.generation != generation || after.view.profileId != profile)
        throw std::invalid_argument(DisplayLanguage::Choose("读取点位期间大地图上下文已变化，请重新打开手柄助手", "Map changed during lookup. Reopen the controller assistant."));
    const auto cursorTargets = ReadCursorTargets(after);
    data["cursorAvailable"] = cursorTargets.available;
    data["cursorMessage"] = cursorTargets.message;
    data["cursorRevision"] = cursorTargets.revision;
    data["cursorCandidates"] = json::array();
    if (cursorTargets.available) for (const auto& candidate : cursorTargets.candidates)
        data["cursorCandidates"].push_back(CursorSelection(cursorTargets, candidate));
    return {{"accepted", true}, {"data", std::move(data)}};
}

bool ApplyConfigure(const json& command) {
    // Validate the complete command before applying any field.
    auto integer = [&](const char* key, int minimum, int maximum) -> std::optional<int> {
        if (!command.contains(key)) return std::nullopt;
        if (!command.at(key).is_number_integer()) throw std::invalid_argument(std::string(key) + DisplayLanguage::Choose(" 必须是整数", " must be an integer"));
        const auto value = command.at(key).get<int64_t>();
        if (value < minimum || value > maximum) throw std::invalid_argument(std::string(key) + DisplayLanguage::Choose(" 超出允许范围", " out of range"));
        return static_cast<int>(value);
    };
    auto boolean = [&](const char* key) -> std::optional<bool> {
        return command.contains(key) ? std::optional<bool>(command.at(key).get<bool>()) : std::nullopt;
    };
    const auto capture = integer("captureWay", 0, 1);
    const auto present = integer("overlayPresentMode", 0, 1);
    const auto profile = integer("performanceProfile", 0, 2);
    const auto captureMaxFps = integer("captureMaxFps", 5, 60);
    const auto ocrCycle = integer("ocrUpdateCycle", 50, 1000);
    const auto mapCycle = integer("mapUpdateCycle", 16, 1000);
    const auto miniCycle = integer("minMapUpdateCycle", 16, 1000);
    const auto map = boolean("mapEnabled");
    const auto mini = boolean("minMapEnabled");
    const auto saved = boolean("savedPointsEnabled");
    const auto bar = boolean("statusBarEnabled");
    const auto mapBar = boolean("mapStatusBarEnabled");
    const auto ball = boolean("statusBallEnabled");
    const auto directionMode = integer("directionMode", 0, static_cast<int>(DirectionHud::Mode::Hybrid));
    const auto autoReplan = boolean("autoReplanEnabled");
    const auto gapFill = boolean("gapFillModeEnabled");
    const auto completionRange = integer("completionRangePixels", NearbySelection::MinimumRangePixels, NearbySelection::MaximumRangePixels);
    const auto guideRange = integer("guideRangePixels", NearbySelection::MinimumRangePixels, NearbySelection::MaximumRangePixels);
    const auto farmRange = integer("farmRangePixels", FarmMode::MinimumRangePixels, FarmMode::MaximumRangePixels);
    const auto markerOverlap = integer("markerMergeOverlapPercent", 1, 100);
    const auto minimapStatusScale = integer("minimapStatusScalePercent", 50, 200);
    const auto mapStatusScale = integer("mapStatusScalePercent", 50, 200);
    const auto toolsScale = integer("toolsScalePercent", 50, 200);
    const auto guideScale = integer("guideScalePercent", 50, 200);
    const auto hintScale = integer("hintScalePercent", 50, 200);
    const auto mapMarkerScale = integer("mapMarkerScalePercent", 50, 200);
    const auto minimapMarkerScale = integer("minimapMarkerScalePercent", 50, 200);
    const auto handPaletteScale = integer("handPaletteScalePercent", 50, 200);
    const auto handNodeScale = integer("handNodeScalePercent", 50, 200);
    const auto statusBallScale = integer("statusBallScalePercent", 50, 200);
    const auto hotkeys = RuntimeHotkeys::ValidateConfiguration(command);
    if (capture) SetCaptureWay(*capture);
    if (present) SetOverlayPresentMode(*present);
    if (profile) SetPerformanceProfile(*profile);
    if (captureMaxFps) SetCaptureMaxFps(*captureMaxFps);
    if (ocrCycle) SetOcrUpdateCycle(*ocrCycle);
    if (mapCycle) SetMapDataUpdateCycle(*mapCycle);
    if (miniCycle) SetMinMapDataUpdateCycle(*miniCycle);
    if (map) EnabledMapShowItem(*map);
    if (mini) EnabledMinMapShowItem(*mini);
    if (saved) SetVisibleSavedPoints(*saved);
    if (bar) RuntimeStatus::SetStatusBarEnabled(*bar);
    if (mapBar) RuntimeStatus::SetMapStatusBarEnabled(*mapBar);
    if (ball) RuntimeStatus::SetStatusBallEnabled(*ball);
    if (directionMode) DirectionHud::SetMode(static_cast<DirectionHud::Mode>(*directionMode));
    if (autoReplan) RoutePlanningService::SetAutoReplanEnabled(*autoReplan);
    if (gapFill) { RoutePlanningService::SetGapFillModeEnabled(*gapFill); DrawItemBase::ClearMarkerCandidates(true); }
    if (completionRange || guideRange)
        NearbySelection::Ranges::Apply(completionRange.value_or(NearbySelection::Ranges::Completion()),
            guideRange.value_or(NearbySelection::Ranges::Guide()));
    if (farmRange) FarmMode::Range::Apply(*farmRange);
    if (markerOverlap) MarkerLayoutSettings::Apply(*markerOverlap);
    if (minimapStatusScale) OverlayUiScale::Apply(OverlayUiScale::Part::MinimapStatus, *minimapStatusScale);
    if (mapStatusScale) OverlayUiScale::Apply(OverlayUiScale::Part::MapStatus, *mapStatusScale);
    if (toolsScale) OverlayUiScale::Apply(OverlayUiScale::Part::Tools, *toolsScale);
    if (guideScale) OverlayUiScale::Apply(OverlayUiScale::Part::Guide, *guideScale);
    if (hintScale) OverlayUiScale::Apply(OverlayUiScale::Part::Hint, *hintScale);
    if (mapMarkerScale) OverlayUiScale::Apply(OverlayUiScale::Part::MapMarker, *mapMarkerScale);
    if (minimapMarkerScale) OverlayUiScale::Apply(OverlayUiScale::Part::MinimapMarker, *minimapMarkerScale);
    if (handPaletteScale) OverlayUiScale::Apply(OverlayUiScale::Part::HandPalette, *handPaletteScale);
    if (handNodeScale) OverlayUiScale::Apply(OverlayUiScale::Part::HandNode, *handNodeScale);
    if (statusBallScale) OverlayUiScale::Apply(OverlayUiScale::Part::StatusBall, *statusBallScale);
    RuntimeHotkeys::Apply(hotkeys);
    return true;
}

// 全天候常驻 NativeGuide 宿主：在独立 Win32 UI 线程运行，桌面模式与轻量后台共用同一个实例，
// 切换模式时已打开的攻略、放大图或候选窗无缝保持，不闪退、不重建。
class AlwaysOnGuideHost {
    mutable std::mutex hostMutex;
    std::shared_ptr<guide::NativeGuide> native;
    std::atomic<HWND> ownerHwnd{nullptr};
    std::atomic<bool> stopFlag{false};
    std::atomic<bool> stopped{false};
    wil::unique_handle readyEvent{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::thread worker;

    static LRESULT CALLBACK OwnerProc(HWND h, UINT m, WPARAM w, LPARAM l) {
        return DefWindowProcW(h, m, w, l);
    }
public:
    AlwaysOnGuideHost(std::function<void(const json&)> fallback,
                      std::function<json()> context,
                      std::function<json(const json&)> targets) {
        if (!readyEvent) {
            StructuredLogger::Record("error", "host", "guide-host-event-failed", std::to_string(GetLastError()));
            return;
        }
        worker = std::thread([this, f = std::move(fallback), c = std::move(context), t = std::move(targets)]() mutable {
            WNDCLASSW wc{};
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"IMao.CoreHost.GuideOwner";
            wc.lpfnWndProc = OwnerProc;
            RegisterClassW(&wc);
            HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP,
                0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
            std::shared_ptr<guide::NativeGuide> localNative;
            if (owner && !stopFlag.load(std::memory_order_acquire)) {
                localNative = std::make_shared<guide::NativeGuide>(owner, std::move(f), std::move(c), std::move(t));
                {
                    std::scoped_lock lock(hostMutex);
                    native = localNative;
                }
                ownerHwnd.store(owner, std::memory_order_release);
            } else if (owner) {
                DestroyWindow(owner);
                owner = nullptr;
            }
            SetEvent(readyEvent.get());
            if (!owner) return;

            while (!stopFlag.load(std::memory_order_acquire)) {
                MsgWaitForMultipleObjectsEx(0, nullptr, 30, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                MSG msg{};
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    if (msg.message == WM_QUIT) { stopFlag.store(true, std::memory_order_release); break; }
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                if (stopFlag.load(std::memory_order_acquire)) break;
                localNative->Pump();
            }
            // 必须在创建窗口的同一 UI 线程内先摘除共享引用再销毁 NativeGuide 与隐藏宿主窗口。
            {
                std::scoped_lock lock(hostMutex);
                native.reset();
            }
            localNative.reset();
            ownerHwnd.store(nullptr, std::memory_order_release);
            DestroyWindow(owner);
        });
        const DWORD waited = WaitForSingleObject(readyEvent.get(), 5000);
        if (waited != WAIT_OBJECT_0 || !Guide()) {
            StructuredLogger::Record("error", "host", "guide-host-init-failed", std::to_string(waited));
            Stop();
        }
    }
    ~AlwaysOnGuideHost() { Stop(); }
    // 幂等停止：在释放核心点位与路线存储前，先停止 UI 线程并安全销毁所有攻略浮窗。
    void Stop() {
        if (stopped.exchange(true, std::memory_order_acq_rel)) return;
        stopFlag.store(true, std::memory_order_release);
        if (HWND h = ownerHwnd.load(std::memory_order_acquire)) PostMessageW(h, WM_QUIT, 0, 0);
        if (worker.joinable()) worker.join();
    }
    std::shared_ptr<guide::NativeGuide> Guide() const {
        std::scoped_lock lock(hostMutex);
        return native;
    }
    bool Enqueue(const json& event) const {
        auto g = Guide();
        return g && g->Enqueue(event);
    }
    void CancelPendingSkip() const {
        if (auto g = Guide()) g->CancelPendingSkip();
    }
    void AppendPadContext(json& data) const {
        if (auto g = Guide()) g->AppendPadContext(data);
    }
    void SetFallback(std::function<void(const json&)> cb) const {
        if (auto g = Guide()) g->SetFallback(std::move(cb));
    }
};

bool HandleCommand(PipeEventDispatcher& events, const json& command, bool& shouldExit, DWORD toolsOwner = controllerProcessId,
                   AlwaysOnGuideHost* guideHost = nullptr, const std::function<void()>& shutdownHost = {}) {
    if (command.value("version", 0) != kProtocolVersion) {
        SendAck(events, command, false, DisplayLanguage::Choose("不支持的协议版本", "Unsupported protocol version"));
        return true;
    }
    const std::string type = command.value("type", "");
    try {
        if (type == "hello") {
            SendAck(events, command, true, DisplayLanguage::Choose("CoreHost 已连接", "CoreHost connected"), {
                {"resourceSnapshotId", ResourceSnapshotContext::Id()},
                {"resourcesReady", RuntimeFeatureRepository::Instance().IsReady()}});
            events.PublishStatus(StatusEvent());
            return true;
        }
        if (type == "routePlanning") {
            const auto result = RoutePlanningService::Command(command);
            SendAck(events, command, result.value("accepted", false), result.value("message", ""),
                result.value("data", json::object()));
            return true;
        }
        if (type.starts_with("marker")) {
            try {
                json result;
                if (type == "markerCaptureWindowPreview") {
                    result={{"accepted",true},{"data",BrowserCapture::Preview(command.at("captureTarget"), PreferGraphicsCapture())}};
                } else if (type == "markerSetGuideWindow") {
                    auto registration = MarkerGuideProtocol::Registration(command, DrawItemBase::MarkerProfile());
                    if (command.contains("assistantGeneration"))
                        registration["assistantGeneration"] = MarkerGuideProtocol::Integer(command.at("assistantGeneration"), false);
                    const auto value = registration.at("hwnd").get<uint64_t>();
                    const auto window = reinterpret_cast<HWND>(static_cast<uintptr_t>(value));
                    if (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window)) != value)
                        throw std::invalid_argument(DisplayLanguage::Choose("攻略窗口句柄超出范围", "Guide window handle out of range"));
                    DWORD owner = 0;
                    if (window && (!IsWindow(window) || !GetWindowThreadProcessId(window, &owner) ||
                        owner != controllerProcessId || controllerProcessId == 0))
                        throw std::invalid_argument(DisplayLanguage::Choose("攻略窗口不属于当前控制界面", "Guide belongs to another session"));
                    DrawItemBase::SetGuideWindow(window, registration);
                    result = {{"accepted", true}, {"data", json::object()}};
                } else if (type == "markerGamepadWorldAction") {
                    const auto current = ReadGamepadContext();
                    const auto action = GamepadWorldActions::ParseAction(command.at("action").get<std::string>());
                    if (!action) throw std::invalid_argument(DisplayLanguage::Choose("未知的大世界手柄操作", "Unknown exploration action"));
                    GamepadWorldActions::Request request{*action, command.at("profileId").get<std::string>(),
                        MarkerGuideProtocol::Integer(command.at("contextGeneration"), false),
                        MarkerGuideProtocol::Integer(command.at("gameHwnd"), false)};
                    // 玩家可能正聚焦在我们自己的攻略窗口上：那时游戏不在前台，但这两条世界和弦
                    // 仍然该生效（实机要求 LB+B 在两种聚焦下都能用），见 WorldChordAllowed。
                    const bool chordAllowed = AutoRoute::WorldChordAllowed(current.data.value("gameFocused", false),
                        !DrawItemBase::FocusedGuideWindow().empty());
                    if (!GamepadWorldActions::Shared().Enqueue(request, current.view,
                        current.data.at("available").get<bool>() && chordAllowed))
                        throw std::invalid_argument(DisplayLanguage::Choose("当前大世界画面或焦点已变化，手柄操作未执行", "Game screen or focus changed. Action canceled."));
                    result = {{"accepted", true}, {"data", {{"queued", true}}}};
                } else if (type == "markerMapToolsRegister") {
                    const auto current = ReadGamepadContext();
                    const auto profile = command.at("profileId").get<std::string>();
                    const auto generation = MarkerGuideProtocol::Integer(command.at("contextGeneration"), false);
                    const auto gameValue = MarkerGuideProtocol::Integer(command.at("gameHwnd"), false);
                    const auto hostValue = MarkerGuideProtocol::Integer(command.at("hostHwnd"), false);
                    bool visible = false;
                    const auto host = MapToolsBridge::Inspect(hostValue, visible);
                    const auto gameIdentity = MapToolsBridge::Inspect(gameValue, visible);
                    if (!current.data.at("available").get<bool>() || profile != current.view.profileId ||
                        generation != current.view.generation || gameValue != current.view.gameHwnd ||
                        !host.Valid() || !toolsOwner || host.process != toolsOwner) {
                        const char* reason=!current.data.at("available").get<bool>() ? "map-unavailable" :
                            profile!=current.view.profileId ? "profile" : generation!=current.view.generation ? "generation" :
                            gameValue!=current.view.gameHwnd ? "game" : !host.Valid() ? "window" : "owner";
                        StructuredLogger::Record("info","gamepad","map-tools-register-rejected",
                            std::string(reason)+" running="+std::to_string(current.view.running)+
                            " observable="+std::to_string(current.view.observable)+
                            " state="+RuntimeStatus::Snapshot().coreState+
                            " visible="+std::to_string(IsWindowVisible(reinterpret_cast<HWND>(gameValue)))+
                            " iconic="+std::to_string(IsIconic(reinterpret_cast<HWND>(gameValue)))+
                            " gameValid="+std::to_string(gameIdentity.Valid())+
                            " matches="+std::to_string(gameIdentity.process==current.view.gameProcessId)+
                            " hostValid="+std::to_string(host.Valid()));
                        throw std::invalid_argument(DisplayLanguage::Choose("工具台窗口或当前游戏地图已变化", "Map or tools changed"));
                    }
                    RouteGamepadBridge::Shared().End(0, DisplayLanguage::Choose("已切换至地图工具台", "Map tools active"));
                    result = {{"accepted", true}, {"data", MapToolsBridge::Json(MapToolsBridge::Shared().Register(
                        current.view, host, gameIdentity, reinterpret_cast<std::uintptr_t>(GetForegroundWindow())))}};
                } else if (type == "markerMapToolsUpdate") {
                    auto& bridge = MapToolsBridge::Shared();
                    const auto before = bridge.Read(DrawItemBase::MarkerProfile());
                    const auto& bounds = command.at("bounds");
                    const auto coordinate = [&](const char* key) {
                        const auto number = bounds.at(key).get<std::int64_t>();
                        if (number < -1000000 || number > 1000000) throw std::invalid_argument(DisplayLanguage::Choose("窗口边界超出范围", "Window bounds out of range"));
                        return static_cast<LONG>(number);
                    };
                    RECT physical{coordinate("left"),coordinate("top"),coordinate("right"),coordinate("bottom")};
                    result = {{"accepted", true}, {"data", MapToolsBridge::Json(bridge.Update(
                        MarkerGuideProtocol::Integer(command.at("sessionId"), false), command.at("page").get<std::string>(),
                        command.at("canvasTool").get<std::string>(), MarkerGuideProtocol::Integer(command.at("layoutRevision"), true),
                        physical, command.at("interactive").get<bool>(), command.contains("expectedResultRevision") ?
                        MarkerGuideProtocol::Integer(command.at("expectedResultRevision"), true) : UINT64_MAX))}};
                    if (before.canvasTool != "pan" && result.at("data").value("canvasTool", "pan") == "pan") {
                        const auto route = RoutePlanningService::View();
                        if (route.enabled && route.tool != "pan" && route.profileId == DrawItemBase::MarkerProfile())
                            RoutePlanningService::Command({{"action", "tool"}, {"tool", "pan"}, {"profileId", route.profileId},
                                {"expectedSceneId", route.sceneId}, {"expectedGeneration", route.generation}, {"expectedRevision", route.revision}});
                    }
                } else if (type == "markerMapToolsInput") {
                    auto& bridge = MapToolsBridge::Shared();
                    bridge.Read(DrawItemBase::MarkerProfile());
                    MapToolsBridge::Sample sample;
                    sample.sequence = MarkerGuideProtocol::Integer(command.at("sequence"), false);
                    const auto buttons = MarkerGuideProtocol::Integer(command.at("buttons"), true);
                    sample.leftX = command.at("leftX").get<double>(); sample.leftY = command.at("leftY").get<double>();
                    if (buttons > 65535 || !std::isfinite(sample.leftX) || !std::isfinite(sample.leftY) ||
                        std::abs(sample.leftX) > 1 || std::abs(sample.leftY) > 1) throw std::invalid_argument(DisplayLanguage::Choose("手柄输入快照无效", "Invalid controller input"));
                    sample.buttons = static_cast<unsigned>(buttons); sample.connected = command.at("connected").get<bool>();
                    sample.otherInput = command.value("otherInput", false);
                    result = {{"accepted", true}, {"data", MapToolsBridge::Json(bridge.Push(
                        MarkerGuideProtocol::Integer(command.at("sessionId"), false), sample))}};
                } else if (type == "markerMapToolsUnregister") {
                    auto& bridge = MapToolsBridge::Shared();
                    bridge.Unregister(MarkerGuideProtocol::Integer(command.at("sessionId"), false));
                    result = {{"accepted", true}, {"data", MapToolsBridge::Json(bridge.Read(DrawItemBase::MarkerProfile()))}};
                } else if (type == "markerRouteGamepadBegin") {
                    const auto current = ReadGamepadContext();
                    const auto profile = command.at("profileId").get<std::string>();
                    const auto generation = MarkerGuideProtocol::Integer(command.at("contextGeneration"), false);
                    if (!current.data.at("bigMap").get<bool>() || !current.data.at("gameFocused").get<bool>() ||
                        profile != current.view.profileId || generation != current.view.generation)
                        throw std::invalid_argument(DisplayLanguage::Choose("请在当前游戏大地图中重新进入路线工具栏", "Open the route toolbar again on the current map"));
                    const auto value = MarkerGuideProtocol::Integer(command.at("hostHwnd"), false);
                    const auto host = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(value));
                    DWORD owner = 0;
                    if (!value || reinterpret_cast<std::uintptr_t>(host) != value || !IsWindow(host) ||
                        !GetWindowThreadProcessId(host, &owner) || !controllerProcessId || owner != controllerProcessId)
                        throw std::invalid_argument(DisplayLanguage::Choose("输入窗口不属于当前控制界面", "Input window belongs to another session"));
                    const int device = command.at("deviceId").get<int>();
                    if (device < 0 || device > 3) throw std::invalid_argument(DisplayLanguage::Choose("手柄编号无效", "Invalid controller ID"));
                    const auto state = RouteGamepadBridge::Shared().Prepare(value, owner, current.view.gameHwnd, profile, generation);
                    result = {{"accepted", true}, {"data", RouteGamepadBridge::Json(state)}};
                } else if (type == "markerRouteGamepadInput") {
                    const auto session = MarkerGuideProtocol::Integer(command.at("sessionId"), false);
                    RouteGamepadBridge::Sample sample;
                    sample.sequence = MarkerGuideProtocol::Integer(command.at("sequence"), false);
                    const auto buttons = MarkerGuideProtocol::Integer(command.at("buttons"), true);
                    sample.leftX = command.at("leftX").get<double>(); sample.leftY = command.at("leftY").get<double>();
                    if (buttons > 65535 || !std::isfinite(sample.leftX) || !std::isfinite(sample.leftY) ||
                        std::abs(sample.leftX) > 1 || std::abs(sample.leftY) > 1)
                        throw std::invalid_argument(DisplayLanguage::Choose("手柄输入快照无效", "Invalid controller input"));
                    sample.buttons = static_cast<unsigned>(buttons);
                    sample.connected = command.at("connected").get<bool>(); sample.otherInput = command.value("otherInput", false);
                    auto& bridge = RouteGamepadBridge::Shared();
                    const auto state = bridge.Push(session, sample, bridge.FocusedHost());
                    result = {{"accepted", true}, {"data", RouteGamepadBridge::Json(state)}};
                } else if (type == "markerRouteGamepadEnd") {
                    auto& bridge = RouteGamepadBridge::Shared();
                    bridge.End(MarkerGuideProtocol::Integer(command.at("sessionId"), false), DisplayLanguage::Choose("手柄操作已结束", "Controller action ended"));
                    result = {{"accepted", true}, {"data", RouteGamepadBridge::Json(bridge.Read())}};
                } else if (type == "markerRouteGamepadReturnStatus") {
                    const auto session = MarkerGuideProtocol::Integer(command.at("sessionId"), false);
                    const auto status = command.at("status").get<std::string>();
                    if (status != "returning" && status != "failed")
                        throw std::invalid_argument(DisplayLanguage::Choose("返回游戏显示状态无效", "Invalid return state"));
                    const bool shown = RouteGamepadBridge::Shared().SetReturnStatus(session,
                        DrawItemBase::MarkerProfile(), status == "failed");
                    result = {{"accepted", true}, {"data", {{"visible", shown}}}};
                } else if (type == "markerGetGamepadContext") {
                    auto data = ReadGamepadContext().data;
                    if (guideHost) guideHost->AppendPadContext(data);
                    result = {{"accepted", true}, {"data", std::move(data)}};
                } else if (type == "markerGetGamepadTargets") {
                    result = GamepadTargets(command);
                } else if (type == "markerResolveGamepadCursorCandidate") {
                    result = ResolveGamepadCursorCandidate(command);
                } else if (type == "markerGetGameWindowBounds") {
                    RECT bounds{};
                    json data = {{"available", false}};
                    if (TryGetGameWindowClientBounds(&bounds)) data = {{"available", true},
                        {"left", bounds.left}, {"top", bounds.top}, {"right", bounds.right}, {"bottom", bounds.bottom}};
                    if (data.value("available",false)) {
                        RECT client{};POINT origin{};
                        const auto target=GameCaptureTarget::Read();
                        if(target && GameCaptureTarget::Client(target->window,client) && GameCaptureTarget::Origin(target->window,origin))
                            data["gameViewport"]={{"left",origin.x},{"top",origin.y},{"right",origin.x+client.right},{"bottom",origin.y+client.bottom}};
                    }
                    result = {{"accepted", true}, {"data", std::move(data)}};
                } else if (type == "markerGetNearbyGuide") {
                    if (command.value("profileId", std::string{}) != DrawItemBase::MarkerProfile())
                        throw std::invalid_argument(DisplayLanguage::Choose("档案已变化，请重新打开攻略", "Profile changed. Reopen the guide."));
                    // Return a correlated result: a cancelled F8 opening must
                    // not receive a late unsolicited candidate-window event.
                    result = {{"accepted", true}, {"data", DrawItemOnMinMap::HandlePlayerNearbyAction(true, false, 0, false)}};
                } else if (type == "markerGetRouteGuide") result = RoutePlanningService::GuideTarget(command);
                else result = DrawItemBase::HandleMarkerCommand(command);
                events.PublishEvent({{"version", kProtocolVersion}, {"type", "markerResult"},
                    {"requestId", command.value("requestId", "")}, {"accepted", result.value("accepted", true)},
                    {"message", result.value("message", "")}, {"data", result.value("data", json::object())}});
            } catch (const winrt::hresult_error& exception) {
                StructuredLogger::Record("error", "ipc", "marker-winrt-error",
                    type + " hr=" + std::to_string(exception.code().value));
                events.PublishEvent({{"version", kProtocolVersion}, {"type", "markerResult"},
                    {"requestId", command.value("requestId", "")}, {"accepted", false},
                    {"message", DisplayLanguage::Choose("Windows 未能完成此操作，请重试", "Windows could not complete the action. Try again.")}, {"data", json::object()}});
            } catch (const std::exception& exception) {
                events.PublishEvent({{"version", kProtocolVersion}, {"type", "markerResult"},
                    {"requestId", command.value("requestId", "")}, {"accepted", false},
                    {"message", exception.what()}, {"data", json::object()}});
            }
            return true;
        }
        if (type == "servicePadLayout") {
            const bool valid = guideHost && command.contains("playStation") &&
                command.at("playStation").is_boolean() && guideHost->Enqueue(command);
            SendAck(events, command, valid, DisplayLanguage::Choose("手柄按键布局", "Controller layout"));
            return true;
        }
        if (type == "serviceGuide") {
            const auto current = ReadGamepadContext().data;
            const bool valid = guideHost && current.at("profileId") == command.at("profileId") &&
                current.at("gameHwnd") == command.at("gameHwnd") && guideHost->Enqueue(command);
            SendAck(events, command, valid, valid ? DisplayLanguage::Choose("攻略输入", "Guide input") : DisplayLanguage::Choose("攻略窗口已变化", "Guide changed"));
            return true;
        }
        if (type == "serviceOpen") {
            const auto action = command.value("action", "");
            const auto current = ReadGamepadContext().data;
            const bool valid = guideHost && action == "OpenAssistant" &&
                current.value("bigMap", false) && current.value("gameFocused", false) &&
                current.at("contextGeneration") == command.at("contextGeneration") &&
                current.at("profileId") == command.at("profileId") && current.at("gameHwnd") == command.at("gameHwnd") &&
                guideHost->Enqueue(command);
            SendAck(events, command, valid, valid ? DisplayLanguage::Choose("已请求点位助手", "Assistant requested") : DisplayLanguage::Choose("地图状态已变化", "Map state changed"));
            return true;
        }
        if (type == "serviceCancelPad") {
            const bool valid = guideHost && guideHost->Enqueue(command);
            SendAck(events, command, valid, DisplayLanguage::Choose("已重置手柄攻略会话", "Gamepad guide session cleared"));
            return true;
        }
        if (type == "serviceRouteGuide") {
            const auto current = ReadGamepadContext().data;
            const bool valid = guideHost && current.value("bigMap", false) && current.value("gameFocused", false) &&
                current.at("gameHwnd") == command.at("gameHwnd") && current.at("profileId") == command.at("profileId") &&
                guideHost->Enqueue(command);
            SendAck(events, command, valid, valid ? DisplayLanguage::Choose("已请求攻略", "Guide requested") : DisplayLanguage::Choose("当前地图已变化", "Map changed"));
            return true;
        }
        if (type == "configure") {
            ApplyConfigure(command);
            SendAck(events, command, true, DisplayLanguage::Choose("配置已应用", "Settings applied"));
            return true;
        }
        if (type == "setItems") {
            const auto before = DrawItemBase::MarkerFilterRevision();
            if (command.contains("add")) {
                for (const auto& value : command.at("add")) AddItem(value.get<std::string>().c_str());
            }
            if (command.contains("remove")) {
                for (const auto& value : command.at("remove")) ClearItem(value.get<std::string>().c_str());
            }
            if (before != DrawItemBase::MarkerFilterRevision())
                MapToolsBridge::Shared().InvalidateCanvas(DisplayLanguage::Choose("筛选已变化，本次圈选已取消", "Filters changed. Selection canceled."));
            SendAck(events, command, true, DisplayLanguage::Choose("筛选项已更新", "Filters updated"));
            return true;
        }
        if (type == "start") {
            const bool accepted = (command.contains("captureTarget")
                ? StartWithCaptureTarget(BrowserCapture::Parse(command.at("captureTarget"))) : Start()) != 0;
            if (!accepted) RuntimeStatus::SetCoreState("waitingForGame", DisplayLanguage::Choose("未找到可用的游戏窗口", "No game window available"));
            // What the host costs with no game attached: the floor under every measurement that follows.
            Diagnostics::RecordMemory(accepted ? "start-accepted" : "start-no-game-window");
            SendAck(events, command, accepted, accepted ? DisplayLanguage::Choose("正在启动游戏叠加层", "Starting overlay") : DisplayLanguage::Choose("未找到可用的游戏窗口", "No game window available"));
            return true;
        }
        if (type == "stop") {
            Stop();
            SendAck(events, command, true, DisplayLanguage::Choose("已请求停止核心", "Core stop requested"));
            return true;
        }
        if (type == "setDiagnosticsCapture") {
            const bool enabled = command.value("enabled", false);
            const bool accepted = Diagnostics::SetCaptureEnabled(enabled);
            SendAck(events, command, accepted, accepted
                ? (enabled ? DisplayLanguage::Choose("短时完整采集已开始，最多3分钟", "Full recording started for up to 3 minutes") : DisplayLanguage::Choose("正在完成采集文件写入", "Finishing recording"))
                : ReproCapture::Status().value("error", std::string(DisplayLanguage::Choose("无法开始采集", "Could not start recording"))));
            return true;
        }
        if (type == "setOverlayHidden") {
            // Diagnostic: hide the overlay window without stopping the capture, tracking or drawing
            // behind it, so a frame-rate comparison can attribute the cost to the window itself.
            const bool enabled = command.value("enabled", false);
            SetKeepOverlayHidden(enabled);
            StructuredLogger::Record("info", "core", "overlay-window-diagnostic",
                std::string("keepHidden=") + (enabled ? "1" : "0"));
            SendAck(events, command, true, enabled
                ? DisplayLanguage::Choose("已隐藏叠加层窗口（采集与定位仍在运行）", "Overlay hidden. Capture and tracking continue.")
                : DisplayLanguage::Choose("已恢复叠加层窗口", "Overlay restored"));
            return true;
        }
        if (type == "setHoldOverlayPresent") {
            // Diagnostic: keep presenting the same surface for about three seconds at a time while the
            // window stays visible, so the cost of the composition's presence can be told apart from
            // the cost of presenting into it. Markers are never held.
            const bool enabled = command.value("enabled", false);
            SetHoldOverlayPresent(enabled);
            StructuredLogger::Record("info", "core", "overlay-present-diagnostic",
                std::string("holdPresent=") + (enabled ? "1" : "0"));
            SendAck(events, command, true, enabled
                ? DisplayLanguage::Choose("已暂停叠加层画面更新（窗口仍然显示）", "Overlay paused. Window remains visible.")
                : DisplayLanguage::Choose("已恢复叠加层画面更新", "Overlay resumed"));
            return true;
        }
        if (type == "setIsolationSwitches") {
            // Diagnostic: switch off whole pieces of the per-frame work so each one's cost can be
            // measured against a baseline instead of inferred from an aggregate.
            const int mask = static_cast<int>(command.value("mask", 0));
            const int applied = Isolation::Set(mask);
            StructuredLogger::Record("info", "core", "isolation-switches",
                "mask=" + std::to_string(applied) + " mode=" + Isolation::DescribeAscii(applied));
            SendAck(events, command, true, std::string(DisplayLanguage::Choose("隔离开关已应用：", "Isolation applied · ")) + Isolation::Describe(applied));
            return true;
        }
        if (type == "shutdown") {
            // 统一幂等退出顺序：先停常驻攻略 UI 线程，再停采集与释放核心点位/路线存储。
            if (shutdownHost) shutdownHost();
            else {
                if (guideHost) guideHost->Stop();
                Stop();
                Shutdown();
            }
            RuntimeStatus::SetCoreState("stopped", DisplayLanguage::Choose("CoreHost 已关闭", "CoreHost stopped"));
            SendAck(events, command, true, DisplayLanguage::Choose("CoreHost 已关闭", "CoreHost stopped"));
            shouldExit = true;
            return true;
        }
        SendAck(events, command, false, DisplayLanguage::Choose("未知命令：", "Unknown command: ") + type);
    }
    catch (const std::exception& exception) {
        StructuredLogger::Record("error", "ipc", "command-failed", exception.what());
        // A rejected UI setting is not a runtime lifecycle failure.  Keep the
        // current loading/running status intact and expose the validation error
        // through the acknowledgement and diagnostics stream instead.
        SendAck(events, command, false, exception.what());
    }
    return true;
}

// Only the tray thread brings up a lazy tools service. Render/route callbacks
// hold neither the service process nor its pipe and never wait for startup.
class GameToolInbox {
    HWND tray;
    std::mutex mutex;
    std::deque<json> pending;
    bool tracking;
public:
    GameToolInbox(HWND owner,bool loan):tray(owner),tracking(loan) {}
    bool Receive(const json& event) {
        const auto type=event.value("type","");
        if (type!="markerMapToolsRequested" && type!="markerMapToolsCanvasChanged" &&
            type!="markerMapToolsDismissRequested" && type!="markerAutoReplanRequested" &&
            type!="markerGapFillRequested" && type!="routePlanningChanged") return false;
        std::scoped_lock lock(mutex);
        if (type=="routePlanningChanged") {
            const auto& data=event.at("data");
            const bool active=data.contains("active") && data.at("active").is_object() &&
                data.value("navigationStatus","")!="finished";
            // Always deliver the transition that gives the player's filter back.
            if (!tracking && !active && !MapToolsBridge::Shared().HasSession()) return true;
            tracking=active;
        }
        const bool empty=pending.empty();
        std::erase_if(pending,[&](auto& e){return e.at("type")==type;});
        pending.push_back(event);
        if (empty) PostMessageW(tray,WM_NULL,0,0);
        return true;
    }
    bool Pending() { std::scoped_lock lock(mutex); return !pending.empty(); }
    bool Idle() { std::scoped_lock lock(mutex); return !tracking && pending.empty(); }
    std::deque<json> Take() {
        std::scoped_lock lock(mutex);
        return std::exchange(pending,{});
    }
};

bool ToolRouteCommand(const json& command) {
    static constexpr std::string_view actions[]={"state","list","new","tool","generate","activate","end","addVisible",
        "undo","clear","pause","resume","skip","undoSkip","stop","replan","farm","save","delete","switch",
        "collectionAutoRotate","collectionCurrent","handEdit","handStart","handUndo","handCancel","handCommit",
        "handFinish","handDiscard","resetDaily"};
    return std::ranges::find(actions,command.value("action",""))!=std::end(actions);
}

// An optional non-XAML companion. The foreground pipe remains in charge until
// the child is authenticated and ready. Its narrow protocol never configures,
// shuts down or replaces the recognition host.
class BackgroundWorker {
    std::shared_ptr<guide::NativeGuide> native;
    BackgroundSession::Tray& tray;
    std::shared_ptr<BackgroundSession::Requests> requests;
    wil::unique_handle child, ready{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::unique_ptr<PipeConnection> pipe;
    std::unique_ptr<PipeEventDispatcher> events;
    std::atomic<bool> started{false}, stopping{false}, failed{false};
    bool pad = false, synced = false;
    std::atomic<ULONGLONG> lastActivity{0};
    DWORD workerPid=0;
    json sync;
    ULONGLONG nextContext = 0;
    std::jthread reader;

    void Listen() {
        try {
            std::string line;
            bool armed = false;
            while (pipe->ReadLine(line)) {
                const auto command = json::parse(line);
                if (command.value("version", 0) != kProtocolVersion) break;
                const auto type = command.value("type", "");
                if (!armed && type == "serviceReady") {
                    SendAck(*events, command, true, DisplayLanguage::Choose("就绪", "Ready"));
                    armed = true;
                    SetEvent(ready.get());
                    continue;
                }
                if (!armed || !started) break;
                lastActivity=GetTickCount64();
                if (stopping && type == "serviceFinished") {
                    if (!command.at("sync").is_null()) sync = command.at("sync");
                    pipe->Send({{"version", kProtocolVersion}, {"type", "ack"}, {"accepted", true},
                        {"requestId", command.at("requestId")}});
                    return;
                }
                if (pad && type == "serviceToggle") {
                    if (!stopping) tray.ToggleFromPad(command.value("canStart", false));
                    SendAck(*events, command, !stopping, DisplayLanguage::Choose("启停探索", "Toggle exploration"));
                } else if (pad && type == "servicePadLayout") {
                    const bool valid = !stopping && native && command.contains("playStation") &&
                        command.at("playStation").is_boolean() && native->Enqueue(command);
                    SendAck(*events, command, valid, DisplayLanguage::Choose("手柄按键布局", "Controller layout"));
                } else if (pad && type == "serviceCancelPad") {
                    const bool valid = !stopping && native && native->Enqueue(command);
                    SendAck(*events, command, valid, DisplayLanguage::Choose("已重置手柄攻略会话", "Gamepad guide session cleared"));
                } else if (pad && type == "serviceGuide") {
                    const auto current = ReadGamepadContext().data;
                    const bool valid = !stopping && native && current.at("profileId") == command.at("profileId") &&
                        current.at("gameHwnd") == command.at("gameHwnd") && native->Enqueue(command);
                    SendAck(*events, command, valid, valid ? DisplayLanguage::Choose("攻略输入", "Guide input") : DisplayLanguage::Choose("攻略窗口已变化", "Guide changed"));
                } else if (pad && type == "serviceOpen") {
                    const auto action = command.value("action", "");
                    const auto current = ReadGamepadContext().data;
                    bool valid = !stopping && (action == "OpenToolbar" || action == "OpenAssistant") &&
                        current.value("bigMap", false) && current.value("gameFocused", false) &&
                        current.at("contextGeneration") == command.at("contextGeneration") &&
                        current.at("profileId") == command.at("profileId") && current.at("gameHwnd") == command.at("gameHwnd");
                    if (valid && action=="OpenAssistant") valid = native && native->Enqueue(command);
                    else if (valid) Tool({{"type", "markerMapToolsRequested"}, {"action", action},
                        {"gameHwnd", current.at("gameHwnd")}, {"contextGeneration", current.at("contextGeneration")},
                        {"profileId", current.at("profileId")}});
                    SendAck(*events, command, valid, valid ? DisplayLanguage::Choose("已请求界面", "UI requested") : DisplayLanguage::Choose("地图状态已变化", "Map state changed"));
                } else if (type=="serviceToggles") {
                    const bool current=!stopping && command.value("profileId","")==DrawItemBase::MarkerProfile();
                    if (current) {
                        json values=json::object();
                        for (auto key:{"autoReplanEnabled","gapFillModeEnabled"})
                            if (command.contains(key)) values[key]=command.at(key).get<bool>();
                        ApplyConfigure(values);
                    }
                    SendAck(*events,command,current,current?DisplayLanguage::Choose("已更新", "Updated"):DisplayLanguage::Choose("记录本已切换", "Notebook changed"));
                } else if (type=="serviceRouteGuide") {
                    const auto current=ReadGamepadContext().data;
                    auto request=command;
                    if (!request.contains("gamepad")) request["gamepad"]=pad;
                    const bool valid=!stopping && native && current.value("bigMap",false) && current.value("gameFocused",false) &&
                        current.at("gameHwnd")==command.at("gameHwnd") && current.at("profileId")==command.at("profileId") &&
                        native->Enqueue(request);
                    SendAck(*events,command,valid,valid?DisplayLanguage::Choose("已请求攻略", "Guide requested"):DisplayLanguage::Choose("当前地图已变化", "Map changed"));
                } else if (type=="setItems" || type=="markerMapToolsRegister" || type=="markerMapToolsUpdate" ||
                    type=="markerMapToolsInput" || type=="markerMapToolsUnregister" || type=="routePlanning") {
                    bool unused=false;
                    if (type=="routePlanning" && (!ToolRouteCommand(command) ||
                        command.value("profileId","")!=DrawItemBase::MarkerProfile() ||
                        !MapToolsBridge::Shared().FocusedHost(reinterpret_cast<HWND>(ReadGamepadContext().view.gameHwnd),DrawItemBase::MarkerProfile())))
                        SendAck(*events,command,false,DisplayLanguage::Choose("路线或工具台状态已变化", "Route or tools changed"));
                    else HandleCommand(*events,command,unused,workerPid);
                } else if ((pad && type == "markerGamepadWorldAction") ||
                    (synced && (type == "markerPreviewSync" || type == "markerGetSnapshot" ||
                        type == "markerApplyRemote" || type == "markerInitializeSync" ||
                        type == "markerGetOutbox" || type == "markerAcknowledgeSync"))) {
                    bool unused = false;
                    HandleCommand(*events, command, unused);
                } else break;
            }
        } catch (const std::exception&) {}
        failed = true;
        if (!stopping && started) {
            StructuredLogger::Record("warning", "host", "background-service-disconnected");
            requests->Capture({{"type", "markerServiceFailure"}});
        }
    }
public:
    BackgroundWorker(BackgroundSession::Tray& owner, std::shared_ptr<BackgroundSession::Requests> queue)
        : tray(owner), requests(std::move(queue)) {}
    ~BackgroundWorker() { Stop(); }
    bool UsesPad() const { return pad; }
    bool CanRetire(ULONGLONG now) const {
        return !pad && !synced && started && !failed && !stopping &&
            now>=lastActivity.load()+8000 && !MapToolsBridge::Shared().HasSession();
    }
    bool Prepare(const json& options, SessionRecorder& recorder) {
        pad = options.at("gamepad").get<bool>();
        sync = options.at("sync");
        synced = !sync.is_null();
        if ((!pad && !synced && !options.value("tools",false)) || !ready) return false;
        GUID guid{};
        wchar_t id[40]{};
        if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, 40)) return false;
        const auto owner = std::to_wstring(GetCurrentProcessId());
        BackgroundSession::Listener listener(L"IMao.Services." + owner + L"." + id);
        const auto root = ResourceSnapshotContext::ExecutableDirectory();
        const auto exe = (root / L"IMao-GameServices.exe").wstring();
        auto args = L"\"" + exe + L"\" --background-services " + owner + L" " + id;
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION info{};
        if (!listener.Begin() || !CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, root.c_str(), &si, &info)) return false;
        CloseHandle(info.hThread);
        child.reset(info.hProcess);
        workerPid=info.dwProcessId;
        recorder.SetServices(workerPid);
        const auto until = GetTickCount64() + 5500;
        HANDLE wait[] = {listener.Ready(), child.get()};
        if (WaitForMultipleObjects(2, wait, FALSE, 5500) != WAIT_OBJECT_0) return false;
        auto handle = listener.Accept(info.dwProcessId);
        if (handle == INVALID_HANDLE_VALUE) return false;
        pipe = std::make_unique<PipeConnection>(handle);
        auto settings=options;
        auto utf8=[](const auto& root){ const auto u=root.u8string();return std::string(u.begin(),u.end()); };
        settings["mapDataRoot"]=utf8(ResourceSnapshotContext::MapDataRoot());
        settings["mapIconRoot"]=utf8(ResourceSnapshotContext::MapIconRoot());
        settings["strict"]=ResourceSnapshotContext::Strict();
        settings["profileId"]=DrawItemBase::MarkerProfile();
        if (!pipe->Send({{"version", kProtocolVersion}, {"type", "serviceSetup"}, {"options", settings}})) return false;
        events = std::make_unique<PipeEventDispatcher>(*pipe);
        reader = std::jthread([this] { Listen(); });
        wait[0] = ready.get();
        const auto now = GetTickCount64();
        return now < until && WaitForMultipleObjects(2, wait, FALSE, DWORD(until - now)) == WAIT_OBJECT_0 && !failed;
    }
    void Begin(std::shared_ptr<guide::NativeGuide> window) {
        native = std::move(window);
        lastActivity=GetTickCount64();
        started = true;
        if (failed || !pipe->Send({{"version", kProtocolVersion}, {"type", "serviceBegin"}})) {
            failed = true;
            requests->Capture({{"type", "markerServiceFailure"}});
        }
    }
    void Tool(json event) {
        if (stopping || failed || !started) return;
        lastActivity=GetTickCount64();
        auto type=event.value("type","");
        event["version"]=kProtocolVersion;
        if (type=="markerMapToolsRequested") {
            const auto current=ReadGamepadContext().data;
            if (!current.value("bigMap",false) || !current.value("gameFocused",false) ||
                current.at("gameHwnd")!=event.at("gameHwnd") || current.at("profileId")!=event.at("profileId") ||
                current.at("contextGeneration")!=event.at("contextGeneration")) {
                StructuredLogger::Record("info","gamepad","game-tools-context-expired",
                    "bigMap=" + std::string(current.value("bigMap",false)?"1":"0") +
                    " focused=" + std::string(current.value("gameFocused",false)?"1":"0") +
                    " curGen=" + std::to_string(current.value("contextGeneration",uint64_t{})) +
                    " reqGen=" + std::to_string(event.value("contextGeneration",uint64_t{})));
                return;
            }
            events->PublishEvent(StatusEvent());
            auto state=RoutePlanningService::Command({{"action","state"}});
            if (state.value("accepted",false))
                events->PublishEvent({{"version",kProtocolVersion},{"type","routePlanningChanged"},{"data",state.at("data")}});
        }
        if (type=="routePlanningChanged") events->PublishRoutePlanning(std::move(event));
        else events->PublishEvent(std::move(event));
    }
    void Input() {
        if (!pad || failed || GetTickCount64() < nextContext) return;
        auto context = ReadGamepadContext().data;
        if (native) native->AppendPadContext(context);
        nextContext = GetTickCount64() + (context.contains("nativeGuide") ? 50 : 200);
        events->PublishStatus({{"version", kProtocolVersion}, {"type", "serviceInput"},
            {"context", std::move(context)}});
    }
    void Forward(const json& value) {
        if (!synced || stopping || failed || value.value("type", "") != "markerCompletionChanged" ||
            value.value("source", "") != "local") return;
        auto event = value;
        event["version"] = kProtocolVersion;
        events->PublishEvent(std::move(event));
    }
    void Stop() {
        if (stopping.exchange(true)) return;
        if (started && !failed) pipe->Send({{"version", kProtocolVersion}, {"type", "serviceStop"}});
        if (child && started && WaitForSingleObject(child.get(), 3000) == WAIT_TIMEOUT) {
            failed = true;
            StructuredLogger::Record("warning", "host", "background-service-stop-timeout");
        }
        if (pipe) pipe->Disconnect();
        if (reader.joinable()) reader.join();
        if (events) events->Stop();
        if (child && WaitForSingleObject(child.get(), 250) == WAIT_TIMEOUT) {
            // Only our own verified, disposable companion, never the game or UI.
            TerminateProcess(child.get(), 1);
            WaitForSingleObject(child.get(), 500);
        }
    }
    json Result() const {
        return {{"version", kProtocolVersion}, {"type", "serviceReturn"}, {"sync", sync}, {"failed", failed.load()}};
    }
};

std::optional<std::wstring> ParsePipeName(int argc, char** argv) {
    for (int index = 1; index + 1 < argc; ++index) {
        if (std::string(argv[index]) == "--pipe") return Utf8ToWide(argv[index + 1]);
    }
    return std::nullopt;
}

void TerminateHandler() noexcept {
    std::string details = "threadId=" + std::to_string(GetCurrentThreadId());
    try {
        if (const auto exception = std::current_exception()) {
            try {
                std::rethrow_exception(exception);
            }
            catch (const std::exception& caught) {
                details += " exception=";
                details += caught.what();
            }
            catch (...) {
                details += " exception=non-std";
            }
        }
        else {
            details += " exception=none (usually a joinable thread destructor)";
        }
        StructuredLogger::WriteCrashReport("std-terminate", details);
    }
    catch (...) {
        // A terminate handler must not itself throw; fall through to the
        // normal fast-fail after making a best effort to retain evidence.
    }
    std::abort();
}
}

#ifdef IMAO_MEMORY_PROFILE
__declspec(noinline) static void ProfileFixture(MemoryLifecycle::Recorder& recorder) {
    std::vector<unsigned char> buffer(8 * 1024 * 1024, 42);
    cv::Mat image(2048, 2048, CV_8U, cv::Scalar(5));
    constexpr size_t bytes = 64 * 1024 * 1024;
    auto* pages = static_cast<volatile unsigned char*>(
        VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!pages) throw std::runtime_error("probe VirtualAlloc");
    auto release = wil::scope_exit([&] { VirtualFree(const_cast<unsigned char*>(pages), 0, MEM_RELEASE); });
    recorder.Probe("probe-committed");
    for (size_t i = 0; i < bytes; i += 4096) pages[i] = 1;
    recorder.Probe("probe-held");
    // Two committed runs separated by reserved pages. Both should describe
    // the same 32 MiB extent without counting that extent as resident.
    constexpr size_t mib = 1024 * 1024;
    auto* arena = static_cast<unsigned char*>(VirtualAlloc(nullptr, 32 * mib, MEM_RESERVE, PAGE_READWRITE));
    if (!arena) throw std::runtime_error("probe reserve");
    auto freeArena = wil::scope_exit([&] { VirtualFree(arena, 0, MEM_RELEASE); });
    if (!VirtualAlloc(arena + mib, 8 * mib, MEM_COMMIT, PAGE_READWRITE) ||
        !VirtualAlloc(arena + 16 * mib, 12 * mib, MEM_COMMIT, PAGE_READWRITE))
        throw std::runtime_error("probe split commit");
    recorder.Probe("probe-split");
    if (buffer.back() != 42 || image.at<unsigned char>(0, 0) != 5) throw std::runtime_error("profile probe");
}
#endif

int wmain(int argc, wchar_t** wideArgv) {
    // OpenCV's pool is process-wide. Only tune it at startup, never while
    // another worker may be using it during a live display-mode change.
    if (GetEnvironmentVariableW(L"IMAO_ANCHOR_WORKER", nullptr, 0))
        cv::setNumThreads(1);
#ifdef IMAO_MEMORY_PROFILE
    if (argc == 2 && std::wstring_view(wideArgv[1]) == L"--memory-profile-probe") {
        MemoryLifecycle::Recorder probe(true);
        ProfileFixture(probe);
        probe.Probe("probe-freed");
        return 0;
    }
#endif
    std::vector<std::string> arguments;
    std::vector<char*> pointers;
    for (int index = 0; index < argc; ++index) {
        const auto count = WideCharToMultiByte(CP_UTF8, 0, wideArgv[index], -1, nullptr, 0, nullptr, nullptr);
        std::string value(static_cast<size_t>(count), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wideArgv[index], -1, value.data(), count, nullptr, nullptr);
        value.pop_back(); arguments.push_back(std::move(value));
    }
    for (auto& value : arguments) pointers.push_back(value.data());
    char** argv = pointers.data();
    try {
    // Exercise the exact shipped resource loader without requiring a game
    // window or a WinUI/IPC client. Useful after staging and in regression CI.
    if (argc == 3 && (std::string(argv[1]) == "--check-resources" || std::string(argv[1]) == "--check-resource-snapshot")) {
        StructuredLogger::SetReadOnlyMode(true);
#ifdef IMAO_MEMORY_PROFILE
        MemoryLifecycle::Recorder resourceTrace;
#endif
        std::string error;
        const bool snapshotCheck = std::string(argv[1]) == "--check-resource-snapshot";
        std::filesystem::path assetRoot = std::filesystem::absolute(Utf8ToWide(argv[2]));
        if (snapshotCheck) {
            json snapshot;
            if (!ResourceSnapshotValidation::ReadAndValidate(assetRoot, snapshot, error)) {
                std::cout << DumpJsonText(json({{"resourcesReady", false}, {"visualReady", false}, {"viewportReady", false}, {"error", error}})) << std::endl;
                return 1;
            }
            ResourceSnapshotContext::Initialize(std::move(snapshot));
            assetRoot = ResourceSnapshotContext::BaselineRoot();
        }
        auto& repository = RuntimeFeatureRepository::Instance();
        repository.BeginPreload(assetRoot);
        const auto resources = repository.AwaitReady(error);
        const bool visualReady = resources && GlobalVisualLocalizer::Initialize(resources, error);
        const bool viewportReady = visualReady && MapViewportLocalizer::Initialize(resources, error);
        std::cout << DumpJsonText(json({{"resourcesReady", resources != nullptr}, {"visualReady", visualReady},
            {"viewportReady", viewportReady}, {"resourceSnapshotId", ResourceSnapshotContext::Id()}, {"error", error}})) << std::endl;
        MapViewportLocalizer::Shutdown();
        GlobalVisualLocalizer::Shutdown();
        repository.Shutdown();
        return visualReady && viewportReady ? 0 : 1;
    }
    std::wstring snapshotName;
    for (int index = 1; index < argc; ++index) {
        if (std::string(argv[index]) != "--resource-snapshot") continue;
        if (++index >= argc) throw std::invalid_argument("--resource-snapshot requires a file path");
        json snapshot;
        std::string error;
        if (!ResourceSnapshotValidation::ReadAndValidate(ResourceSnapshotContext::Path(argv[index]), snapshot, error)) {
            std::cerr << "resource snapshot rejected: " << error << std::endl;
            return 5;
        }
        snapshotName = ResourceSnapshotContext::Path(argv[index]).filename().wstring();
        ResourceSnapshotContext::Initialize(std::move(snapshot));
    }
    const auto pipeName = ParsePipeName(argc, argv);
    if (!pipeName.has_value() || pipeName->empty()) {
        std::cerr << "IMao-CoreHost requires --pipe <name>" << std::endl;
        return 2;
    }

    StructuredLogger::Initialize();
    MemoryLifecycle::Recorder memory;
    EnablePerMonitorDpiAwareness();
    std::set_terminate(TerminateHandler);
    StructuredLogger::Record("info", "host", "corehost-started");
    RuntimeStatus::SetCoreState("starting", DisplayLanguage::Choose("正在启动核心", "Starting core"));
    // Declared before shutdownOnExit so all capture workers join first.
    std::optional<CaptureApartment> captureHost;
    try {
        captureHost.emplace(CaptureApartment::Role::Host);
    } catch (const winrt::hresult_error& e) {
        StructuredLogger::Record("warning", "host", "capture-apartment-unavailable", std::to_string(e.code().value));
    }
    Initi();

    // 统一在核心进程内常驻 C++ NativeGuide 线程，桌面连接态与轻量托盘态共享同一套浮窗。
    auto guideHost = std::make_shared<AlwaysOnGuideHost>(
        std::function<void(const json&)>{},
        [] { return ReadGamepadContext().data; },
        [](const json& value) { return value.value("type", "") == "resolve" ?
            ResolveGamepadCursorCandidate(value, true) : GamepadTargets(value); });

    // 统一幂等退出链：先摘除标记回调 -> 停止常驻攻略 UI 线程并释放浮窗 -> 停识别核心并释放点位存储。
    std::atomic<bool> coreShutdownDone{false};
    auto shutdownAll = [&]() {
        if (coreShutdownDone.exchange(true, std::memory_order_acq_rel)) return;
        DrawItemBase::SetMarkerEventCallback({});
        guideHost->Stop();
        Stop();
        Shutdown();
    };
    auto shutdownOnExit = wil::scope_exit([&] { shutdownAll(); });

    BackgroundSession::Listener initial(*pipeName);
    if (!initial.Begin() || WaitForSingleObject(initial.Ready(), 10000) != WAIT_OBJECT_0) {
        StructuredLogger::Record("error", "host", "named-pipe-connect-failed", std::to_string(GetLastError()));
        return 4;
    }
    HANDLE handle = initial.Accept();
    if (handle == INVALID_HANDLE_VALUE) return 4;
    bool shouldExit = false, resuming = false;
    auto requests = std::make_shared<BackgroundSession::Requests>();
    auto markers = std::make_shared<BackgroundSession::MarkerRelay>();
    // 攻略专属输入直接投递给常驻 NativeGuide，不经过桌面↔后台中继缓冲，彻底杜绝交接期间松键延迟导致误跳过；
    // 其余事件（以及作为信息通知的 markerSelected）经 MarkerRelay 分发给当前外壳或轻量后台。
    DrawItemBase::SetMarkerEventCallback([markers, guideHost](const json& value) {
        const auto evType = value.value("type", "");
        const bool handled = guideHost->Enqueue(value);
        const bool suppressRelay = handled && (evType == "markerGuideShortcut" ||
            evType == "markerCandidates" || evType.starts_with("markerGuide"));
        if (!suppressRelay) markers->Publish(value);
    });
    auto releaseMarkers = wil::scope_exit([&] { DrawItemBase::SetMarkerEventCallback({}); });
    json target, serviceReturn;
    wil::unique_hfile launcherLease;
    auto recorder = std::make_shared<SessionRecorder>();
    while (handle != INVALID_HANDLE_VALUE) {
        std::unique_ptr<BackgroundSession::Tray> tray;
        bool routeLoan=false;
        std::shared_ptr<BackgroundWorker> services;
        PipeConnection connection(handle);
        GetNamedPipeClientProcessId(handle, &controllerProcessId);
        recorder->SetShell(controllerProcessId);
        PipeEventDispatcher events(connection);
        // Publishers copy their callbacks before dropping their own locks. A
        // detached copy must not touch this stack after the dispatcher is gone.
        auto gate = std::make_shared<CaptureCallbackGate<PipeEventDispatcher>>(&events);
        auto detach = wil::scope_exit([&] {
            gate->StopAndWait();
            StructuredLogger::SetObserver({});
            RoutePlanningService::SetEventCallback({});
        });
        auto deliverToShell = [gate](const json& value) {
            json event = value;
            event["version"] = kProtocolVersion;
            gate->Invoke([&](auto& dispatcher) { dispatcher.PublishEvent(std::move(event)); });
        };
        auto desktopMarkerSink = [deliverToShell](const json& value) {
            // 攻略窗已由常驻 NativeGuide 直接处理；完成状态、档案切换、工具台及 markerSelected 信息通知继续投递给桌面。
            deliverToShell(value);
        };
        guideHost->SetFallback({});
        if (!resuming) markers->Switch(desktopMarkerSink);
        RoutePlanningService::SetEventCallback([gate](const json& value) {
            json event = value;
            event["version"] = kProtocolVersion;
            gate->Invoke([&](auto& dispatcher) { dispatcher.PublishRoutePlanning(std::move(event)); });
        });
        std::atomic_bool reporterStop = false;
        StructuredLogger::SetObserver([gate, recorder](const StructuredLogEvent& event) {
            recorder->Log(event);
            gate->Invoke([&](auto& dispatcher) { dispatcher.PublishEvent(LogEvent(event)); });
        });
        std::jthread reporter([&events, &reporterStop, recorder](std::stop_token stopToken) {
            uint64_t revision = 0;
            while (!stopToken.stop_requested() && !reporterStop.load()) {
                events.PublishStatus(StatusEvent());
                recorder->Publish(events, revision);
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
        });

        std::string line;
        while (!shouldExit && connection.ReadLine(line)) {
            try {
                const auto command = json::parse(line);
                const auto type = command.value("type", "");
                if (command.value("version", 0) == kProtocolVersion && type == "recordPerformance") {
                    const auto action = command.value("action", "");
                    const bool accepted = action == "start" ?
                        recorder->StartCapture(command.value("seconds", 0), command.value("cloud", false)) :
                        recorder->Control(action);
                    if (accepted && action == "start") {
                        uint64_t seen = 0;
                        recorder->Publish(events, seen);
                    }
                    SendAck(events, command, accepted, accepted ? DisplayLanguage::Choose("采集命令已接收", "Recording command received") : DisplayLanguage::Choose("性能采集操作未完成", "Recording incomplete"));
                    continue;
                }
                if (command.value("version", 0) == kProtocolVersion && type == "background") {
                    if (!launcherLease && GetEnvironmentVariableW(L"IMAO_LAUNCH_JOB", nullptr, 0)) {
                        std::wstring path(32768, L'\0');
                        const auto length = GetEnvironmentVariableW(L"IMAO_LAUNCH_SESSION_LEASE", path.data(), DWORD(path.size()));
                        if (length && length < path.size())
                            launcherLease.reset(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
                        if (!launcherLease) {
                            SendAck(events, command, false, DisplayLanguage::Choose("当前启动器不支持轻量后台", "Launcher does not support lightweight mode"));
                            continue;
                        }
                    }
                    guideHost->CancelPendingSkip();
                    markers->Switch();
                    auto rollback = wil::scope_exit([&] { if (!tray) markers->Switch(desktopMarkerSink); });
                    auto candidate = std::make_unique<BackgroundSession::Tray>();
                    auto uncount = wil::scope_exit([&] { if (!services) recorder->SetServices(0); });
                    std::shared_ptr<BackgroundWorker> pending;
                    if (command.contains("services")) {
                        pending = std::make_shared<BackgroundWorker>(*candidate, requests);
                        if (!pending->Prepare(command.at("services"), *recorder)) {
                            StructuredLogger::Record("warning", "host", "background-service-prepare-failed");
                            SendAck(events, command, false, DisplayLanguage::Choose("后台服务未就绪，继续使用原界面", "Services not ready. Keeping the UI open."));
                            continue;
                        }
                    }
                    if (!requests->wake || !candidate->Open(command)) {
                        SendAck(events, command, false, DisplayLanguage::Choose("无法建立后台托盘，继续使用原界面", "Could not create tray icon. Keeping the UI open."));
                        continue;
                    }
                    // The final acknowledgment must reach the client before we retire the writer.
                    // A pipe failure without an explicit handoff still shuts down the host.
                    if (connection.Send({{"version", kProtocolVersion}, {"type", "ack"},
                        {"requestId", command.at("requestId")}, {"accepted", true}, {"message", DisplayLanguage::Choose("轻量后台已就绪", "Lightweight mode ready")}}))
                    {
                        tray = std::move(candidate);
                        services = std::move(pending);
                        routeLoan=command.value("routeLoan",false);
                    }
                    break;
                }
                if (resuming && type == "resume" && command.value("version", 0) == kProtocolVersion) {
                    resuming = false;
                    if (!serviceReturn.is_null()) {
                        events.PublishEvent(std::move(serviceReturn));
                        serviceReturn = nullptr;
                    }
                    events.PublishStatus(StatusEvent());
                    if (!target.is_null()) events.PublishEvent({{"version", kProtocolVersion},
                        {"type", "resumeTarget"}, {"target", target}});
                    auto route = RoutePlanningService::Command({{"action", "state"}});
                    if (route.value("accepted", false))
                        events.PublishRoutePlanning({{"version", kProtocolVersion}, {"type", "routePlanningChanged"},
                            {"data", route.at("data")}});
                    for (auto& request : requests->Take()) {
                        request["version"] = kProtocolVersion;
                        events.PublishEvent(std::move(request));
                    }
                    guideHost->CancelPendingSkip();
                    markers->Switch(desktopMarkerSink);
                    SendAck(events, command, true, DisplayLanguage::Choose("已恢复后台会话", "Session resumed"));
                    continue;
                }
                HandleCommand(events, command, shouldExit, controllerProcessId, guideHost.get(), shutdownAll);
            }
            catch (const std::exception& exception) {
                StructuredLogger::Record("error", "ipc", "invalid-command", exception.what());
                events.PublishEvent({ { "version", kProtocolVersion }, { "type", "fault" },
                    { "message", DisplayLanguage::Choose("无效的核心命令", "Invalid core command") }, { "details", exception.what() } });
            }
        }

        reporterStop = true;
        reporter.request_stop();
        if (reporter.joinable()) reporter.join();
        detach.reset();
        // 切入轻量后台时保持常驻 NativeGuide 及其窗口注册不断开；仅在彻底退出时清理。
        if (!tray) DrawItemBase::SetGuideWindow(nullptr);
        RouteGamepadBridge::Shared().End(0, DisplayLanguage::Choose("控制界面已断开", "UI disconnected"));
        MapToolsBridge::Shared().Unregister(0);
        events.Stop();
        connection.Close();
        if (!tray) break;

        controllerProcessId = 0;
        recorder->SetShell(0);
        StructuredLogger::SetObserver([recorder](const StructuredLogEvent& event) { recorder->Log(event); });
        target = tray->Capture();
        auto native = guideHost->Guide();
        // 轻量后台与桌面统一由常驻 NativeGuide 闭环处理攻略浮窗，不再唤醒已退役的 WinUI 攻略消费者。
        guideHost->SetFallback({});
        if (services) services->Begin(native);
        auto inbox = std::make_shared<GameToolInbox>(tray->Window(), routeLoan);
        RoutePlanningService::SetEventCallback([inbox](const json& value) { inbox->Receive(value); });
        if (routeLoan) {
            const auto state = RoutePlanningService::Command({{"action", "state"}});
            if (state.value("accepted", false))
                inbox->Receive({{"type", "routePlanningChanged"}, {"data", state.at("data")}});
            else requests->Capture({{"type", "markerServiceFailure"}});
        }
        std::future<bool> preparing;
        std::future<void> retiring;
        auto tick = [&] {
            if (retiring.valid()) {
                if (retiring.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
                retiring.get();
            }
            if (preparing.valid()) {
                if (preparing.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
                bool ready = false;
                try { ready = preparing.get(); } catch (...) { StructuredLogger::Record("warning", "host", "tool-owner-start-failed"); }
                if (!ready) {
                    services.reset();
                    recorder->SetServices(0);
                    for (auto& value : inbox->Take()) requests->Capture(value);
                    requests->Capture({{"type", "markerServiceFailure"}});
                    return;
                }
                services->Begin(native);
            }
            if (services && services->UsesPad()) services->Input();
            if (!services && inbox->Pending()) {
                services = std::make_shared<BackgroundWorker>(*tray, requests);
                preparing = std::async(std::launch::async, [services, recorder] {
                    return services->Prepare({{"tools", true}, {"gamepad", false}, {"sync", nullptr}}, *recorder);
                });
                return;
            }
            if (services) for (auto& value : inbox->Take()) services->Tool(std::move(value));
            if (services && inbox->Idle() && services->CanRetire(GetTickCount64())) {
                retiring = std::async(std::launch::async, [owner = std::move(services), recorder, requests] {
                    owner->Stop();
                    recorder->SetServices(0);
                    if (owner->Result().value("failed", false)) requests->Capture({{"type", "markerServiceFailure"}});
                    else StructuredLogger::Record("info", "host", "background-tools-idle-exit");
                });
            }
        };
        auto retire = wil::scope_exit([&] {
            markers->Switch();
            RoutePlanningService::SetEventCallback({});
            if (preparing.valid()) preparing.wait();
            if (retiring.valid()) retiring.wait();
            if (services) services->Stop();
            MapToolsBridge::Shared().Unregister(0);
        });
        markers->Switch([requests, services, inbox](const json& value) {
            // 轻量后台下攻略类事件已直达 NativeGuide，仅将非攻略且未被工具收件箱消费的必要通知转给托盘请求队列。
            const auto evType = value.value("type", "");
            const bool isInfoOnly = evType == "markerSelected" || evType == "markerGuideShortcut" ||
                evType == "markerCandidates" || evType.starts_with("markerGuide");
            if (!isInfoOnly && !inbox->Receive(value)) requests->Capture(value);
            if (services) services->Forward(value);
        });
        StructuredLogger::Record("info", "host", "background-enter");
        handle = tray->Run(*requests, snapshotName, tick, [&](DWORD pid) {
            // 桌面外壳恢复时保持常驻 NativeGuide 继续工作，不中断当前浮窗，同时取消未完成的键鼠长按跳过。
            guideHost->CancelPendingSkip();
            recorder->SetShell(pid);
        });
        guideHost->SetFallback({});
        retire.reset();
        if (services) {
            serviceReturn = services->Result();
            recorder->SetServices(0);
        }
        StructuredLogger::SetObserver({});
        resuming = handle != INVALID_HANDLE_VALUE;
        StructuredLogger::Record("info", "host", resuming ? "background-resume" : "background-exit");
    }
    recorder->Finish();
    if (!shouldExit) {
        RuntimeStatus::SetCoreState("stopping", DisplayLanguage::Choose("控制界面已断开，正在停止核心", "UI disconnected. Stopping core"));
        shutdownAll();
    }
    StructuredLogger::Record("info", "host", "corehost-stopped");
    ReproCapture::Shutdown();
    return 0;
    }
    catch (const std::exception& exception) {
        StructuredLogger::Initialize();
        const auto report = StructuredLogger::WriteCrashReport("unhandled-cpp-exception", exception.what());
        StructuredLogger::Record("fatal", "host", "unhandled-cpp-exception", report.string());
        return 10;
    }
    catch (...) {
        StructuredLogger::Initialize();
        const auto report = StructuredLogger::WriteCrashReport("unhandled-unknown-exception", "no details");
        StructuredLogger::Record("fatal", "host", "unhandled-unknown-exception", report.string());
        return 11;
    }
}
