// Captures only a synthetic window created by this process. No target,
// file name or external HWND can be passed in. Never saves frame data.
#include "pch.h"
#include "WindowsCapture/WindowsGraphicsCapture/CaptureSnapshot.h"
#include "Runtime/FrameStorageAccounting.h"
#include "Runtime/CaptureApartment.h"
#include <psapi.h>
#include <chrono>
#include <iostream>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;
constexpr int width = 2560, height = 1440;
constexpr int smallWidth = 1600, smallHeight = 900;

void Check(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}
LRESULT CALLBACK Paint(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    if (msg != WM_PAINT) return DefWindowProcW(hwnd, msg, w, l);
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(hwnd, &ps);
    auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, RGB(224, 128, 32));
    FillRect(dc, &ps.rcPaint, brush);
    // Force changes outside the sampled areas on a static desktop.
    static bool pulse = false;
    pulse = !pulse;
    RECT patch{0,0,8,8};
    FillRect(dc, &patch, static_cast<HBRUSH>(GetStockObject(pulse ? BLACK_BRUSH : WHITE_BRUSH)));
    RECT corner{};
    GetClientRect(hwnd, &corner);
    corner.left = corner.right - 4;
    corner.top = corner.bottom - 4;
    FillRect(dc, &corner, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    EndPaint(hwnd, &ps);
    return 0;
}

// Same unit as MemoryProfile.largeRegions: one contiguous private commit
// range, not all ranges with the same allocation base. Never emit addresses.
std::pair<size_t, size_t> Private64() {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    size_t count = 0, resident = 0;
    for (auto base = reinterpret_cast<uintptr_t>(si.lpMinimumApplicationAddress);
         base < reinterpret_cast<uintptr_t>(si.lpMaximumApplicationAddress);) {
        MEMORY_BASIC_INFORMATION info{};
        Check(VirtualQuery(reinterpret_cast<void*>(base), &info, sizeof(info)) && info.RegionSize,
            "private range query failed");
        const auto end = base + info.RegionSize;
        Check(end > base, "invalid range");
        if (info.State == MEM_COMMIT && info.Type == MEM_PRIVATE && info.RegionSize == 64ULL * 1024 * 1024) {
            ++count;
            PSAPI_WORKING_SET_EX_INFORMATION pages[512]{};
            for (auto page = base; page < end;) {
                DWORD n = 0;
                for (; page < end && n < std::size(pages); page += si.dwPageSize)
                    pages[n++].VirtualAddress = reinterpret_cast<void*>(page);
                Check(QueryWorkingSetEx(GetCurrentProcess(), pages, static_cast<DWORD>(n * sizeof(*pages))),
                    "resident range query failed");
                for (DWORD i = 0; i < n; ++i)
                    if (pages[i].VirtualAttributes.Valid) resident += si.dwPageSize;
            }
        }
        base = end;
    }
    return {count, resident};
}

void Sample(int pass, const char* point, const FrameStorage::Allocator& tracker) {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    Check(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                               sizeof(counters)), "process memory unavailable");
    winrt::com_ptr<IDXGIFactory1> factory;
    winrt::check_hresult(CreateDXGIFactory1(IID_PPV_ARGS(factory.put())));
    uint64_t local = 0, nonlocal = 0;
    for (UINT i = 0;; ++i) {
        winrt::com_ptr<IDXGIAdapter1> adapter;
        const auto hr = factory->EnumAdapters1(i, adapter.put());
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        winrt::check_hresult(hr);
        const auto memory = adapter.as<IDXGIAdapter3>();
        DXGI_QUERY_VIDEO_MEMORY_INFO v{};
        winrt::check_hresult(memory->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &v));
        local += v.CurrentUsage;
        winrt::check_hresult(memory->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &v));
        nonlocal += v.CurrentUsage;
    }
    const auto state = tracker.Read();
    Check(!state.trackingFailures, "incomplete frame storage tracking");
    size_t bytes = 0;
    for (auto& detail : state.details) if (FrameStorage::IsCapture(detail.origin)) bytes += detail.bytes;
    const auto [ranges, resident] = Private64();
    DWORD handles = 0;
    Check(GetProcessHandleCount(GetCurrentProcess(), &handles), "handle count unavailable");
    std::cout << "pass=" << pass << " point=" << point << " ws=" << counters.WorkingSetSize
        << " commit=" << counters.PrivateUsage << " gpuLocal=" << local << " gpuNonLocal=" << nonlocal
        << " private64Ranges=" << ranges << " private64Resident=" << resident
        << " handles=" << handles << " frameBytes=" << bytes << std::endl;
    if (std::string_view(point) == "stop" || std::string_view(point).starts_with("idle"))
        Check(bytes == 0, "capture retained pixels after destruction");
    else if (pass) Check(bytes > 0, "capture storage tracking missed live pixels");
}

enum class Stage { SampleOnly, ApartmentOnly, DeviceOnly, Item, FramePool, Session, Start, FixedSize, Resize, DriverLoaded };

void Run(HWND hwnd, std::atomic_bool& small, int pass, FrameStorage::Allocator& tracker, Stage stage) {
    if (stage == Stage::SampleOnly) return;
    CaptureApartment apartment;
    if (stage == Stage::ApartmentOnly) return;
    if (stage < Stage::FixedSize) {
        auto device = util::CreateD3D11Device();
        auto dxgiDevice = device.as<IDXGIDevice>();
        auto wrapped = CreateDirect3DDevice(dxgiDevice.get());
        if (stage == Stage::DeviceOnly) return;
        auto item = util::CreateCaptureItemForWindow(hwnd);
        if (stage == Stage::Item) return;
        auto pool = winrt::Direct3D11CaptureFramePool::CreateFreeThreaded(wrapped,
            winrt::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, item.Size());
        if (stage >= Stage::Session) {
            auto session = pool.CreateCaptureSession(item);
            if (stage == Stage::Start) {
                session.StartCapture();
                std::this_thread::sleep_for(120ms);
            }
            session.Close();
        }
        pool.Close();
        return;
    }
    CaptureSnapshot capture(hwnd);
    auto backend = capture.Getcapture();
    char mode[8]{};
    size_t length = 0;
    Check(getenv_s(&length, mode, sizeof(mode), "IMAO_WGC_COMPOSITION") == 0 &&
        backend->HasCompositionSurface() == (mode[0] == '1'), "wrong readback mode");
    std::cout << "pass=" << pass << " composition=" << backend->HasCompositionSurface() << std::endl;
    WgcFrameDelivery delivery;
    cv::Mat frame;
    uint64_t sequence = 0;
    auto receive = [&](int w, int h, bool packed) {
        backend->SetClientGeometry(0, 0, w, h);
        backend->SetRoiReadback(packed);
        const auto until = std::chrono::steady_clock::now() + 6s;
        cv::Vec4b lastColor{};
        const auto start = sequence;
        while (std::chrono::steady_clock::now() < until) {
            const auto last = sequence;
            if (!capture.WaitForFirstFrame(frame, 500ms, &sequence, nullptr, &delivery)) continue;
            Check(sequence > last, "sequence did not advance");
            const auto& layout = delivery.Layout();
            if (packed != !layout.slots.empty()) continue;
            if ((packed ? layout.size : frame.size()) != cv::Size(w,h)) continue;
            Check(frame.type() == CV_8UC4 && frame.isContinuous(), "unexpected capture format");
            const auto* pixels = frame.ptr<cv::Vec4b>();
            const auto c = pixels[frame.total()/2 + (packed ? 0 : w/2)];
            lastColor = c;
            if (std::abs(int(c[0])-32) <= 8 && std::abs(int(c[1])-128) <= 8 && std::abs(int(c[2])-224) <= 8)
                return;
        }
        std::cerr << "expected=" << w << "x" << h << " published=" << sequence-start
                  << " actual=" << frame.size() << " slots=" << delivery.Layout().slots.size()
                  << " sample=" << lastColor << '\n';
        throw std::runtime_error(packed ? "no verified packed HUD" : "no verified full frame");
    };
    receive(width, height, false);
    auto held = frame(cv::Rect(width/2, height/2, 1, 1));
    const auto expected = held.at<cv::Vec4b>(0,0);
    Sample(pass, "full", tracker);
    receive(width, height, true);
    Sample(pass, "hud", tracker);
    if (stage >= Stage::Resize) {
        small = true;
        receive(smallWidth, smallHeight, false);
        small = false;
        receive(width, height, false);
    }
    backend->Close();
    Check(held.at<cv::Vec4b>(0,0) == expected, "published ROI changed during resize or stop");
}
}

int main(int argc, char** argv) try {
    const bool extended = argc == 2 && std::string_view(argv[1]) == "--extended";
    const bool controls = argc == 2 && std::string_view(argv[1]) == "--controls";
    const bool persistent = argc == 2 && std::string_view(argv[1]) == "--persistent";
    Check(extended || controls || persistent || argc == 1,
        "usage: IMaoWgcLifecycleProbe [--extended|--controls|--persistent]");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // The process stays alive across exploration sessions. Keep the MTA
    // alive for cached WinRT activation factories between worker lifetimes.
    CaptureApartment apartment(CaptureApartment::Role::Host);
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = Paint;
    wc.lpszClassName = L"IMaoSelfCaptureFixture";
    Check(RegisterClassW(&wc) != 0, "window registration failed");
    // DWM can stop updating windows entirely outside the virtual desktop.
    // Leave only a single transparent corner pixel on it, without activation.
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const auto hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT,
        wc.lpszClassName, L"", WS_POPUP, left-width, top-height, width, height, nullptr, nullptr, wc.hInstance, nullptr);
    Check(hwnd != nullptr, "cannot create fixture window");
    auto destroy = wil::scope_exit([&] { DestroyWindow(hwnd); });
    Check(SetLayeredWindowAttributes(hwnd, RGB(0,0,0), 255, LWA_COLORKEY), "cannot set fixture transparency");
    FrameStorage::Allocator tracker(cv::Mat::getDefaultAllocator(), nullptr, true);
    auto restore = wil::scope_exit([&] { cv::Mat::setDefaultAllocator(tracker.Base()); });
    cv::Mat::setDefaultAllocator(&tracker);
    std::atomic_bool small{false};
    auto resize = [&](bool shrink) {
        const int w = shrink ? smallWidth : width, h = shrink ? smallHeight : height;
        Check(SetWindowPos(hwnd, HWND_BOTTOM, left-w+1, top-h+1, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW),
            "cannot resize fixture");
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        DwmFlush();
    };
    resize(false);
    Sample(0, "before", tracker);
    const auto runWithPump = [&](auto task) {
        bool applied = false;
        auto worker = std::async(std::launch::async, task);
        while (worker.wait_for(16ms) != std::future_status::ready) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
            const bool requested = small.load();
            if (requested != applied) resize(applied = requested);
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        }
        worker.get();
    };
    const int passes = extended ? 40 : controls ? 5 * (1 + static_cast<int>(Stage::DriverLoaded)) : 10;
    const auto afterStop = [&](int pass) {
        std::this_thread::sleep_for(300ms);
        Sample(pass, "stop", tracker);
    };
    if (persistent) {
        // Like RuntimeMain, one worker thread constructs successive sessions.
        runWithPump([&] {
            for (int pass = 1; pass <= passes; ++pass) {
                Run(hwnd, small, pass, tracker, Stage::Resize);
                afterStop(pass);
            }
        });
    } else {
        winrt::com_ptr<ID3D11Device> driver;
        for (int pass = 1; pass <= passes; ++pass) {
            const auto stage = controls ? static_cast<Stage>((pass - 1) / 5) : Stage::Resize;
            // Control for repeated driver unloads. Never used for frame delivery.
            if (stage == Stage::DriverLoaded && !driver) driver = util::CreateD3D11Device();
            if (controls) std::cout << "pass=" << pass << " stage=" << static_cast<int>(stage) << std::endl;
            runWithPump([&] { Run(hwnd, small, pass, tracker, stage); });
            afterStop(pass);
        }
    }
    if (extended || controls || persistent) {
        // Keep dispatching window messages so deferred cleanup can run.
        const auto stopped = std::chrono::steady_clock::now();
        for (const auto delay : {5s, 60s}) {
            if (delay > 5s && !extended) break;
            while (std::chrono::steady_clock::now() - stopped < delay) {
                MSG msg;
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
                std::this_thread::sleep_for(16ms);
            }
            Sample(passes, delay == 5s ? "idle5" : "idle60", tracker);
        }
    }
    return 0;
} catch (const winrt::hresult_error& e) {
    std::cerr << "WGC HRESULT " << std::hex << e.code().value << " " << winrt::to_string(e.message()) << '\n';
    return 2;
} catch (const std::exception& e) {
    std::cerr << "WGC fixture failed: " << e.what() << '\n';
    return 1;
}
