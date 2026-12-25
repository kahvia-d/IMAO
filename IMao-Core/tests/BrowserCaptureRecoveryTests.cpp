#define NOMINMAX
#include "Runtime/CaptureStartup.h"
#include "Runtime/BrowserFrame.h"
#include "Runtime/AnchorCapture.h"
#include "WindowsCapture/BitBltCapture/BitBltCapture.h"
#include <future>
#include <dwmapi.h>
#include <iostream>

namespace {
LRESULT CALLBACK PrintFixture(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_PRINT || message == WM_PRINTCLIENT || message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = message == WM_PAINT ? BeginPaint(window, &paint) : reinterpret_cast<HDC>(wparam);
        RECT background{0,0,960,540}, left{40,80,480,500}, right{480,80,920,500};
        FillRect(dc, &background, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        FillRect(dc, &left, static_cast<HBRUSH>(GetStockObject(GRAY_BRUSH)));
        FillRect(dc, &right, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        if (message == WM_PAINT) EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
}

int BrowserCaptureRecoveryTests() {
    int failures = 0;
    auto check = [&](bool ok, const char* message) {
        if (!ok) { ++failures; std::cerr << "FAIL " << message << '\n'; }
    };
    std::string attempts, error;
    const auto log = [&](bool, const std::string& detail) { error = detail; };
    const auto retry = [] { return true; };
    try {
        const auto recovered = std::async(std::launch::async, [&] {
            return CaptureStartup::Run(true, [&](bool wgc) {
                attempts += wgc ? 'W' : 'P';
                if (wgc) winrt::check_hresult(static_cast<HRESULT>(0xC000000Du));
                return true;
            }, log, retry);
        }).get();
        check(recovered && attempts == "WP" && error.find("-1073741811") != std::string::npos,
            "CreateCaptureSession failure retains HRESULT and retries exactly once");
    } catch (...) { check(false, "WinRT failure must not escape the preview worker"); }
    attempts.clear();
    const auto success = [&](bool wgc) { attempts += wgc ? 'W' : 'P'; return true; };
    check(CaptureStartup::Run(false, success, log, retry) && attempts == "P", "manual BitBlt skips WGC");
    attempts.clear();
    check(CaptureStartup::Run(true, success, log, retry) && attempts == "W", "healthy WGC stays selected");
    attempts.clear();
    const auto empty = [&](bool wgc) { attempts += wgc ? 'W' : 'P'; return false; };
    check(!CaptureStartup::Run(true, empty, log, retry) && attempts == "WP", "both methods unavailable is recoverable");
    attempts.clear();
    check(!CaptureStartup::Run(true, empty, log, [] {return false;}) && attempts == "W",
        "no retry after stop or target invalidation");

    GameCaptureTarget::Selection target{};
    target.width = 960; target.height = 540;
    target.area = target.surface = {40,60,920,520};
    std::optional<RECT> content;
    cv::Mat client(540,960,CV_8UC4,cv::Scalar(255,255,255,255));
    auto video = BrowserFrame::View(client, target.surface);
    video.setTo(cv::Scalar(0,0,0,255));
    check(!BrowserFrame::Inspect(client, target, content), "bright browser chrome cannot mask a black game");
    video.setTo(cv::Scalar(90,90,90,255));
    check(!BrowserFrame::Inspect(client, target, content), "flat placeholder is not game pixels");
    video.colRange(440,880).setTo(cv::Scalar(130,130,130,255));
    check(BrowserFrame::Inspect(client, target, content), "static nonuniform BGRA game accepted");
    check(!BrowserFrame::Inspect(client.rowRange(0,530), target, content), "resized client rejected");
    auto old = target; old.surface.right = 970;
    check(!BrowserFrame::Inspect(client, old, content), "stale UIA crop rejected before accessing pixels");

    // The browser client includes chrome and letterboxing. Only the video
    // rectangle is in game coordinates, including after a same-size move.
    {
        using namespace DirectionHud::Vision;
        GameCaptureTarget::Selection cloud{};
        cloud.width = 1360; cloud.height = 980;
        cloud.surface = {40,80,1320,980};
        cloud.area = {40,170,1320,890};
        cv::Mat browser(cloud.height,cloud.width,CV_8UC4,cv::Scalar::all(255));
        BrowserFrame::View(browser,cloud.surface).setTo(cv::Scalar::all(0));
        auto game = BrowserFrame::View(browser,cloud.area);
        game.setTo(cv::Scalar::all(60));
        game.colRange(640,1280).setTo(cv::Scalar::all(160));
        check(BrowserFrame::Inspect(browser,cloud,content) && content && content->top==90 && content->bottom==810,
            "video bounds exclude browser chrome and black bars");
        GameCaptureTarget::Set(cloud);
        const auto revision = GameCaptureTarget::Revision();
        check(CanTrackViewport(game.size(),revision,GameCaptureTarget::Revision()),
            "current browser game viewport allows anchor tracking");
        cv::Mat panel,wide;
        check(PrepareScene(CapturePixels(game),panel,wide) && wide.at<uchar>(0,0)==60 &&
              wide.at<uchar>(539,959)==160, "anchor scene uses only cropped video pixels");
        cloud.area.top += 10; cloud.area.bottom += 10;
        GameCaptureTarget::Set(cloud);
        check(!CanTrackViewport(game.size(),revision,GameCaptureTarget::Revision()),
            "same-size browser viewport move invalidates previous anchor frame");
        GameCaptureTarget::Set(std::nullopt);
        check(CanTrackViewport(game.size(),0,0) && !CanTrackViewport({800,450},0,0),
            "native game keeps its existing scene size limits");
    }

    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"IMaoBrowserCaptureTest";
    wc.lpfnWndProc = PrintFixture;
    if (!RegisterClassW(&wc)) { check(false,"register window"); return failures; }
    const auto priorDpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"Cloud Wuthering test",
        WS_POPUP, -30000,-30000,960,540,nullptr,nullptr,wc.hInstance,nullptr);
    if (window) {
        ShowWindow(window, SW_SHOWNOACTIVATE);
        UpdateWindow(window);
        GdiFlush();
        DwmFlush(); // Wait for the window's first composition before PW_RENDERFULLCONTENT.
        BitBltCapture capture(window);
        cv::Mat frame;
        content.reset();
        target.window = window;
        target.process = GetCurrentProcessId();
        target.dpi = GetDpiForWindow(window);
        check(BrowserFrame::ReadPrintWindow(capture, target, true, frame, content) && content &&
            content->top == 20 && content->bottom == 440, "startup tolerates a blank first composition");
        check(capture.GetSnapshot_PrintWindow(frame, BitBltCapture::Mode::PrintWindowOnly) &&
            BrowserFrame::Inspect(frame, target, content) && content &&
            content->top == 20 && content->bottom == 440 &&
            BrowserFrame::View(BrowserFrame::View(frame,target.surface),*content).size() == cv::Size(880,420),
            "PrintWindow BGR client excludes toolbar and paired bars exactly once");
        if (failures) {
            std::cerr << "fixture frame " << frame.cols << "x" << frame.rows << " dpi " << GetDpiForWindow(window);
            if (content) std::cerr << " content " << content->left << "," << content->top << "," << content->right << "," << content->bottom;
            if (!frame.empty()) std::cerr << " mean " << cv::mean(frame);
            std::cerr << '\n';
        }
        DestroyWindow(window);
        check(!capture.GetSnapshot_PrintWindow(frame, BitBltCapture::Mode::PrintWindowOnly) && frame.empty(),
            "destroyed browser never republishes a cached frame");
    } else check(false,"create window");
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    if (priorDpi) SetThreadDpiAwarenessContext(priorDpi);
    return failures;
}
