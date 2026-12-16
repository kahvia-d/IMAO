#pragma once
#include "../Runtime/UiLanguage.h"
#include "../DLL_API.h"
#include "../Runtime/BrowserCapture.h"
#include "../Runtime/ResourceSnapshotContext.h"
#include "../Runtime/RuntimeStatus.h"
#include "../Runtime/StructuredLogger.h"
#include <Windows.h>
#include <shellapi.h>
#include <wil/resource.h>
#include <deque>
#include <functional>
#include <atomic>
#include <mutex>
#include <memory>
#include <string>
#include <nlohmann/json.hpp>

// Only an explicit, acknowledged handoff can take the host into this loop.
// No map, user position, or session credential is written to disk.
namespace BackgroundSession {
using Json = nlohmann::json;

inline wil::unique_hfile NewPipe(const std::wstring& name) {
    return wil::unique_hfile(CreateNamedPipeW((L"\\\\.\\pipe\\" + name).c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 64 * 1024, 64 * 1024, 0, nullptr));
}

// Cancel and drain every pending operation before releasing its OVERLAPPED.
class Listener {
    wil::unique_hfile pipe;
    OVERLAPPED op{};
    wil::unique_handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    bool pending = false;
public:
    explicit Listener(const std::wstring& name) : pipe(NewPipe(name)) {}
    ~Listener() {
        if (!pending) return;
        CancelIoEx(pipe.get(), &op);
        DWORD bytes;
        GetOverlappedResult(pipe.get(), &op, &bytes, TRUE);
    }
    bool Begin() {
        if (!pipe || !event) return false;
        op.hEvent = event.get();
        if (ConnectNamedPipe(pipe.get(), &op)) return SetEvent(op.hEvent);
        const auto error = GetLastError();
        if (error == ERROR_PIPE_CONNECTED) return SetEvent(op.hEvent);
        pending = error == ERROR_IO_PENDING;
        return pending;
    }
    HANDLE Ready() const { return event.get(); }
    HANDLE Accept(DWORD expected = 0) {
        DWORD bytes = 0, pid = 0;
        if (pending && !GetOverlappedResult(pipe.get(), &op, &bytes, FALSE)) return INVALID_HANDLE_VALUE;
        pending = false;
        if (!GetNamedPipeClientProcessId(pipe.get(), &pid) || !pid || (expected && pid != expected))
            return INVALID_HANDLE_VALUE;
        return pipe.release();
    }
};

// A callback copied on a game thread may outlive its original recipient.
// Switch destinations under a short lock. Never perform pipe I/O in this lock.
// Only the interval between owners is buffered. The persistent progress outbox
// is still authoritative for unacknowledged changes.
class MarkerRelay {
    using Sink = std::function<void(const Json&)>;
    std::mutex mutex;
    Sink sink;
    std::deque<Json> waiting;
public:
    void Publish(const Json& event) {
        std::scoped_lock lock(mutex);
        if (sink) { sink(event); return; }
        if (waiting.size() == 128) {
            waiting.pop_front();
            StructuredLogger::Record("warning", "host", "background-marker-queue-full");
        }
        waiting.push_back(event);
    }
    void Switch(Sink destination = {}) {
        std::scoped_lock lock(mutex);
        sink = std::move(destination);
        if (sink) {
            for (const auto& item : waiting) sink(item);
            waiting.clear();
        }
    }
};

// Marker callbacks run on game threads. Wake the UI for interactive requests only.
// Keep the newest request per kind, never a growing history of gameplay.
// NotifyNearby has already logged markerNearbyNotice in the core. The shell
// only mirrors that diagnostic, so do not start it or queue a stale notice.
class Requests {
    std::mutex mutex;
    std::deque<Json> requests;
public:
    wil::unique_handle wake{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    void Capture(const Json& value) {
        auto type = value.value("type", "");
        if (type != "markerSelected" && type != "markerCandidates" && type != "markerGuideShortcut" &&
            type != "markerMapToolsRequested" && type != "markerAutoReplanRequested" &&
            type != "markerGapFillRequested" &&
            type != "markerBackgroundGamepad" && type != "markerServiceFailure") return;
        std::scoped_lock lock(mutex);
        std::erase_if(requests, [&](const Json& r) { return r.value("type", "") == type; });
        requests.push_back(value);
        SetEvent(wake.get());
    }
    std::deque<Json> Take() {
        std::scoped_lock lock(mutex);
        std::deque<Json> result;
        result.swap(requests);
        ResetEvent(wake.get());
        return result;
    }
};

class Tray {
    static constexpr UINT callback = WM_APP + 0x392;
    static constexpr wchar_t windowClass[] = L"IMao.CoreHost.Background";
    UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    NOTIFYICONDATAW icon{sizeof(NOTIFYICONDATAW)};
    bool registered = false, restore = false, quit = false;
    int toggleKey = 0;
    bool lastDown = false;
    std::atomic<int> controllerToggle{0};
    Json capture;
    bool AddIcon() {
        registered = Shell_NotifyIconW(NIM_ADD, &icon);
        icon.uVersion = NOTIFYICON_VERSION_4;
        return registered && Shell_NotifyIconW(NIM_SETVERSION, &icon);
    }
    void Notify(const wchar_t* text) {
        auto notice = icon;
        notice.uFlags = NIF_INFO;
        notice.dwInfoFlags = NIIF_WARNING;
        wcscpy_s(notice.szInfoTitle, L"IMao");
        wcscpy_s(notice.szInfo, text);
        Shell_NotifyIconW(NIM_MODIFY, &notice);
    }
    void Menu(POINT point) {
        const auto menu = CreatePopupMenu();
        if (!menu) { restore = true; return; }
        AppendMenuW(menu, MF_STRING, 1, DisplayLanguage::Choose(L"打开 IMao", L"Open IMao"));
        AppendMenuW(menu, MF_STRING, 2, DisplayLanguage::Choose(L"完全退出", L"Quit IMao"));
        SetForegroundWindow(icon.hWnd);
        const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, icon.hWnd, nullptr);
        DestroyMenu(menu);
        PostMessageW(icon.hWnd, WM_NULL, 0, 0);
        if (choice == 1) restore = true;
        if (choice == 2) quit = true;
    }
    static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
        auto self = reinterpret_cast<Tray*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (self) {
            if (message == WM_CLOSE || (message == WM_ENDSESSION && w)) { self->quit = true; return 0; }
            if (message == WM_APP + 1) { self->restore = true; return 0; }
            if (self->taskbarCreated && message == self->taskbarCreated) {
                if (!self->AddIcon()) self->restore = true;
                return 0;
            }
            if (message == callback && HIWORD(l) == 1) {
                if (LOWORD(l) == NIN_SELECT || LOWORD(l) == NIN_KEYSELECT) self->restore = true;
                if (LOWORD(l) == WM_CONTEXTMENU) self->Menu({short(LOWORD(w)), short(HIWORD(w))});
                return 0;
            }
        }
        return DefWindowProcW(window, message, w, l);
    }
    void PollKey() {
        const bool down = toggleKey && (GetAsyncKeyState(toggleKey) & 0x8000);
        const bool fresh = down && !lastDown;
        lastDown = down;
        const int controller = controllerToggle.exchange(0);
        if (!fresh && !controller) return;
        const auto state = RuntimeStatus::Snapshot().coreState;
        if (state == "running" || state == "startingOverlay" || state == "stopping") { Stop(); return; }
        try {
            if (!capture.is_null() ? StartWithCaptureTarget(BrowserCapture::Parse(capture)) :
                (fresh || controller == 1) && Start()) return;
        } catch (const std::exception&) {}
        Notify(DisplayLanguage::Choose(L"无法启动探索，请检查游戏窗口，或打开 IMao 重新选择窗口。", L"Exploration could not start. Check the game or choose a new window in IMao."));
    }
public:
    ~Tray() {
        if (registered) Shell_NotifyIconW(NIM_DELETE, &icon);
        if (icon.hWnd) DestroyWindow(icon.hWnd);
        if (icon.hIcon) DestroyIcon(icon.hIcon);
    }
    bool Open(const Json& command) {
        toggleKey = command.at("key").get<int>();
        if (toggleKey < 0 || toggleKey > 255) return false;
        lastDown = toggleKey && (GetAsyncKeyState(toggleKey) & 0x8000);
        if (command.contains("captureTarget")) {
            capture = command.at("captureTarget");
            BrowserCapture::Parse(capture);
        }
        const auto root = ResourceSnapshotContext::ExecutableDirectory();
        if (!std::filesystem::is_regular_file(root / L"IMao-WinUI.exe")) return false;
        WNDCLASSW wc{};
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = windowClass;
        wc.lpfnWndProc = Procedure;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        icon.hWnd = CreateWindowExW(WS_EX_TOOLWINDOW, windowClass, root.c_str(), WS_POPUP,
            0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
        if (!icon.hWnd) return false;
        SetWindowLongPtrW(icon.hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        ChangeWindowMessageFilterEx(icon.hWnd, callback, MSGFLT_ALLOW, nullptr);
        if (taskbarCreated) ChangeWindowMessageFilterEx(icon.hWnd, taskbarCreated, MSGFLT_ALLOW, nullptr);
        icon.uID = 1;
        icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
        icon.uCallbackMessage = callback;
        wcscpy_s(icon.szTip, DisplayLanguage::Choose(L"IMao · 轻量后台", L"IMao · Lightweight mode"));
        icon.hIcon = static_cast<HICON>(LoadImageW(nullptr, (root / L"Assets" / L"WindowIcon.ico").c_str(),
            IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE));
        return icon.hIcon && AddIcon();
    }
    const Json& Capture() const { return capture; }
    HWND Window() const { return icon.hWnd; }
    void ToggleFromPad(bool canStart) {
        controllerToggle = canStart ? 1 : 2;
        PostMessageW(icon.hWnd, WM_NULL, 0, 0);
    }

    // Only accept the exact process we launched. Failed/cancelled launches leave
    // the tray usable. No unauthenticated 'connect to an existing host' endpoint.
    HANDLE Run(Requests& requests, const std::wstring& snapshotName, const std::function<void()>& tick,
        const std::function<void(DWORD)>& shellChanged) {
        wil::unique_handle child;
        std::unique_ptr<Listener> listener;
        DWORD pid = 0;
        ULONGLONG deadline = 0;
        while (!quit) {
            HANDLE handles[2]{ requests.wake.get(), nullptr };
            if (child) { handles[0] = listener->Ready(); handles[1] = child.get(); }
            const DWORD result = MsgWaitForMultipleObjectsEx(child ? 2 : 1, handles,
                toggleKey ? 50 : (tick ? 200 : child ? 500 : INFINITE), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (result == WAIT_FAILED) break;
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) quit = true;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (quit) break;
            if (tick) tick();
            if (child) {
                if (result == WAIT_OBJECT_0 && WaitForSingleObject(child.get(), 0) == WAIT_TIMEOUT) {
                    auto connected = listener->Accept(pid);
                    if (connected != INVALID_HANDLE_VALUE) return connected;
                } else if (result != WAIT_OBJECT_0 + 1 && GetTickCount64() < deadline) continue;
                listener.reset();
                child.reset();
                shellChanged(0);
                requests.Take();
                Notify(DisplayLanguage::Choose(L"界面启动失败或已取消。核心仍在运行，可以从托盘重试。", L"IMao could not open or was canceled. The core is running. Retry from the tray."));
                StructuredLogger::Record("warning", "host", "background-restore-failed");
                continue;
            }
            PollKey();
            if (!restore && result != WAIT_OBJECT_0) continue;
            const bool interactive = restore;
            restore = false;
            GUID guid{};
            wchar_t id[40]{};
            if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, 40)) {
                requests.Take(); Notify(DisplayLanguage::Choose(L"无法创建会话，请重试。", L"Could not create a session. Try again.")); continue;
            }
            const auto owner = std::to_wstring(GetCurrentProcessId());
            listener = std::make_unique<Listener>(L"IMao.Resume." + owner + L"." + id);
            const auto root = ResourceSnapshotContext::ExecutableDirectory();
            const auto exe = (root / L"IMao-WinUI.exe").wstring();
            auto args = L"\"" + exe + L"\" --resume-core " + owner + L" " + id +
                (interactive ? L" show \"" : L" event \"") + snapshotName + L"\"";
            STARTUPINFOW si{sizeof(si)};
            PROCESS_INFORMATION info{};
            if (!listener->Begin() || !CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, FALSE,
                0, nullptr, root.c_str(), &si, &info)) {
                StructuredLogger::Record("error", "host", "background-launch-failed", std::to_string(GetLastError()));
                requests.Take(); Notify(DisplayLanguage::Choose(L"无法打开 IMao，请检查安装文件后重试。", L"Check the installation and try opening IMao again.")); continue;
            }
            CloseHandle(info.hThread);
            child.reset(info.hProcess);
            pid = info.dwProcessId;
            shellChanged(pid);
            deadline = GetTickCount64() + 180000;
            AllowSetForegroundWindow(pid);
        }
        return INVALID_HANDLE_VALUE;
    }
};
}
