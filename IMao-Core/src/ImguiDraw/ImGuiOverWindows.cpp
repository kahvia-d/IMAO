#include "../Runtime/OverlayUiScale.h"
#include <wil/resource.h>
#include "ImGuiOverWindows.h"
#include "../Diagnostics/ThreadRole.h"
#include "../App/App.h"
#define STB_IMAGE_IMPLEMENTATION
#include "../Base/stb_image.h"
#include <climits>
#include <memory>
// DirectComposition presentation for the overlay. dcomp.lib is linked by CMakeLists.txt.
#include <dcomp.h>
#pragma comment(lib, "dcomp.lib")
#include <iostream>
#include "../ImguiDraw/Items/DrawItemOnMinMap.h"
#include "../ImguiDraw/Items/DrawItemOnGameMap.h"
#include "../ImguiDraw/Items/DrawMarkerInteraction.h"
#include "../util.h"
#include "InteractiveInterface\Debug.h"
#include "InteractiveInterface/Notification.h"
#include "InteractiveInterface/RuntimeStatusBar.h"
#include "UiFontGlyphs.h"
#include "SharedFontSource.h"
#include <filesystem>
#include "../DLL_API.h"
#include "../Diagnostics/Diagnostics.h"
#include "../Runtime/ImageAnchoredOverlay.h"
#include "../Runtime/MinimapPlacement.h"
#include "../Runtime/OverlayVisibilityGap.h"
#include "../Runtime/MinimapIconPlacement.h"
#include "../Runtime/FramePacer.h"
#include "../Runtime/OverlayPacing.h"
#include "../Runtime/OverlayWindowBounds.h"
#include "../Runtime/OverlayBackBufferSize.h"
#include "../Runtime/MapToolsBridge.h"
#include "../Runtime/IsolationSwitches.h"
#include "../Runtime/RuntimeStatus.h"
#include "../Runtime/StructuredLogger.h"
#include "Routes/DrawRouteOnMap.h"
#include "Routes/DrawRouteOnMinMap.h"
#include "Routes/DrawDirection.h"
#include "Routes/DirectionGlyph.h"
#include "Routes/AnchorMouse.h"
#include "Routes/AnchorVision.h"
#include "../Runtime/AnchorCapture.h"
#include "../Runtime/AnchorReadout.h"
#include "../Runtime/RoutePlanningService.h"

#include <chrono>
#include <sstream>
#include <algorithm>
#include <cmath>
#include "../Runtime/FrameStorageTrace.h"

std::atomic<HWND> ImGuiOverWindows::overWindowsHwnd{nullptr};
std::atomic_bool ImGuiOverWindows::keepWindowHidden{false};
std::atomic_bool ImGuiOverWindows::holdPresentEnabled{false};
std::atomic_int ImGuiOverWindows::presentMode{1};

namespace {
/// True when the overlay should use DirectComposition for this session: the player's setting, which
/// defaults to it, or the diagnostic isolation switch, which forces it either way.
bool WantCompositionPresentation() {
    return ImGuiOverWindows::PresentMode() == 1 || Isolation::UseOverlayComposition();
}
}

ImGuiOverWindows::ImGuiOverWindows(HWND window, App& app) : h_window(window), app(app) {
    imguiThread = std::thread([this] {
        const Diagnostics::ThreadRole threadRole(L"IMao.overlay");
        try { start(); }
        catch (const std::exception& error) { Diagnostics::Record("overlay-thread-error", error.what()); }
        catch (...) { Diagnostics::Record("overlay-thread-error", "unknown exception"); }
        finished = true;
    });
}
// Data
static ID3D11Device* g_pd3dDevice = nullptr;
static ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
static IDXGISwapChain* g_pSwapChain = nullptr;
static bool                     g_SwapChainOccluded = false;
static UINT                     g_ResizeWidth = 0, g_ResizeHeight = 0;
static ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;

// DirectComposition presentation. When g_compositionDevice is set the overlay presents through a
// composition visual instead of a colorkey layered window: the swap chain is a flip-model one created
// for composition, and its current buffer's view is re-acquired after every present because a
// flip-model chain rotates which buffer it presents from. A blt-model surface costs DWM an extra copy,
// which is the leading explanation for the gap between this overlay and an equivalent probe window.
static IDCompositionDevice* g_compositionDevice = nullptr;
static IDCompositionTarget* g_compositionTarget = nullptr;
static IDCompositionVisual* g_compositionVisual = nullptr;
static OverlayPacing::CompositionQueue g_compositionQueue;

// Forward declarations of helper functions
bool CreateDeviceD3D(HWND hWnd, bool allowComposition = true);
void CleanupDeviceD3D();
bool CreateRenderTarget();
void CleanupRenderTarget();
/// Re-acquires the composition swap chain's current back buffer view after a present or a resize.
bool AcquireCompositionBackBufferView();
LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
constexpr auto kOverlayFramePeriod = OverlayPacing::kFramePeriod; // matches the capture rate

/// True once the composition path is in use for this session.
bool UsingCompositionPresentation() { return g_compositionDevice != nullptr; }

namespace {
constexpr auto kOverlayDiagnosticsInterval = std::chrono::seconds(2);
auto g_LastOverlayDiagnosticsAt = std::chrono::steady_clock::time_point{};

bool ApplyCompositionQueueLimit(UINT wanted) {
    IDXGIDevice1* device = nullptr;
    HRESULT hr = g_pd3dDevice->QueryInterface(IID_PPV_ARGS(&device));
    UINT observed = 0;
    if (SUCCEEDED(hr)) {
        hr = device->SetMaximumFrameLatency(wanted);
        if (SUCCEEDED(hr)) hr = device->GetMaximumFrameLatency(&observed);
        device->Release();
    }
    if (SUCCEEDED(hr) && observed == wanted) return true;
    Diagnostics::Record("overlay-queue-error", "expected=" + std::to_string(wanted) +
        " observed=" + std::to_string(observed) + " hr=" + std::to_string(hr));
    return false;
}

std::string DescribeRect(const RECT& rect) {
    std::ostringstream details;
    details << rect.left << ',' << rect.top << ',' << rect.right << ',' << rect.bottom;
    return details.str();
}

// The minimap plus the overhang its own drawing needs: icons and their count badges are wider than
// the circle, and the target hint sits below it. Padding scales with the client like every other HUD
// size, clamped to the 30-60 px the experiment asked for, and the rectangle never leaves the client so
// the window cannot cover desktop the game window does not own.
//
// The full status bar reaches across the client, so the non-minimal style adds its rectangle to this
// one: the window then holds everything that is drawn, and the minimal style keeps the window at the
// minimap alone with the state shown as a ball instead.
RECT MiniOverlayClientRect(const RECT& gameClient, bool withStatusBar, bool navigating) {
    const auto area = ScreenCoordinate::SpecifyScreenCoordinate(gameClient, hud::kMinimap);
    const double padding = std::max({std::clamp(gameClient.right * 0.025, 30.0, 60.0),
        24.0 * OverlayUiScale::Frame(OverlayUiScale::Part::StatusBall),
        40.0 * OverlayUiScale::Frame(OverlayUiScale::Part::MinimapMarker),
        40.0 * OverlayUiScale::Frame(OverlayUiScale::Part::Hint)});
    double left = std::min(area.leftPoint.x, area.rightPoint.x) - padding;
    double top = std::min(area.topPoint.y, area.bottomPoint.y) - padding;
    double right = std::max(area.leftPoint.x, area.rightPoint.x) + padding;
    double bottom = std::max(area.topPoint.y, area.bottomPoint.y) + padding;
    if (navigating) {
        // Reserve a stable envelope through camera/OCR dropouts; resizing the
        // swap chain on every heading or label change would cause hitching.
        const auto hud = DirectionHud::Place(gameClient.right, gameClient.bottom);
        right = std::max<double>(right, hud.center.x + 64*hud.scale);
        bottom = std::max<double>(bottom, hud.center.y + 76*hud.scale);
    }
    if (withStatusBar) {
        const RECT bar = RuntimeStatusBar::ReservedBounds();
        if (bar.right > bar.left && bar.bottom > bar.top) {
            left = std::min(left, static_cast<double>(bar.left));
            top = std::min(top, static_cast<double>(bar.top));
            right = std::max(right, static_cast<double>(bar.right));
            bottom = std::max(bottom, static_cast<double>(bar.bottom));
        }
    }
    RECT rect{};
    rect.left = static_cast<LONG>(std::max(0.0, std::floor(left)));
    rect.top = static_cast<LONG>(std::max(0.0, std::floor(top)));
    rect.right = static_cast<LONG>(std::min<double>(gameClient.right, std::ceil(right)));
    rect.bottom = static_cast<LONG>(std::min<double>(gameClient.bottom, std::ceil(bottom)));
    return rect;
}

void RecordOverlayFrameDiagnostics(HWND overlayWindow, HRESULT presentResult,
    const OverlayBackBufferSize::Snapshot& buffer) {
    if (!Diagnostics::Enabled()) return;

    const auto now = std::chrono::steady_clock::now();
    if (now - g_LastOverlayDiagnosticsAt < kOverlayDiagnosticsInterval) return;
    g_LastOverlayDiagnosticsAt = now;

    RECT overlayRect{};
    const bool rectAvailable = ::GetWindowRect(overlayWindow, &overlayRect) != FALSE;
    const LONG_PTR extendedStyle = ::GetWindowLongPtrW(overlayWindow, GWL_EXSTYLE);
    std::ostringstream details;
    details << "present=" << static_cast<long>(presentResult)
        << " visible=" << (::IsWindowVisible(overlayWindow) != FALSE)
        << " iconic=" << (::IsIconic(overlayWindow) != FALSE)
        << " topmost=" << ((extendedStyle & WS_EX_TOPMOST) != 0)
        << " layered=" << ((extendedStyle & WS_EX_LAYERED) != 0)
        << " transparent=" << ((extendedStyle & WS_EX_TRANSPARENT) != 0)
        << " rect=" << (rectAvailable ? DescribeRect(overlayRect) : std::string("unavailable"))
        << " client=" << buffer.clientWidth << 'x' << buffer.clientHeight
        << " backbuffer=" << buffer.bufferWidth << 'x' << buffer.bufferHeight
        << " bufferMatched=" << buffer.Matches()
        << " predecessor=" << (::GetWindow(overlayWindow, GW_HWNDPREV) != nullptr);
    Diagnostics::Record("overlay-frame", details.str());
}

// Identity of one overlay frame. The overlay draws static icon textures whose positions are the
// vertices, so hashing the vertex and index bytes tells a moved marker, a changed count or a new
// notification from an identical frame; the command texture ids are mixed in so a swapped icon is not
// mistaken for unchanged content. Measured cost is well under a millisecond for the HUD's geometry.
std::uint64_t HashOverlayDrawData(const ImDrawData* drawData) {
    if (drawData == nullptr || drawData->TotalVtxCount <= 0) return 0;
    std::uint64_t hash = 14695981039346656037ull;
    const auto mixBytes = [&hash](const void* data, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (std::size_t index = 0; index < size; ++index) {
            hash ^= bytes[index];
            hash *= 1099511628211ull;
        }
    };
    for (int list = 0; list < drawData->CmdListsCount; ++list) {
        const ImDrawList* commands = drawData->CmdLists[list];
        mixBytes(commands->VtxBuffer.Data, static_cast<std::size_t>(commands->VtxBuffer.Size) * sizeof(ImDrawVert));
        mixBytes(commands->IdxBuffer.Data, static_cast<std::size_t>(commands->IdxBuffer.Size) * sizeof(ImDrawIdx));
        for (const ImDrawCmd& command : commands->CmdBuffer) {
            const ImTextureID texture = command.GetTexID();
            mixBytes(&texture, sizeof(texture));
        }
    }
    // Which region of the drawing the viewport shows is part of the frame's identity: the mini
    // overlay shifts the vertices into its window, so the offset is already in the bytes above.
    return hash;
}

void DrawOverlayDiagnosticsProbe() {
    if (!Diagnostics::Enabled()) return;

    // Keep diagnostics non-intrusive during normal gameplay. Runtime state and
    // Present results are still written to the bounded session log; drawing a
    // fixed probe over the game's minimap would otherwise look like a marker.
    return;

    // A fixed non-black probe is deliberately independent of map coordinates,
    // filters and icon textures.  Markers use the background draw list, while
    // the status UI uses the foreground draw list, so probe both layers.
    // If either is absent while overlay-frame reports a successful Present,
    // the compositor/z-order is hiding that transparent overlay layer rather
    // than marker generation.
    ImDrawList* background = ImGui::GetBackgroundDrawList();
    ImDrawList* foreground = ImGui::GetForegroundDrawList();
    const ImVec2 backgroundCenter(48.0f, 48.0f);
    const ImVec2 foregroundCenter(48.0f, 96.0f);
    const ImU32 magenta = IM_COL32(255, 0, 255, 255);
    const ImU32 cyan = IM_COL32(0, 255, 255, 255);
    const ImU32 white = IM_COL32(255, 255, 255, 255);
    background->AddCircleFilled(backgroundCenter, 12.0f, magenta);
    background->AddCircle(backgroundCenter, 15.0f, white, 24, 2.0f);
    background->AddText(ImVec2(76.0f, 38.0f), white, "IMAO BG TEST");
    foreground->AddCircleFilled(foregroundCenter, 12.0f, cyan);
    foreground->AddCircle(foregroundCenter, 15.0f, white, 24, 2.0f);
    foreground->AddText(ImVec2(76.0f, 86.0f), white, "IMAO FG TEST");
}
}

namespace {
// Both the file and embedded PNG loaders transfer the decoded pixels here.
// The caller owns only the returned view, including on device recreation.
bool UploadTexture(unsigned char* rgba, int width, int height,
    ID3D11ShaderResourceView** view, int* outWidth, int* outHeight) {
    const std::unique_ptr<unsigned char, decltype(&stbi_image_free)> pixels(rgba, &stbi_image_free);
    if (!pixels || !g_pd3dDevice || !view || !outWidth || !outHeight) return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA source{};
    source.pSysMem = pixels.get();
    source.SysMemPitch = desc.Width * 4;
    winrt::com_ptr<ID3D11Texture2D> texture;
    if (FAILED(g_pd3dDevice->CreateTexture2D(&desc, &source, texture.put()))) return false;
    // The texture contains exactly one mip and one slice.
    if (FAILED(g_pd3dDevice->CreateShaderResourceView(texture.get(), nullptr, view))) return false;
    *outWidth = width;
    *outHeight = height;
    return true;
}
}

bool ImGuiOverWindows::LoadTextureFromPath(const char* path, ID3D11ShaderResourceView** view, int* width, int* height) {
    int w = 0, h = 0;
    auto* pixels = stbi_load(path, &w, &h, nullptr, 4);
    return UploadTexture(pixels, w, h, view, width, height);
}

bool ImGuiOverWindows::LoadTextureFromResource(const wchar_t* name, ID3D11ShaderResourceView** view, int* width, int* height) {
    const auto resource = FindResource(g_hDllInstance, name, L"PNG");
    if (!resource) return false;
    const auto data = LoadResource(g_hDllInstance, resource);
    if (!data) return false;
    const auto size = SizeofResource(g_hDllInstance, resource);
    const auto* bytes = static_cast<const unsigned char*>(LockResource(data));
    if (!bytes || !size || size > INT_MAX) return false;
    int w = 0, h = 0;
    auto* pixels = stbi_load_from_memory(bytes, static_cast<int>(size), &w, &h, nullptr, 4);
    return UploadTexture(pixels, w, h, view, width, height);
}

// Main code
int ImGuiOverWindows::start()
{
    // Create application window
    //ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L, GetModuleHandle(nullptr), nullptr, nullptr, nullptr, nullptr, L"ImGui Example", nullptr };
    bool platformReady = false, rendererReady = false, contextReady = false;
    const auto cleanup = wil::scope_exit([&] {
        DrawMarkerInteraction::Shutdown();
        if (rendererReady) ImGui_ImplDX11_Shutdown();
        if (platformReady) ImGui_ImplWin32_Shutdown();
        if (contextReady) ImGui::DestroyContext();
        CleanupDeviceD3D();
        if (overWindowsHwnd) ::DestroyWindow(overWindowsHwnd);
        overWindowsHwnd = nullptr;
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
    });
    if (!::RegisterClassExW(&wc)) return 1;
    RECT initialClient{}; POINT initialOrigin{};
    if (!GameCaptureTarget::Client(h_window, initialClient) || !GameCaptureTarget::Origin(h_window, initialOrigin) ||
        initialClient.right <= 0 || initialClient.bottom <= 0) return 1;
    // Every overlay session starts at the real physical game bounds. A cache
    // from the previous HWND must never size the new swap chain or viewport.
    g_ResizeWidth = g_ResizeHeight = 0; g_SwapChainOccluded = false;
    g_LastOverlayDiagnosticsAt = {};
    // A composition visual needs no redirection bitmap, and asking for one is what makes DWM take the
    // slower path for the surface. The window style therefore depends on which presentation the
    // session will use, which is decided before the window exists.
    //
    // WS_EX_LAYERED is kept in both cases even though the composition path does not use a colorkey: it
    // is what keeps the window out of hit-testing. Measured by Test-OverlayHitTest.ps1 against the live
    // game, a WS_EX_NOREDIRECTIONBITMAP window without it becomes the window a click reaches, so the
    // overlay's own clicks stop working while every frame-rate number still looks right. The two are
    // not alternatives; WS_EX_LAYERED is the one that matters for input.
    const bool useComposition = WantCompositionPresentation();
    const DWORD baseOverlayStyles = WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
        WS_EX_TOOLWINDOW | WS_EX_LAYERED;
    auto createOverlayWindow = [&](bool withNoRedirectionBitmap) -> HWND {
        DWORD styles = baseOverlayStyles;
        if (withNoRedirectionBitmap) styles |= WS_EX_NOREDIRECTIONBITMAP;
        return ::CreateWindowExW(styles, wc.lpszClassName, L"IMao Map Overlay", WS_POPUP,
            initialOrigin.x, initialOrigin.y, initialClient.right, initialClient.bottom,
            nullptr, nullptr, wc.hInstance, nullptr);
    };
    overWindowsHwnd = createOverlayWindow(useComposition);
    if (!overWindowsHwnd) return 1;
    Diagnostics::Record("overlay-window-created", "origin=" + std::to_string(initialOrigin.x) + "," +
        std::to_string(initialOrigin.y) + " size=" + std::to_string(initialClient.right) + "x" + std::to_string(initialClient.bottom));

    // 初始化 Direct3D；若 DirectComposition 失败，必须重建不带 WS_EX_NOREDIRECTIONBITMAP 的窗口再回退分层路径
    if (!CreateDeviceD3D(overWindowsHwnd, useComposition))
    {
        if (!useComposition) return 1;
        ::DestroyWindow(overWindowsHwnd);
        overWindowsHwnd = createOverlayWindow(false);
        if (!overWindowsHwnd || !CreateDeviceD3D(overWindowsHwnd, false)) return 1;
    }
    // CreateWindowEx sends WM_SIZE before the D3D device exists.  The swap
    // chain was just created for that same client size, so treating that stale
    // message as a resize can immediately invalidate the first back buffer.
    g_ResizeWidth = g_ResizeHeight = 0;

    // Show the window
    ::ShowWindow(overWindowsHwnd, SW_SHOWNOACTIVATE);
    ::UpdateWindow(overWindowsHwnd);

    // Setup Dear ImGui context
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    contextReady = true;
    ImGuiIO& io = ImGui::GetIO(); (void)io;
    // Dear ImGui defaults IniFilename to "imgui.ini" RELATIVE TO THE WORKING DIRECTORY, and this
    // overlay runs with the program directory as its working directory - so every session wrote a
    // file no release manifest can declare. The updater verifies the program directory against that
    // manifest file by file, read the stray file as a damaged program, rolled back to a kept
    // version and then refused every later update (2026-10-01, C:\Dapps\IMao: a 53-byte window
    // layout blocked the 梦枢天罗 release). The layout is a user setting, so it moves next to the
    // logs rather than being switched off. The string has to outlive the context: ImGui keeps the
    // pointer, not a copy.
    static const std::string iniPath =
        (StructuredLogger::ApplicationDataDirectory() / L"imgui.ini").string();
    io.IniFilename = iniPath.c_str();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;     // Enable Keyboard Controls
    // WinUI owns the single controller reader and dispatches contextual actions.
    // The click-through drawing surface must not navigate from game presses.
    io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;

    // Setup Dear ImGui style
    ImGui::StyleColorsDark();
    

    // Setup Platform/Renderer backends
    platformReady = ImGui_ImplWin32_Init(overWindowsHwnd);
    if (!platformReady) return 1;
    rendererReady = ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext, true);
    if (!rendererReady) stopFlag = true;

    // Load Fonts
    // - If no fonts are loaded, dear imgui will use the default font. You can also load multiple fonts and use ImGui::PushFont()/PopFont() to select them.
    // - AddFontFromFileTTF() will return the ImFont* so you can store it if you need to select the font among multiple.
    // - If the file cannot be loaded, the function will return a nullptr. Please handle those errors in your application (e.g. use an assertion, or display an error and quit).
    // - The fonts will be rasterized at a given size (w/ oversampling) and stored into a texture when calling ImFontAtlas::Build()/GetTexDataAsXXXX(), which ImGui_ImplXXXX_NewFrame below will call.
    // - Use '#define IMGUI_ENABLE_FREETYPE' in your imconfig file to use Freetype for higher quality font rendering.
    // - Read 'docs/FONTS.md' for more instructions and details.
    // - Remember that in C/C++ if you want to include a backslash \ in a string literal you need to write a double backslash \\ !
    //io.Fonts->AddFontDefault();
    //io.Fonts->AddFontFromFileTTF("c:\\Windows\\Fonts\\segoeui.ttf", 18.0f);
    //io.Fonts->AddFontFromFileTTF("../../misc/fonts/DroidSans.ttf", 16.0f);
    //io.Fonts->AddFontFromFileTTF("../../misc/fonts/Roboto-Medium.ttf", 16.0f);
    //io.Fonts->AddFontFromFileTTF("../../misc/fonts/Cousine-Regular.ttf", 15.0f);
    // Keep the installed Windows face where available. ImGui opens UTF-8 paths.
    const auto fallback = ResourceSnapshotContext::BaselineRoot() / L"Fonts" / L"NotoSansSC-Regular.otf";
    wchar_t windowsDir[MAX_PATH]{};
    const UINT length = GetSystemWindowsDirectoryW(windowsDir, MAX_PATH);
    std::filesystem::path systemFont;
    if (length > 0 && length < MAX_PATH)
        systemFont = std::filesystem::path(windowsDir) / L"Fonts" / L"msyh.ttc";

    ImFont* font = nullptr;
    std::string fontPath;
    for (const auto& candidate : {systemFont, fallback}) {
        std::error_code error;
        if (candidate.empty() || !std::filesystem::is_regular_file(candidate, error)) continue;
        const auto bytes = candidate.u8string();
        fontPath.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        font = io.Fonts->AddFontFromFileTTF(fontPath.c_str(), 15.0f, nullptr, io.Fonts->GetGlyphRangesChineseFull());
        if (font) {
            Diagnostics::Record("overlay-font", candidate == systemFont ? "system-yahei" : "bundled-noto-sc");
            break;
        }
    }
    if (!font) {
        Diagnostics::Record("overlay-font-unavailable", "no readable Chinese font");
        return 1;
    }
    ImFontGlyphRangesBuilder uiGlyphs;
    uiGlyphs.AddRanges(io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    uiGlyphs.AddText(IMaoUiGlyphs);
    for (const auto* categories : {&DrawItemBase::itemsJsonData_World, &DrawItemBase::itemsJsonData_Tethys,
        &DrawItemBase::itemsJsonData_Fabricatorium, &DrawItemBase::itemsJsonData_Avinoleum, &DrawItemBase::itemsJsonData_Lahai,
        &DrawItemBase::itemsJsonData_LowerVault, &DrawItemBase::itemsJsonData_Darkplain, &DrawItemBase::itemsJsonData_TimeRiftRuins,
        &DrawItemBase::itemsJsonData_MengshuTianluo})
        if (categories->is_array()) for (const auto& category : *categories)
            uiGlyphs.AddText(category.value("name", std::string{}).c_str());
    ImVector<ImWchar> uiRanges; uiGlyphs.BuildRanges(&uiRanges);
    ImFontConfig uiConfig; uiConfig.OversampleH = uiConfig.OversampleV = 1;
    ImFont* uiFont = io.Fonts->AddFontFromFileTTF(fontPath.c_str(), 40.0f, &uiConfig, uiRanges.Data);
    if (!uiFont) {
        Diagnostics::Record("overlay-font-unavailable", "high-resolution atlas font");
        return 1;
    }
    ShareLastFontSource(*io.Fonts, font, uiFont);
    RuntimeStatusBar::SetUiFont(uiFont);

    // NewFrame lazily builds the full Chinese font atlas and DX11 shaders.
    // Complete that cold work before installing synchronous system input hooks.
    const auto warmupStarted = std::chrono::steady_clock::now();
    if (!rendererReady || !ImGui_ImplDX11_CreateDeviceObjects()) {
        Diagnostics::Record("overlay-device-warmup-failed", "input hooks not installed");
        return 1;
    }
    Diagnostics::Record("overlay-device-warmup", "elapsedMs=" + std::to_string(
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - warmupStarted).count()) +
        " inputHooksInstalled=0");
    const auto* fontAtlas = io.Fonts;
    const auto atlasPixels = static_cast<std::uint64_t>(fontAtlas->TexWidth) * fontAtlas->TexHeight;
    std::uint64_t fontSourceBytes = 0, glyphBytes = 0;
    for (const auto& config : fontAtlas->ConfigData) fontSourceBytes += config.FontDataSize;
    for (const auto* atlasFont : fontAtlas->Fonts)
        glyphBytes += static_cast<std::uint64_t>(atlasFont->Glyphs.Capacity) * sizeof(ImFontGlyph);
    Diagnostics::Record("font-atlas-storage", "width=" + std::to_string(fontAtlas->TexWidth) +
        " height=" + std::to_string(fontAtlas->TexHeight) +
        " alphaBytes=" + std::to_string(fontAtlas->TexPixelsAlpha8 ? atlasPixels : 0) +
        " rgbaRetainedBytes=" + std::to_string(fontAtlas->TexPixelsRGBA32 ? atlasPixels * 4 : 0) +
        " rgbaUploadBytes=" + std::to_string(ImGui_ImplDX11_UsesAlpha8FontTexture() ? 0 : atlasPixels * 4) +
        " alphaUploadBytes=" + std::to_string(ImGui_ImplDX11_UsesAlpha8FontTexture() ? atlasPixels : 0) +
        " fontSourceBytes=" + std::to_string(fontSourceBytes) +
        " glyphCapacityBytes=" + std::to_string(glyphBytes) +
        " colors=" + std::to_string(fontAtlas->TexPixelsUseColors));

    //设置透明窗口
    ImVec4 clear_color = ImVec4(0, 0, 0, 0);
    // The colorkey is the transparent mechanism of the layered path only. A composition surface is
    // transparent through its own premultiplied alpha, and applying a colorkey to it would make every
    // black pixel of the overlay disappear.
    if (!UsingCompositionPresentation())
        SetLayeredWindowAttributes(overWindowsHwnd, ImColor(0, 0, 0, 0), 0, LWA_COLORKEY);
    //DrawPiPWindows::Initi();
    // Main loop
    DrawMarkerInteraction::Initialize(h_window);
    ImageAnchoredOverlay mapMotion(false);
    MinimapPlacement minimapDisplay;
    const auto& minimapMotion = minimapDisplay.Tracker();
    MinimapIconPlacement placement;
    FramePacer framePacer;
    auto motionReportAt = std::chrono::steady_clock::now();
    std::uint64_t renderedFrames = 0, observedFrames = 0, lastObservedFrame = 0;
    std::uint64_t capturedFrames = 0, lastCapturedFrame = 0;
    std::uint64_t attachedFrames = 0, trackingMisses = 0, heldMinimapFrames = 0;
    std::uint64_t readoutProjectionFrames = 0;
    std::uint64_t visualProjectionFrames = 0;
    auto lastVisualProjectionReport = std::chrono::steady_clock::time_point{};
    auto lastReadoutProjectionReport = std::chrono::steady_clock::time_point{};
    std::uint64_t mapRequestedFrames = 0, mapAttachedFrames = 0, mapStaleFrames = 0,
        mapContextRejectedFrames = 0, mapVisibilityRejectedFrames = 0, mapAttachRejectedFrames = 0;
    std::uint64_t minimapRequestedFrames = 0, minimapAttachedFrames = 0, minimapHeldFrames = 0,
        minimapStaleFrames = 0, minimapContextRejectedFrames = 0,
        minimapVisibilityRejectedFrames = 0, minimapAttachRejectedFrames = 0;
    DirectionHud::Indicator direction;
    cv::Size directionClient{};
    auto previousMode=DirectionHud::Mode::Off;
    DirectionHud::AnchorMouse anchorMouse(overWindowsHwnd.load(),h_window);
    DirectionHud::AnchorVision anchorVision;
    DirectionHud::AnchorReadout anchorReadout;
    DirectionHud::AnchorPacing anchorPacing;
    std::chrono::steady_clock::time_point anchorTick{}, anchorCapture{}, anchorLastSeen{};
    bool captureLate=false;
    OverlayVisibilityGap minimapVisibleGap;
    std::chrono::steady_clock::time_point minimapDropStarted{};
    std::uint64_t minimapDropFrames = 0;
    // This thread owns the low-level mouse and keyboard hooks, so Windows hands it every input event
    // and waits for the callback. The longest stretch without a pump is therefore the worst-case delay
    // this tool adds to the player's mouse, so each frame segment is tracked separately below.
    using SegmentDuration = std::chrono::steady_clock::duration;
    auto lastPumpAt = std::chrono::steady_clock::now();
    SegmentDuration maxBounds{}, maxTrack{}, maxPresent{}, maxWait{}, maxMotion{};
    bool waitPumpConsumed = false;
    // The overlay window covers the whole game screen, so a present is a full-screen composition for
    // the game's GPU as well. Unchanged frames are skipped, and an overlay with nothing to draw hides
    // its window so the compositor can ignore it entirely.
    std::uint64_t lastPresentedHash = 0, skippedPresents = 0;
    bool hasPresented = false, overlayWindowHidden = false;
    bool lastPresentedMap = false, focusHandoffHeld = false;
    OverlayPacing::FocusHandoffHold focusHandoff;
    int consecutiveEmptyFrames = 0;
    // Diagnostic only (Diagnostics > hold the overlay present). Holding a frame whose content is the
    // status bar alone keeps the window in the composition while skipping the render and the present,
    // so a frame-rate comparison can tell which of the two the game is actually paying for.
    OverlayPacing::HoldPresentPolicy holdPolicy;
    bool hadMarkersRequested = false;
    std::uint64_t heldFrames = 0, heldPresents = 0, skippedOverlayFrames = 0;
    // Per-segment cost of this thread's own frame, reported with the motion diagnostics. The overlay
    // runs on its own core, so these numbers cannot be read as the game's cost directly; they say
    // which segment is doing the work, which is what a split has to establish.
    double syncTotalMs = 0, newFrameTotalMs = 0, buildTotalMs = 0, renderTotalMs = 0, hashTotalMs = 0, presentTotalMs = 0;
    std::uint64_t syncCalls = 0, renderCalls = 0, hashCalls = 0, presentCalls = 0;
    const auto drainMessages = [&]() {
        MSG message;
        while (::PeekMessage(&message, nullptr, 0U, 0U, PM_REMOVE))
        {
            if (message.message==WM_INPUT) anchorMouse.Receive(message);
            ::TranslateMessage(&message);
            ::DispatchMessage(&message);
            if (message.message == WM_QUIT)
                stopFlag = true;
        }
        return !stopFlag;
    };
    const auto pump = [&](SegmentDuration& longest) {
        const auto now = std::chrono::steady_clock::now();
        longest = std::max(longest, now - lastPumpAt);
        lastPumpAt = now;
        return drainMessages();
    };
    // Inside the pacing wait the first pump closes rendering and presenting; later pumps only close a
    // quiet sleep, during which an arriving event wakes the wait instead of being deferred.
    const auto pumpDuringWait = [&]() {
        if (!waitPumpConsumed) { waitPumpConsumed = true; return pump(maxPresent); }
        return pump(maxWait);
    };
    const auto beginWait = [&]() { waitPumpConsumed = false; };
    const auto attachedGapMs = [&]() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::max({ maxBounds, maxTrack, maxPresent })).count();
    };
    while (!stopFlag)
    {
        // 记录帧开始时间
        auto frameStart = std::chrono::steady_clock::now();

        RECT GameRect{};
        if (!GameCaptureTarget::Client(h_window, GameRect)) {
            if(GameCaptureTarget::Read() && IsWindow(h_window)) {
                ShowWindow(overWindowsHwnd,SW_HIDE);overlayWindowHidden=true;
                if(!pump(maxWait))break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));continue;
            }
            break;
        }
        // Decide whether this frame may be held before anything is rendered. A held frame is only ever
        // one that has nothing to show but the status bar, and the frame that stops having markers is
        // the one that has to reach the screen and clear them - so the previous frame's need for
        // markers, not the current one's, is what permits a hold.
        bool holdThisFrame = false;
        {
            const auto markerFrame = app.ReadOverlayFrame();
            const bool lastFrameNeededMarkers = hadMarkersRequested;
            hadMarkersRequested = markerFrame && (markerFrame->mapVisible || markerFrame->minimapVisible);
            holdThisFrame = ImGuiOverWindows::HoldPresentEnabled() &&
                holdPolicy.ShouldHold(lastFrameNeededMarkers || hadMarkersRequested);
        }
        if (holdThisFrame) ++heldFrames;
        // Poll and handle messages (inputs, window resize, etc.)
        // See the WndProc() function below for our to dispatch events to the Win32 backend.
        if (!pump(maxWait))
            break;
        const auto toolsWindow = MapToolsBridge::Shared().Read(DrawItemBase::MarkerProfile());
        const auto markerFrame = app.ReadOverlayFrame();
        const auto pacing = App::CurrentEffectivePacing();
        const int frameClientHeight = markerFrame ? static_cast<int>(markerFrame->clientRect.bottom) : 0;
        const auto bigMapPeriod = OverlayPacing::ResolveBaseCapturePeriod(
            pacing, OverlayPacing::CaptureScenario::BigMap, frameClientHeight);
        auto framePeriod = OverlayPacing::FramePeriod(
            toolsWindow.canvasReady, markerFrame && markerFrame->mapVisible, bigMapPeriod);
        const auto foreground = GetForegroundWindow();
        const auto directionMode=DirectionHud::CurrentMode();
        // Native clients can resize without a new browser geometry revision.
        // A screen-space filter or delayed OCR must not cross that boundary.
        const cv::Size clientSize(GameRect.right,GameRect.bottom);
        if (directionMode!=previousMode || clientSize!=directionClient) {
            direction={};
            directionClient=clientSize;
            anchorReadout.Stop();
            anchorLastSeen={};
            previousMode=directionMode;
        }
        bool anchorDrawn=false;
        std::optional<DirectionHud::CameraView> anchorView;
        auto directionPlayer=markerFrame ? markerFrame->direction.player : std::nullopt;
        DirectionHud::AnchorDrawTrace trace;
        const bool anchorGameplay=DirectionHud::UsesAnchor(directionMode) && foreground==h_window && markerFrame && markerFrame->focused &&
            !markerFrame->mapVisible && markerFrame->minimapVisible && markerFrame->playerScene>0 &&
            DirectionHud::Vision::CanTrackViewport(clientSize,markerFrame->geometryRevision,GameCaptureTarget::Revision()) &&
            markerFrame->clientRect.right==clientSize.width && markerFrame->clientRect.bottom==clientSize.height;
        const auto cameraInput=anchorMouse.Update(anchorGameplay,markerFrame?markerFrame->playerScene:0,
            markerFrame && !markerFrame->direction.itemId.empty() && markerFrame->direction.target.match==MarkerElevation::Match::Near);
        if (!anchorGameplay || markerFrame->direction.itemId.empty()) {
            if (anchorTick.time_since_epoch().count()) direction={};
            anchorTick=anchorCapture=anchorLastSeen={};
            captureLate=false;
        }
        auto anchorPixels=cameraInput ? app.ReadCapturedFrame() : nullptr;
        if (anchorPixels && (!markerFrame || anchorPixels->geometryRevision!=markerFrame->geometryRevision ||
                             anchorPixels->image.size()!=clientSize)) anchorPixels.reset();
        const auto readAt=std::chrono::steady_clock::now();
        const bool useIndependent=anchorGameplay && anchorPixels && markerFrame->direction.visualWorld &&
            !markerFrame->minimapReadout.active && markerFrame->minimapMotion.reliable &&
            markerFrame->Fresh(readAt) && markerFrame->routePlayer.Fresh(readAt) &&
            markerFrame->geometryRevision==GameCaptureTarget::Revision() &&
            anchorPixels->image.cols==markerFrame->clientRect.right && anchorPixels->image.rows==markerFrame->clientRect.bottom &&
            !markerFrame->minimapRoutes.empty() &&
            markerFrame->minimapRoutes.front().profileId==DrawItemBase::MarkerProfile() &&
            RoutePlanningService::DrawingVisibility().Allows(markerFrame->minimapRoutes.front(),true) &&
            app.ReadOverlayVisibility()->AllowsMinimap(markerFrame->frameId);
        if (useIndependent) {
            const auto& route=markerFrame->minimapRoutes.front();
            DirectionHud::AnchorContext key{markerFrame->routePlayer.sessionId,markerFrame->minimapMotion.generation,
                markerFrame->geometryRevision,markerFrame->playerScene,route.profileId,route.routePlanId,markerFrame->direction.itemId};
            directionPlayer=anchorReadout.Update(key,*markerFrame->direction.visualWorld,anchorPixels->frameId,
                anchorPixels->capturedAt,readAt,directionPlayer,[&](CoordinateRecognitionRequest request) {
                    return DirectionHud::SubmitAnchorOcr(std::move(request),anchorPixels->image);
                });
        } else anchorReadout.Stop();
        anchorView=anchorVision.Update(cameraInput,anchorPixels,directionPlayer,
            markerFrame ? markerFrame->playerScene : 0,markerFrame ? markerFrame->minimapMotion.generation : 0);
        anchorPixels.reset();
        trace.pitchAt=anchorVision.SampleTime();
        trace.pitchFrame=anchorVision.SampleFrame();
        trace.pitchSource=anchorVision.SampleSource();
        const auto toolsHwnd = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(toolsWindow.hostHwnd));
        const bool toolsRegisteredForGame = toolsWindow.registered &&
            toolsWindow.gameHwnd == reinterpret_cast<std::uintptr_t>(h_window) &&
            IsWindowVisible(toolsHwnd) && !IsIconic(toolsHwnd);
        const auto focusOwner = toolsRegisteredForGame && foreground == toolsHwnd
            ? OverlayPacing::FocusHandoffForeground::Tools
            : foreground == h_window ? OverlayPacing::FocusHandoffForeground::Game
            : foreground == nullptr ? OverlayPacing::FocusHandoffForeground::None
            : OverlayPacing::FocusHandoffForeground::Other;
        const bool mapReady = markerFrame && markerFrame->geometryRevision==GameCaptureTarget::Revision() && markerFrame->Drawable(frameStart) && markerFrame->focused &&
            markerFrame->mapVisible && markerFrame->clientRect.right == GameRect.right &&
            markerFrame->clientRect.bottom == GameRect.bottom &&
            app.ReadOverlayVisibility()->AllowsMap(markerFrame->frameId) &&
            DrawItemBase::IsMarkerDisplayContext(h_window);
        const bool holdFocusHandoff = focusHandoff.ShouldHold(toolsRegisteredForGame, focusOwner,
            mapReady, hasPresented && lastPresentedMap && !overlayWindowHidden, frameStart);
        if (holdFocusHandoff) {
            if (!focusHandoffHeld) Diagnostics::Record("overlay-focus-handoff", "holding last map surface");
            focusHandoffHeld = true;
            // Do not resize to the minimap or clear the surface while the next game frame catches up.
            beginWait();
            if (!framePacer.WaitUntil(frameStart + framePeriod, pumpDuringWait)) break;
            continue;
        }
        if (focusHandoffHeld) {
            Diagnostics::Record("overlay-focus-handoff", "hold ended");
            focusHandoffHeld = false;
        }
        // Which rectangle this frame's window has to cover is decided before it is moved. Only the big
        // map needs the whole client, because its viewport markers can land anywhere on it; every other
        // frame - including the ones before the minimap has been detected at all - is a small window.
        // Keying this on "the minimap was positively detected" instead made the window jump to full size
        // at every state transition, startup included, which is both the visible flicker and exactly the
        // full-screen composition cost this change exists to avoid.
        //
        // The window holds the minimap, and the status bar too when the player has that bar enabled: the
        // two status forms are independent switches, so a small window that could not reach the bar would
        // silently ignore one of them.
        const bool forceFullOverlay = Isolation::Enabled(Isolation::kForceFullOverlay);
        OverlayUiScale::SetFrame(GetDpiForWindow(h_window), GameRect.right, GameRect.bottom);
        const bool statusBarEnabled = RuntimeStatus::Snapshot().statusBarEnabled;
        bool minimapWindowRequested = false;
        // The same flag picks the window's rectangle and the bar's switch, so a bar the player enabled is
        // never drawn where the window cannot reach it.
        bool bigMapFrame = false;
        bigMapFrame = markerFrame && markerFrame->mapVisible;
        minimapWindowRequested = !forceFullOverlay && markerFrame && !markerFrame->mapVisible;
        const bool navigating = directionMode!=DirectionHud::Mode::Off && markerFrame && !markerFrame->direction.itemId.empty();
        // A brief camera miss must not repeatedly resize the swap chain.
        // This only retains the surface dimensions, never a previous glyph.
        if (anchorView) anchorLastSeen=frameStart;
        const bool fullDirection=anchorGameplay && navigating &&
            frameStart-anchorLastSeen<std::chrono::milliseconds(250);
        RECT physicalGame{};
        // The client-space rectangle the mini window covers, and the offset its drawing is presented
        // at. Both stay empty/zero in the normal full-client mode.
        RECT miniClient{};
        bool miniOverlay = false;
        if (GameRect.right > 0 && GameRect.bottom > 0) {
            // Correct position/size BEFORE NewFrame and ResizeBuffers. Verify
            // the HWND each frame, so a failed move is retried, never cached.
            // Diagnostic isolation measures what this per-frame verification costs on its own.
            const auto syncStarted = std::chrono::steady_clock::now();
            const bool gameClientKnown = OverlayWindowBounds::GameClient(h_window, physicalGame);
            RECT target = physicalGame;
            if (gameClientKnown && minimapWindowRequested) {
                miniClient = fullDirection ? GameRect : MiniOverlayClientRect(GameRect, statusBarEnabled, navigating);
                miniOverlay = miniClient.right > miniClient.left && miniClient.bottom > miniClient.top;
                if (miniOverlay) target = {physicalGame.left + miniClient.left, physicalGame.top + miniClient.top,
                    physicalGame.left + miniClient.right, physicalGame.top + miniClient.bottom};
            }
            const bool synced = Isolation::Enabled(Isolation::kWindowSync) ||
                (gameClientKnown && OverlayWindowBounds::Synchronize(overWindowsHwnd, target));
            syncTotalMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - syncStarted).count();
            ++syncCalls;
            if (!synced) {
                Diagnostics::Record("overlay-window-position-error", std::to_string(GetLastError()));
                beginWait();
                if (!framePacer.WaitUntil(frameStart + kOverlayFramePeriod, pumpDuringWait)) break;
                continue;
            }
        }
        if (toolsWindow.registered && toolsWindow.gameHwnd == reinterpret_cast<std::uintptr_t>(h_window) &&
            IsWindowVisible(toolsHwnd) && (GetWindowLongPtrW(toolsHwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) &&
            (GetForegroundWindow() == toolsHwnd || GetForegroundWindow() == h_window) &&
            GetWindow(toolsHwnd, GW_HWNDNEXT) != overWindowsHwnd)
            SetWindowPos(overWindowsHwnd, toolsHwnd, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        DrawMarkerInteraction::BeginFrame();

        // Handle window being minimized or screen locked
        //if (g_SwapChainOccluded && g_pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED)
        //{
        //    ::Sleep(10);
        //    continue;
        //}
        //g_SwapChainOccluded = false;

        // Validate the real backbuffer every frame, even without WM_SIZE and
        // on the first frame of a same-size replacement overlay HWND.
        const auto bufferSize = OverlayBackBufferSize::Ensure(overWindowsHwnd, g_pSwapChain, [] {
            if (g_pd3dDeviceContext) g_pd3dDeviceContext->OMSetRenderTargets(0, nullptr, nullptr);
            CleanupRenderTarget();
        }, !UsingCompositionPresentation());
        g_ResizeWidth = g_ResizeHeight = 0; // Notifications never serve as size truth.
        bool targetReady = bufferSize.Ready() && (g_mainRenderTargetView || CreateRenderTarget());
        // A flip-model chain rotates which buffer it presents from, so its current buffer's view has to
        // be re-acquired after a resize; the plain windowed chain always renders into buffer 0.
        if (targetReady && UsingCompositionPresentation() &&
            bufferSize.resizeAttempted && SUCCEEDED(bufferSize.resizeResult)) {
            if (!AcquireCompositionBackBufferView()) {
                Diagnostics::Record("overlay-resize-error",
                    "action=disable-overlay-after-composition-view-rebuild-failed");
                stopFlag = true;
                break;
            }
            hasPresented = false; // The new buffers hold undefined content.
        }
        targetReady = targetReady && g_mainRenderTargetView != nullptr;
        if (!targetReady) {
            const HRESULT deviceReason = g_pd3dDevice == nullptr ? E_POINTER : g_pd3dDevice->GetDeviceRemovedReason();
            const auto now = std::chrono::steady_clock::now();
            if (now - g_LastOverlayDiagnosticsAt >= kOverlayDiagnosticsInterval) {
                g_LastOverlayDiagnosticsAt = now;
                Diagnostics::Record("overlay-backbuffer-pending", "read=" +
                    std::to_string(static_cast<long>(bufferSize.after.result)) + " resize=" +
                    std::to_string(static_cast<long>(bufferSize.resizeResult)) + " device=" +
                    std::to_string(static_cast<long>(deviceReason)) + " client=" +
                    std::to_string(bufferSize.after.clientWidth) + "x" + std::to_string(bufferSize.after.clientHeight) +
                    " buffer=" + std::to_string(bufferSize.after.bufferWidth) + "x" + std::to_string(bufferSize.after.bufferHeight));
            }
            if (FAILED(deviceReason)) {
                // 设备丢失恢复时沿用当前窗口实际绑定的呈现路径，避免窗口样式与交换链不匹配
                const bool wasComposition = UsingCompositionPresentation();
                if (rendererReady) ImGui_ImplDX11_Shutdown();
                rendererReady = false;
                CleanupDeviceD3D();
                placement.Reset();
                hasPresented = false;
                if (!CreateDeviceD3D(overWindowsHwnd, wasComposition)) {
                    Diagnostics::Record("overlay-resize-error", "action=disable-overlay-after-device-recreate-failed");
                    stopFlag = true;
                    break;
                }
                rendererReady = ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext, true);
                if (!rendererReady) { stopFlag = true; break; }
            }
            // Recreated devices must also pass readback before any NewFrame.
            beginWait();
            if (!framePacer.WaitUntil(frameStart + framePeriod, pumpDuringWait)) break;
            continue;
        }

        // Input/layout and frame eligibility use the verified rendering surface,
        // not the game-client snapshot taken before processing window messages.
        // The mini window's surface is only the minimap, so the drawing space has to stay the game
        // client and the viewport is offset into it instead - every marker, route and hint coordinate
        // keeps the meaning it has today, and only what falls outside the minimap stops being shown.
        if (miniOverlay) {
            RECT client{};
            if (!GameCaptureTarget::Client(h_window, client) || client.right <= 0 || client.bottom <= 0) miniOverlay = false;
            else {
                GameRect = {0, 0, client.right, client.bottom};
                // Re-derived from the same fresh client size the drawing will use, so the offset and
                // the drawing space can never disagree about where the minimap is.
                miniClient = fullDirection ? GameRect : MiniOverlayClientRect(GameRect, statusBarEnabled, navigating);
            }
        }
        if (!miniOverlay) GameRect = {0, 0, static_cast<LONG>(bufferSize.after.clientWidth),
            static_cast<LONG>(bufferSize.after.clientHeight)};

        // Start the Dear ImGui frame. Diagnostic isolation skips the whole frame build - the draw-list
        // work in the block below and the render/hash/present after it - while leaving the window
        // itself visible and its pacing untouched, so what is measured is this work rather than the
        // cost of the window existing.
        const bool buildOverlayFrame = !Isolation::Enabled(Isolation::kOverlayRender);
        if (!buildOverlayFrame) ++skippedOverlayFrames;
        if (buildOverlayFrame) {
            const auto newFrameStarted = std::chrono::steady_clock::now();
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();
            RuntimeStatusBar::Prepare(h_window, bigMapFrame);
            newFrameTotalMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - newFrameStarted).count();
        }
        // Image tracking is the longest stretch of work in this frame; pump before it so a hook
        // callback that arrived during the previous segment runs before the new one begins.
        if (!pump(maxBounds)) break;

        // Show a simple window that we create ourselves. We use a Begin/End pair to create a named window.
        const auto buildStarted = std::chrono::steady_clock::now();
        bool mapDrawnThisFrame = false, minimapDrawnThisFrame = false;
        if (buildOverlayFrame) {
            const auto frame = markerFrame;
            const auto capture = app.ReadCapturedFrame();
            if (anchorGameplay && navigating) {
                using namespace std::chrono;
                const auto now=steady_clock::now();
                const auto age=duration_cast<milliseconds>(now-capture->capturedAt);
                const auto gap=duration_cast<milliseconds>(capture->capturedAt-anchorCapture);
                const auto tick=duration_cast<milliseconds>(frameStart-anchorTick);
                const bool late=age>=120ms;
                if (anchorTick!=steady_clock::time_point{} &&
                    (late!=captureLate || gap>=120ms || tick>=100ms)) {
                    StructuredLogger::Record("info","anchor-preview","cadence",
                        "tickMs="+std::to_string(tick.count())+" captureAgeMs="+std::to_string(age.count())+
                        " captureGapMs="+std::to_string(gap.count())+" frame="+std::to_string(capture->frameId));
                }
                anchorTick=frameStart;
                anchorCapture=capture->capturedAt;
                captureLate=late;
            }
            auto captureReadTrace = FrameStorage::Observe(capture->image.Storage(), FrameStorage::ReaderRole::Renderer, capture->frameId);
            const auto visibility = app.ReadOverlayVisibility();
            ++renderedFrames;
            if (frame->frameId != lastObservedFrame) { ++observedFrames; lastObservedFrame = frame->frameId; }
            if (capture->frameId != lastCapturedFrame) { ++capturedFrames; lastCapturedFrame = capture->frameId; }
            if (frameStart - motionReportAt >= std::chrono::seconds(2)) {
                const double seconds = std::chrono::duration<double>(frameStart - motionReportAt).count();
                const auto markers = DrawItemOnMinMap::TakeMarkerRenderStats();
                const auto mapMarkers = DrawMarkerInteraction::TakeMapRenderStats();
                // The three status switches as one instant, so a reading of the log never combines values
                // that were true at different moments.
                const auto statusSwitches = RuntimeStatus::Snapshot();
                Diagnostics::Record("overlay-motion", "renderFps=" + std::to_string(renderedFrames / seconds) +
                    " sourceFps=" + std::to_string(observedFrames / seconds) +
                    " captureFps=" + std::to_string(capturedFrames / seconds) + " mode=image-anchored" +
                    " attachedFps=" + std::to_string(attachedFrames / seconds) +
                    " heldMinimapFrames=" + std::to_string(heldMinimapFrames) +
                    " readoutProjectionFrames=" + std::to_string(readoutProjectionFrames) +
                    " visualProjectionFrames=" + std::to_string(visualProjectionFrames) +
                    " trackingMisses=" + std::to_string(trackingMisses) +
                    " captureAgeMs=" + std::to_string(capture->frameId ? std::chrono::duration_cast<std::chrono::milliseconds>(
                        frameStart - capture->capturedAt).count() : -1) +
                    " sourceAgeMs=" + std::to_string(frame->frameId ? std::chrono::duration_cast<std::chrono::milliseconds>(
                        frameStart - frame->capturedAt).count() : -1) +
                    " sourceDisplayExpires=0 sourceInteractionMaximumAgeMs=" + std::to_string(frame->maximumAge.count()) +
                    " visibilityAgeMs=" + std::to_string(visibility->frameId ? std::chrono::duration_cast<std::chrono::milliseconds>(
                        frameStart - visibility->capturedAt).count() : -1) +
                    " visibilityHealthAgeMs=" + std::to_string(visibility->frameId ? std::chrono::duration_cast<std::chrono::milliseconds>(
                        frameStart - visibility->processedAt).count() : -1) +
                    " visibilityHealthTimeoutMs=" + std::to_string(visibility->maximumAge.count()) +
                    " sourceFrame=" + std::to_string(frame->frameId) +
                    " visibilityFrame=" + std::to_string(visibility->frameId) +
                    " visibilitySinceFrame=" + std::to_string(visibility->visibleSinceFrame) +
                    " visibilityMap=" + std::to_string(visibility->mapVisible) +
                    " sourceMap=" + std::to_string(frame->mapVisible) +
                    " sourceReliable=" + std::to_string(frame->mapMotion.reliable) +
                    " mapRequestedFrames=" + std::to_string(mapRequestedFrames) +
                    " mapAttachedFrames=" + std::to_string(mapAttachedFrames) +
                    " mapStaleFrames=" + std::to_string(mapStaleFrames) +
                    " mapContextRejectedFrames=" + std::to_string(mapContextRejectedFrames) +
                    " mapVisibilityRejectedFrames=" + std::to_string(mapVisibilityRejectedFrames) +
                    " mapAttachRejectedFrames=" + std::to_string(mapAttachRejectedFrames) +
                    " minimapRequestedFrames=" + std::to_string(minimapRequestedFrames) +
                    " minimapAttachedFrames=" + std::to_string(minimapAttachedFrames) +
                    " minimapHeldFrames=" + std::to_string(minimapHeldFrames) +
                    " minimapStaleFrames=" + std::to_string(minimapStaleFrames) +
                    " minimapContextRejectedFrames=" + std::to_string(minimapContextRejectedFrames) +
                    " minimapVisibilityRejectedFrames=" + std::to_string(minimapVisibilityRejectedFrames) +
                    " minimapAttachRejectedFrames=" + std::to_string(minimapAttachRejectedFrames) +
                    " inputGapMs=" + std::to_string(attachedGapMs()) +
                    " boundsMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(maxBounds).count()) +
                    " trackMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(maxTrack).count()) +
                    " motionMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(maxMotion).count()) +
                    " presentMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(maxPresent).count()) +
                    " waitMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(maxWait).count()) +
                    " presentSkipped=" + std::to_string(skippedPresents) +
                    " windowHidden=" + std::to_string(overlayWindowHidden ? 1 : 0) +
                    " hiddenByDiagnostic=" + std::to_string(ImGuiOverWindows::KeepWindowHidden() ? 1 : 0) +
                    " presentHeld=" + std::to_string(heldPresents) +
                    " holdDiagnostic=" + std::to_string(ImGuiOverWindows::HoldPresentEnabled() ? 1 : 0) +
                    " overlayRenderSkipped=" + std::to_string(skippedOverlayFrames) +
                    // The window and buffer the frame above was drawn into, so the small-overlay
                    // experiment can be told apart from the full-client one in the same log.
                    " overlayMode=" + std::string(miniOverlay ? "mini" : "full") +
                    " queueLimit=" + std::to_string(UsingCompositionPresentation() ? g_compositionQueue.Limit() : 0u) +
                    " statusBarEnabled=" + std::to_string(statusSwitches.statusBarEnabled ? 1 : 0) +
                    " mapStatusBarEnabled=" + std::to_string(statusSwitches.mapStatusBarEnabled ? 1 : 0) +
                    " statusBallEnabled=" + std::to_string(statusSwitches.statusBallEnabled ? 1 : 0) +
                    " overlayForcedFull=" + std::to_string(forceFullOverlay ? 1 : 0) +
                    " overlayWidth=" + std::to_string(bufferSize.after.clientWidth) +
                    " overlayHeight=" + std::to_string(bufferSize.after.clientHeight) +
                    " backBufferWidth=" + std::to_string(bufferSize.after.bufferWidth) +
                    " backBufferHeight=" + std::to_string(bufferSize.after.bufferHeight) +
                    // Per-segment millisecond averages for this thread's own frame, so a split can
                    // name the expensive segment instead of the whole loop.
                    " segSyncMs=" + std::to_string(syncCalls ? syncTotalMs / syncCalls : 0.0) +
                    " segNewFrameMs=" + std::to_string(renderCalls ? newFrameTotalMs / renderCalls : 0.0) +
                    " segBuildMs=" + std::to_string(renderCalls ? buildTotalMs / renderCalls : 0.0) +
                    " segRenderMs=" + std::to_string(renderCalls ? renderTotalMs / renderCalls : 0.0) +
                    " segHashMs=" + std::to_string(hashCalls ? hashTotalMs / hashCalls : 0.0) +
                    " segPresentMs=" + std::to_string(presentCalls ? presentTotalMs / presentCalls : 0.0) +
                    " segPresents=" + std::to_string(presentCalls) +
                    // Minimap marker drawing, from DrawItemsOnMinMap's own accumulators. The two
                    // counts are per-draw averages and markerDraws is how many draws they cover;
                    // markerTextureLookupMs is charged by DrawIcon, so it is a part of markerDrawMs.
                    " markerCount=" + std::to_string(markers.draws ? static_cast<double>(markers.candidates) / markers.draws : 0.0) +
                    " markerGroupCount=" + std::to_string(markers.draws ? static_cast<double>(markers.drawnIcons) / markers.draws : 0.0) +
                    " markerSkippedCompleted=" + std::to_string(markers.draws ? static_cast<double>(markers.skippedCompleted) / markers.draws : 0.0) +
                    " markerDrawMs=" + std::to_string(markers.draws ? markers.drawMs / markers.draws : 0.0) +
                    " markerLayoutMs=" + std::to_string(markers.draws ? markers.layoutMs / markers.draws : 0.0) +
                    " markerTextureLookupMs=" + std::to_string(markers.draws ? markers.textureLookupMs / markers.draws : 0.0) +
                    " markerDraws=" + std::to_string(markers.draws) +
                    " mapMarkerFrames=" + std::to_string(mapMarkers.frames) +
                    " mapMarkerCount=" + std::to_string(mapMarkers.frames ? static_cast<double>(mapMarkers.markers) / mapMarkers.frames : 0.0) +
                    " mapMarkerGroups=" + std::to_string(mapMarkers.frames ? static_cast<double>(mapMarkers.groups) / mapMarkers.frames : 0.0) +
                    " mapCompletionQueries=" + std::to_string(mapMarkers.completionQueries) +
                    " mapCompletionReadMs=" + std::to_string(mapMarkers.frames ? mapMarkers.completionReadMs / mapMarkers.frames : 0.0) +
                    " mapCompletionLookupMs=" + std::to_string(mapMarkers.frames ? mapMarkers.completionLookupMs / mapMarkers.frames : 0.0) +
                    " mapLayoutMs=" + std::to_string(mapMarkers.frames ? mapMarkers.layoutMs / mapMarkers.frames : 0.0) +
                    " mapIconsMs=" + std::to_string(mapMarkers.frames ? mapMarkers.iconsMs / mapMarkers.frames : 0.0) +
                    " mapBuildMs=" + std::to_string(mapMarkers.frames ? mapMarkers.totalMs / mapMarkers.frames : 0.0) +
                    " mapBuildMaxMs=" + std::to_string(mapMarkers.maxTotalMs) +
                    " mouseHookIsolation=" + std::to_string(Isolation::Enabled(Isolation::kMarkerMouseHook)) +
                    " hooks=" + DrawMarkerInteraction::HookState());
                motionReportAt = frameStart; renderedFrames = observedFrames = capturedFrames = 0;
                attachedFrames = trackingMisses = 0; heldMinimapFrames = 0; skippedPresents = 0; heldPresents = 0; skippedOverlayFrames = 0;
                readoutProjectionFrames = 0;
                visualProjectionFrames = 0;
                mapRequestedFrames = mapAttachedFrames = mapStaleFrames = mapContextRejectedFrames =
                    mapVisibilityRejectedFrames = mapAttachRejectedFrames = 0;
                minimapRequestedFrames = minimapAttachedFrames = minimapHeldFrames = minimapStaleFrames =
                    minimapContextRejectedFrames = minimapVisibilityRejectedFrames = minimapAttachRejectedFrames = 0;
                syncTotalMs = newFrameTotalMs = buildTotalMs = renderTotalMs = hashTotalMs = presentTotalMs = 0;
                syncCalls = renderCalls = hashCalls = presentCalls = 0;
                maxBounds = maxTrack = maxPresent = maxWait = maxMotion = SegmentDuration::zero();
            }
            bool drewMap = false, drewMinimap = false;
            bool mapEligible = false, minimapEligible = false;
            PresentedOverlayFrame presented{frame, {}, false, false, frameStart};
            presented.capture = capture;
            const bool sourceFresh = frame->Drawable() && frame->geometryRevision==GameCaptureTarget::Revision() && capture->geometryRevision==frame->geometryRevision;
            if (frame->mapVisible) ++mapRequestedFrames;
            if (frame->minimapVisible) ++minimapRequestedFrames;
            if (sourceFresh && DrawItemBase::IsMarkerDisplayContext(h_window) &&
                frame->clientRect.right == GameRect.right && frame->clientRect.bottom == GameRect.bottom) {
                if (frame->mapVisible && visibility->AllowsMap(frame->frameId)) {
                    mapEligible = true;
                    OverlayScreenTransform motion;
                    const auto motionStarted = std::chrono::steady_clock::now();
                    const bool attached = mapMotion.Update(frame, *capture, motion);
                    maxMotion = std::max(maxMotion, std::chrono::steady_clock::now() - motionStarted);
                    if (attached) {
                        presented.motion = motion;
                        presented.mapVisible = true;
                        DrawRouteOnMap::DrawRoute(frame->mapRoutes, frame->viewportScene, motion, GameRect);
                        DrawItemOnGameMap::DrawItemsOnGameMap(GameRect, h_window, frame->mapMarkers, motion, &presented);
                        drewMap = true;
                        presented.motion = motion;
                        ++attachedFrames;
                        ++mapAttachedFrames;
                    } else { ++trackingMisses; ++mapAttachRejectedFrames; }
                }
                else if (frame->minimapVisible && visibility->AllowsMinimap(frame->frameId)) {
                    minimapEligible = true;
                    const auto motionStarted = std::chrono::steady_clock::now();
                    const auto display = minimapDisplay.Update(frame, *capture, visibility->visibleSinceFrame, motionStarted);
                    const bool attached = display.Attached();
                    const auto& motion = display.motion;
                    if (display.Projected()) {
                        ++visualProjectionFrames;
                        if (motionStarted - lastVisualProjectionReport >= std::chrono::seconds(1)) {
                            lastVisualProjectionReport = motionStarted;
                            const auto& counts = minimapMotion.LastAnchorCounts();
                            Diagnostics::Record("minimap-overlay-placement", std::string("method=surf-projection stage=") +
                                minimapMotion.LastFailure() + " sourceFrame=" + std::to_string(frame->frameId) +
                                " captureFrame=" + std::to_string(capture->frameId) +
                                " fixFrame=" + std::to_string(frame->minimapVisual.fixFrameId) +
                                " referenceFrame=" + std::to_string(frame->minimapVisual.referenceFrame) +
                                " fixAgeMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                    motionStarted - frame->minimapVisual.capturedAt).count()) +
                                " markers=" + std::to_string(frame->minimapMarkers.markers.size()) +
                                " anchorPixels=" + std::to_string(counts.pixels) +
                                " anchorCorners=" + std::to_string(counts.corners) +
                                " anchorPatches=" + std::to_string(counts.patches) + " displayOnly=1");
                        }
                    }
                    if (attached && minimapMotion.UsedReadoutProjection()) {
                        ++readoutProjectionFrames;
                        const auto at = std::chrono::steady_clock::now();
                        if (at - lastReadoutProjectionReport >= std::chrono::seconds(1)) {
                            lastReadoutProjectionReport = at;
                            Diagnostics::Record("minimap-overlay-placement", "method=readout-projection sourceFrame=" +
                                std::to_string(frame->frameId) + " captureFrame=" + std::to_string(capture->frameId) +
                                " fixFrame=" + std::to_string(frame->minimapReadout.fixFrameId) + " fixAgeMs=" +
                                std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                    at - frame->minimapReadout.capturedAt).count()) +
                                " displayMode=" + std::string("direct") +
                                " displayOffsetPx=" + std::to_string(motion.offset.x) + "," + std::to_string(motion.offset.y));
                        }
                    }
                    if (attached && (minimapMotion.RecoveredFreshSource() || minimapMotion.RecoveredRecentCapture()))
                        Diagnostics::Record("minimap-overlay-recovered", std::string("method=") +
                            (minimapMotion.RecoveredRecentCapture() ? "recent-capture" : "fresh-source") + " sourceFrame=" +
                            std::to_string(frame->frameId) + " captureFrame=" + std::to_string(capture->frameId) +
                            " steadyMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now().time_since_epoch()).count()));
                    maxMotion = std::max(maxMotion, std::chrono::steady_clock::now() - motionStarted);
                    const auto motionNow = std::chrono::steady_clock::now();
                    if (display.Visible()) {
                        const auto& useMotion = display.motion;
                        DrawRouteOnMinMap::DrawRoute(frame->minimapRoutes, frame->playerScene, useMotion,
                            frame->minimapMarkers.center, frame->minimapMarkers.radius);
                        DrawItemOnMinMap::DrawItemsOnMinMap(GameRect, frame->minimapMarkers, useMotion, placement);
                        DrawRouteOnMinMap::DrawFreeMarkers(frame->minimapFreeMarkers,frame->playerScene,useMotion,
                            frame->minimapMarkers.center,frame->minimapMarkers.radius);
                        if (navigating && attached)
                            anchorDrawn=direction.Draw(*frame, *capture, useMotion, anchorView,directionPlayer,directionMode,trace);
                        drewMinimap = true;
                        // PresentedOverlayFrame is also used for hotkeys and route proximity.
                        // Display-only positions never turn those inputs on.
                        presented.minimapVisible = display.Interactive();
                        presented.motion = useMotion;
                        if (attached) {
                            ++minimapAttachedFrames;
                            ++attachedFrames;
                        } else if (!display.Projected()) { ++heldMinimapFrames; ++minimapHeldFrames; }
                    } else {
                        ++minimapAttachRejectedFrames;
                        ++trackingMisses;
                        ++minimapDropFrames;
                        if (minimapDropStarted == std::chrono::steady_clock::time_point{}) {
                            minimapDropStarted = motionNow;
                            Diagnostics::Record("minimap-overlay-gap-start", std::string("stage=") + minimapMotion.LastFailure() +
                                " sourceFrame=" + std::to_string(frame->frameId) + " captureFrame=" + std::to_string(capture->frameId) +
                                " steadyMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(motionNow.time_since_epoch()).count()));
                        }
                        // An unattached frame draws neither markers nor route.  This is the only
                        // record of that (the marker-count record is gated on the screenshot
                        // opt-in), and it is what separates "the overlay blinked" from "the
                        // marker set changed".
                        static auto lastDropReport = std::chrono::steady_clock::time_point{};
                        const auto dropNow = std::chrono::steady_clock::now();
                        if (dropNow - lastDropReport >= std::chrono::seconds(1)) {
                            lastDropReport = dropNow;
                            // Which condition failed decides the fix: "reliable" is the recovery state
                            // (PublishOverlayFrame ties it to CoordinateLockState::Tracking), so a false
                            // here means the localizer, not the tracker.  The rest is the tracker.
                            Diagnostics::Record("minimap-overlay-drop", std::string("reason=no-attach stage=") +
                                minimapMotion.LastFailure() + " frame=" +
                                std::to_string(frame->frameId) + " captureFrame=" + std::to_string(capture->frameId) +
                                " steadyMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(dropNow.time_since_epoch()).count()) +
                                " misses=" + std::to_string(trackingMisses) +
                                " reliable=" + std::to_string(frame->minimapMotion.reliable) +
                                " visualProof=" + std::to_string(frame->minimapVisual.active) +
                                " fixFrame=" + std::to_string(frame->positionFrameId) +
                                " scene=" + std::to_string(frame->playerScene) +
                                " ownFrame=" + std::to_string(frame->frameId >= capture->frameId) +
                                " frameAgeMs=" + std::to_string(static_cast<long long>(
                                    std::chrono::duration<double, std::milli>(dropNow - frame->capturedAt).count())) +
                                " captureAgeMs=" + std::to_string(static_cast<long long>(
                                    std::chrono::duration<double, std::milli>(dropNow - capture->capturedAt).count())) +
                                " posePixelsPerUnit=" + std::to_string(frame->minimapMotion.pixelsPerUnit));
                        }
                    }
                }
                else if (frame->mapVisible) ++mapVisibilityRejectedFrames;
                else if (frame->minimapVisible) ++minimapVisibilityRejectedFrames;
            }
            else if (frame->mapVisible) {
                if (!sourceFresh) ++mapStaleFrames;
                else ++mapContextRejectedFrames;
            }
            else if (frame->minimapVisible) {
                if (!sourceFresh) ++minimapStaleFrames;
                else ++minimapContextRejectedFrames;
            }
            if (!mapEligible) mapMotion.Reset();
            if (minimapDropStarted != std::chrono::steady_clock::time_point{} && (drewMinimap || !minimapEligible)) {
                Diagnostics::Record("minimap-overlay-gap-end", std::string("reason=") +
                    (drewMinimap ? (presented.minimapVisible ? "attached" : "surf-projection") : "context-ineligible") +
                    " frames=" + std::to_string(minimapDropFrames) +
                    " durationMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - minimapDropStarted).count()));
                minimapDropStarted = {}; minimapDropFrames = 0;
            }
            // UI visibility is independent of the publisher's layout authorization.
            // Count the full absence until an actual draw, including ineligible frames.
            const bool minimapExpected = !visibility->mapVisible && App::MinimapMarkersEnabled() &&
                visibility->Fresh() && visibility->minimapVisible && DrawItemBase::IsMarkerDisplayContext(h_window);
            const auto visibleGapEvent = minimapVisibleGap.Observe(minimapExpected, drewMinimap,
                std::chrono::steady_clock::now());
            if (visibleGapEvent != OverlayVisibilityGap::Event::None) {
                const char* action = visibleGapEvent == OverlayVisibilityGap::Event::Started ? "start" :
                    visibleGapEvent == OverlayVisibilityGap::Event::Recovered ? "recovered" : "context-closed";
                Diagnostics::Record("minimap-visible-gap", std::string("action=") + action +
                    " durationMs=" + std::to_string(minimapVisibleGap.DurationMs()) +
                    " frames=" + std::to_string(minimapVisibleGap.Frames()) +
                    " eligible=" + std::to_string(minimapEligible) + " sourceFresh=" + std::to_string(sourceFresh) +
                    " authorized=" + std::to_string(frame->minimapMotion.reliable) +
                    " fixFrame=" + std::to_string(frame->positionFrameId) +
                    " steadyMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count()));
            }
            if (!drewMap) DrawMarkerInteraction::Clear();
            DrawMarkerInteraction::DrawMapToolsLauncher(GameRect, h_window);
            // Hand-drawing is one press one point, so it is polled here rather than from a thread
            // of its own: there is no two-endpoint state to keep between presses any more.
            app.PollHandDrawnRoute();
            // A missing overlay frame cannot revoke the reader's candidate list.
            // Scene/profile changes and explicit invalidations clear it at source.
            if (!minimapEligible) minimapDisplay.Reset();
            presented.mapVisible = drewMap;
            app.PublishPresentedOverlay(std::move(presented));
            // Two independent switches, each drawn on its own say-so: the bar wherever the window can
            // hold it (it draws nothing when the player has it off), the ball only while the minimap is
            // the state - so neither outlives the HUD it belongs to.
            const auto statusNow = RuntimeStatus::Snapshot();
            if (statusNow.statusBallEnabled && frame->minimapVisible) {
                // Placed from the HUD's nominal minimap rectangle rather than from the frame's last known
                // circle: only that one describes where the minimap is before the first localization. Its
                // radius follows the client width like the marker radius does, so it stays proportionate
                // at every resolution and DPI, and the corner it sits in is inside the padding the window
                // already has.
                const auto minimap = ScreenCoordinate::SpecifyScreenCoordinate(GameRect, hud::kMinimap);
                const float ball = 10.56f * OverlayUiScale::Frame(OverlayUiScale::Part::StatusBall);
                RuntimeStatusBar::DrawCompact(
                    static_cast<float>(std::max(minimap.leftPoint.x, minimap.rightPoint.x)) - ball,
                    static_cast<float>(std::max(minimap.topPoint.y, minimap.bottomPoint.y)) - ball, ball);
            }
            RuntimeStatusBar::Draw(h_window);
            //DrawPiPWindows::DrawImgui();
            Notification::DrawInfo();
            //Debug::DebugWindow(io,app);
            DrawOverlayDiagnosticsProbe();
            mapDrawnThisFrame = drewMap;
            minimapDrawnThisFrame = drewMinimap;
            buildTotalMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - buildStarted).count();
        }

        // Rendering
        if (!pump(maxTrack)) break;
        const auto renderStarted = std::chrono::steady_clock::now();
        // Skipped together with the frame build, because ImGui requires the calls to be paired.
        if (buildOverlayFrame) ImGui::Render();
        ImDrawData* drawData = ImGui::GetDrawData();
        // The mini window shows one region of the same client-space drawing. Naming that region
        // through DisplayPos is not available here: this ImGui hardcodes the main viewport's position
        // to the origin, so every draw list's clip rectangle is built from (0,0) while the DX11
        // backend subtracts DisplayPos from it - a non-zero offset would scissor against the wrong
        // rectangle. Moving the vertices keeps the viewport contract intact: the clip rectangles
        // already describe the window, and the drawing is simply shifted into it. ImGui resets these
        // buffers at the start of every frame, so the shift is never cumulative.
        if (miniOverlay && drawData != nullptr) {
            const float offsetX = static_cast<float>(-miniClient.left);
            const float offsetY = static_cast<float>(-miniClient.top);
            for (int list = 0; list < drawData->CmdListsCount; ++list) {
                ImDrawList* commands = drawData->CmdLists[list];
                for (int vertex = 0; vertex < commands->VtxBuffer.Size; ++vertex) {
                    commands->VtxBuffer.Data[vertex].pos.x += offsetX;
                    commands->VtxBuffer.Data[vertex].pos.y += offsetY;
                }
            }
        }
        if (!minimapDrawnThisFrame) placement.Reset();
        const bool passiveMinimap = miniOverlay && minimapDrawnThisFrame && !mapDrawnThisFrame;
        if (UsingCompositionPresentation())
            g_compositionQueue.Update(passiveMinimap, ApplyCompositionQueueLimit);

        // Include badges, routes and status changes even when the icon positions were reused.
        const bool hasContent = drawData != nullptr && drawData->TotalVtxCount > 0;
        const auto hashStarted = std::chrono::steady_clock::now();
        const std::uint64_t contentHash = HashOverlayDrawData(drawData);
        hashTotalMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - hashStarted).count();
        ++hashCalls;
        renderTotalMs += std::chrono::duration<double, std::milli>(hashStarted - renderStarted).count();
        ++renderCalls;
        consecutiveEmptyFrames = hasContent ? 0 : consecutiveEmptyFrames + 1;

        // The diagnostic switch drives the window itself, never the work behind it. Forcing the window
        // hidden leaves capture, tracking, the draw-list build and the present exactly as they are, so
        // a frame-rate comparison against a normal session isolates what the visible window costs.
        const bool diagnosticHidden = ImGuiOverWindows::KeepWindowHidden();
        if (diagnosticHidden) {
            const bool wasVisible = !overlayWindowHidden;
            if (wasVisible) {
                ::ShowWindow(overWindowsHwnd, SW_HIDE);
                overlayWindowHidden = true;
                hasPresented = false;
                Diagnostics::Record("overlay-window-visibility", "visible=0 reason=diagnostic-hidden");
            }
        }
        else if (!holdThisFrame && hasContent && overlayWindowHidden) {
            ::ShowWindow(overWindowsHwnd, SW_SHOWNOACTIVATE);
            overlayWindowHidden = false;
            hasPresented = false; // The surface has to be filled again.
            Diagnostics::Record("overlay-window-visibility", "visible=1 reason=content");
        }
        else if (!holdThisFrame && !hadMarkersRequested && !overlayWindowHidden &&
            OverlayPacing::ShouldHideIdleOverlay(consecutiveEmptyFrames)) {
            // The idle hide only fires when this frame and the previous one needed no markers. Using
            // the vertex count alone would also hide a held frame, which would take the window back out
            // of the composition and defeat the diagnostic.
            ::ShowWindow(overWindowsHwnd, SW_HIDE);
            overlayWindowHidden = true;
            Diagnostics::Record("overlay-window-visibility", "visible=0 reason=idle");
        }

        // A back buffer that was just recreated has undefined content, so the frame has to be drawn even
        // when the overlay's own content did not change. A held frame is the diagnostic exception: its
        // whole point is that the compositor keeps showing the previous surface.
        const bool surfaceRecreated = bufferSize.resizeAttempted && SUCCEEDED(bufferSize.resizeResult);
        double framePresentMs=0;
        if (buildOverlayFrame && !holdThisFrame && (surfaceRecreated ||
            OverlayPacing::ShouldPresentFrame(contentHash, lastPresentedHash, hasPresented, !overlayWindowHidden,
                !diagnosticHidden && !hasContent))) {
            const float clear_color_with_alpha[4] = { clear_color.x * clear_color.w, clear_color.y * clear_color.w, clear_color.z * clear_color.w, clear_color.w };
            g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
            // The clear colour is fully transparent and black is the colorkey, so every pixel the draw
            // data does not cover is transparent either way. Diagnostic isolation measures what the
            // full-screen clear costs on its own.
            if (!Isolation::Enabled(Isolation::kOverlayClear))
                g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_color_with_alpha);
            const auto presentStarted = std::chrono::steady_clock::now();
            ImGui_ImplDX11_RenderDrawData(drawData);

            // Present（DirectComposition 在初始化绑定交换链时已 Commit，每帧 Present 自动通知 DWM，无需重复 Commit 或重建 RTV）
            const UINT interval = OverlayPacing::PresentInterval(UsingCompositionPresentation(), passiveMinimap);
            HRESULT hr = g_pSwapChain->Present(interval, 0);
            framePresentMs=std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - presentStarted).count();
            presentTotalMs += framePresentMs;
            ++presentCalls;
            g_SwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);
            RecordOverlayFrameDiagnostics(overWindowsHwnd, hr, bufferSize.after);
            if (FAILED(hr)) {
                Diagnostics::Record("overlay-device-error", "presentation failed; session restart required");
                stopFlag = true;
                break;
            }
            lastPresentedHash = contentHash;
            hasPresented = true;
            lastPresentedMap = mapDrawnThisFrame;
        }
        else {
            // The last surface stays on screen, so there is nothing to repaint.
            ++skippedPresents;
            if (holdThisFrame) ++heldPresents;
        }

        const auto anchorEnd=std::chrono::steady_clock::now();
        anchorReadout.Draw(trace);
        if (auto report=anchorReadout.Report(anchorEnd); !report.empty())
            StructuredLogger::Record("info","anchor-preview","xyz",std::move(report));
        if (anchorPacing.Fast(anchorDrawn && !holdThisFrame,frameStart,anchorEnd))
            framePeriod=std::min(framePeriod,OverlayPacing::kRouteCanvasFramePeriod);
        if (anchorGameplay && navigating && anchorEnd-frameStart>=std::chrono::milliseconds(80)) {
            StructuredLogger::Record("info","anchor-preview","slow-frame",
                "workMs="+std::to_string(std::chrono::duration<double,std::milli>(anchorEnd-frameStart).count())+
                " presentMs="+std::to_string(framePresentMs)+" resize="+std::to_string(surfaceRecreated)+
                " anchor="+std::to_string(anchorDrawn));
        }
        // Keep fractional milliseconds and include rendering cost in pacing. The wait keeps servicing
        // queued input so this thread's hooks are never deferred for the rest of the frame.
        beginWait();
        if (!framePacer.WaitUntil(frameStart + framePeriod, pumpDuringWait)) break;
    }

    return 0;
}

// Helper functions

namespace {
/// Reports which composition step failed with its HRESULT. Without this a fallback says only that
/// something did not work, which is not actionable: the first attempt reported hr=0, the value of the
/// swap chain creation that had actually succeeded, and hid the real failure.
bool ReportCompositionStep(const char* step, HRESULT result)
{
    if (SUCCEEDED(result)) return true;
    Diagnostics::Record("overlay-presentation",
        std::string("mode=layered-colorkey reason=composition-step-failed step=") + step +
        " hr=" + std::to_string(static_cast<long>(result)));
    return false;
}

/// Binds whatever the composition path needs after the swap chain exists: a render target view for the
/// current buffer, a composition device, and a visual for it.
bool CreateCompositionPresentation(HWND hWnd)
{
    IDXGIDevice* dxgiDevice = nullptr;
    if (!ReportCompositionStep("query-dxgi-device",
        g_pd3dDevice->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) || dxgiDevice == nullptr) return false;
    g_compositionQueue = {};
    g_compositionQueue.Update(false, ApplyCompositionQueueLimit);
    const HRESULT deviceResult = ::DCompositionCreateDevice(dxgiDevice, IID_PPV_ARGS(&g_compositionDevice));
    dxgiDevice->Release();
    if (!ReportCompositionStep("create-composition-device", deviceResult) || g_compositionDevice == nullptr) {
        g_compositionDevice = nullptr;
        return false;
    }
    if (!AcquireCompositionBackBufferView()) return false;
    if (!ReportCompositionStep("create-target-for-hwnd",
        g_compositionDevice->CreateTargetForHwnd(hWnd, TRUE, &g_compositionTarget))) return false;
    if (!ReportCompositionStep("create-visual",
        g_compositionDevice->CreateVisual(&g_compositionVisual))) return false;
    if (!ReportCompositionStep("set-content",
        g_compositionVisual->SetContent(g_pSwapChain))) return false;
    if (!ReportCompositionStep("set-root",
        g_compositionTarget->SetRoot(g_compositionVisual))) return false;
    if (!ReportCompositionStep("commit", g_compositionDevice->Commit())) return false;
    return true;
}
}

/// Takes the render target view of the buffer a flip-model chain will present from next.
///
/// Only buffer 0 is ever requested, and the previous view is released first. Acquiring a view for every
/// buffer index looks like the obvious way to follow a rotating chain, but it is not how DXGI exposes
/// one: GetBuffer(1) answered E_INVALIDARG on the first attempt, which sent the whole overlay back to
/// the colorkey path while still looking like a working session.
bool AcquireCompositionBackBufferView()
{
    if (g_pSwapChain == nullptr || g_pd3dDevice == nullptr) {
        Diagnostics::Record("overlay-presentation", "mode=layered-colorkey reason=no-swap-chain-for-view");
        return false;
    }
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
    // Unbind before releasing: a view still bound to the context cannot be released cleanly.
    if (g_pd3dDeviceContext) g_pd3dDeviceContext->OMSetRenderTargets(0, nullptr, nullptr);
    ID3D11Texture2D* buffer = nullptr;
    const HRESULT bufferResult = g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&buffer));
    if (FAILED(bufferResult) || buffer == nullptr) {
        Diagnostics::Record("overlay-presentation", "mode=layered-colorkey reason=get-buffer-failed hr=" +
            std::to_string(static_cast<long>(bufferResult)));
        return false;
    }
    const HRESULT viewResult = g_pd3dDevice->CreateRenderTargetView(buffer, nullptr, &g_mainRenderTargetView);
    buffer->Release();
    if (FAILED(viewResult) || g_mainRenderTargetView == nullptr) {
        Diagnostics::Record("overlay-presentation", "mode=layered-colorkey reason=create-view-failed hr=" +
            std::to_string(static_cast<long>(viewResult)));
        return false;
    }
    return true;
}

bool CreateDeviceD3D(HWND hWnd, bool allowComposition)
{
    // One device for both paths. D3D11_CREATE_DEVICE_BGRA_SUPPORT is only strictly required by the
    // composition path, but it costs nothing and keeps a single device creation to reason about.
    UINT createDeviceFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL featureLevelArray[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0, };
    HRESULT res = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, createDeviceFlags,
        featureLevelArray, 2, D3D11_SDK_VERSION, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res == DXGI_ERROR_UNSUPPORTED) // Try high-performance WARP software driver if hardware is not available.
        res = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, createDeviceFlags,
            featureLevelArray, 2, D3D11_SDK_VERSION, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res != S_OK || g_pd3dDevice == nullptr) return false;

    IDXGIDevice* dxgiDevice = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory2* factory = nullptr;
    if (FAILED(g_pd3dDevice->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) ||
        FAILED(dxgiDevice->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
        if (dxgiDevice) dxgiDevice->Release();
        if (adapter) adapter->Release();
        if (factory) factory->Release();
        CleanupDeviceD3D();
        return false;
    }

    RECT client{};
    if (!GetClientRect(hWnd, &client) || client.right <= 0 || client.bottom <= 0) {
        dxgiDevice->Release(); adapter->Release(); factory->Release();
        CleanupDeviceD3D();
        return false;
    }

    if (allowComposition) {
        // 使用预乘 Alpha 与 FLIP_DISCARD（每帧全量清屏重绘，无需保留旧缓冲）
        DXGI_SWAP_CHAIN_DESC1 description{};
        description.Width = static_cast<UINT>(client.right);
        description.Height = static_cast<UINT>(client.bottom);
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        description.BufferCount = 2;
        description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        description.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        IDXGISwapChain1* compositionChain = nullptr;
        const HRESULT chainResult = factory->CreateSwapChainForComposition(g_pd3dDevice, &description,
            nullptr, &compositionChain);
        const bool started =
            SUCCEEDED(chainResult) && compositionChain != nullptr &&
            SUCCEEDED(compositionChain->QueryInterface(IID_PPV_ARGS(&g_pSwapChain))) && g_pSwapChain != nullptr &&
            CreateCompositionPresentation(hWnd);
        if (compositionChain != nullptr) compositionChain->Release();
        if (started) {
            dxgiDevice->Release(); adapter->Release(); factory->Release();
            Diagnostics::Record("overlay-presentation", "mode=composition swapEffect=flip-discard");
            return true;
        }
        // DirectComposition 初始化失败时完整清理并返回 false，由调用方重建不带 WS_EX_NOREDIRECTIONBITMAP 的窗口再回退
        dxgiDevice->Release(); adapter->Release(); factory->Release();
        CleanupDeviceD3D();
        Diagnostics::Record("overlay-presentation",
            "mode=layered-colorkey reason=composition-unavailable hr=" +
            std::to_string(static_cast<long>(chainResult)));
        return false;
    }

    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const HRESULT windowedResult = factory->CreateSwapChain(g_pd3dDevice, &sd, &g_pSwapChain);
    dxgiDevice->Release(); adapter->Release(); factory->Release();
    if (FAILED(windowedResult) || g_pSwapChain == nullptr) {
        CleanupDeviceD3D();
        return false;
    }
    Diagnostics::Record("overlay-presentation", "mode=layered-colorkey swapEffect=discard");

    if (!CreateRenderTarget()) {
        CleanupDeviceD3D();
        return false;
    }
    return true;
}

void CleanupDeviceD3D()
{
    // Cached views belong to this D3D device and cannot survive a recreation.
    DrawItemBase::itemsTextureData.clear();
    DrawItemBase::itemTextureIndex.clear();
    CleanupRenderTarget();
    if (g_compositionVisual) { g_compositionVisual->Release(); g_compositionVisual = nullptr; }
    if (g_compositionTarget) { g_compositionTarget->Release(); g_compositionTarget = nullptr; }
    if (g_compositionDevice) { g_compositionDevice->Release(); g_compositionDevice = nullptr; }
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

bool CreateRenderTarget()
{
    if (g_pSwapChain == nullptr || g_pd3dDevice == nullptr) return false;
    ID3D11Texture2D* pBackBuffer = nullptr;
    const HRESULT backBufferResult = g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
    if (FAILED(backBufferResult) || pBackBuffer == nullptr) return false;
    const HRESULT viewResult = g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr,
        &g_mainRenderTargetView);
    pBackBuffer->Release();
    return SUCCEEDED(viewResult) && g_mainRenderTargetView != nullptr;
}

void CleanupRenderTarget()
{
    // The composition path re-acquires this view every frame, so the plain release here is all either
    // path needs: there is no per-buffer array to keep in step.
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
}

// Forward declare message handler from imgui_impl_win32.cpp
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// Win32 message handler
// You can read the io.WantCaptureMouse, io.WantCaptureKeyboard flags to tell if dear imgui wants to use your inputs.
// - When io.WantCaptureMouse is true, do not dispatch mouse input data to your main application, or clear/overwrite your copy of the mouse data.
// - When io.WantCaptureKeyboard is true, do not dispatch keyboard input data to your main application, or clear/overwrite your copy of the keyboard data.
// Generally you may always pass all inputs to dear imgui, and hide them from your application based on those two flags.
LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{    
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

    switch (msg)
    {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED)
            return 0;
        g_ResizeWidth = (UINT)LOWORD(lParam); // Queue resize
        g_ResizeHeight = (UINT)HIWORD(lParam);
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) // Disable ALT application menu
            return 0;
        break;
    case WM_DESTROY:
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hWnd, msg, wParam, lParam);
}


