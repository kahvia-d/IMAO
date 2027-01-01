#pragma once
#include "Decode.h"
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>

namespace guide {

// 黑曜石测绘体系统一色板（与 C# GameToolsWindow 及 ImGui HUD 保持逐像素一致）
namespace obsidian {
inline constexpr COLORREF BgMain = RGB(0x13, 0x15, 0x19);
inline constexpr COLORREF BgRaised = RGB(0x18, 0x1B, 0x21);
inline constexpr COLORREF BgHover = RGB(0x20, 0x23, 0x2B);
inline constexpr COLORREF BgFooter = RGB(0x0D, 0x0F, 0x13);
inline constexpr COLORREF BgInput = RGB(0x0F, 0x11, 0x16);
inline constexpr COLORREF BgDimRow = RGB(0x15, 0x17, 0x1C);
inline constexpr COLORREF BgWarmWash = RGB(0x1E, 0x1B, 0x15);
inline constexpr COLORREF BgWarmHover = RGB(0x26, 0x22, 0x19);
inline constexpr COLORREF BorderWarmWash = RGB(0x4E, 0x43, 0x2D);
inline constexpr COLORREF BorderOuter = RGB(0x3D, 0x41, 0x4A);
inline constexpr COLORREF Hairline = RGB(0x24, 0x28, 0x30);
inline constexpr COLORREF HairlineStrong = RGB(0x34, 0x39, 0x44);
inline constexpr COLORREF IvoryPlate = RGB(0xEE, 0xEC, 0xE4);
inline constexpr COLORREF IvoryInk = RGB(0x13, 0x15, 0x19);
inline constexpr COLORREF IvorySub = RGB(0x4B, 0x4E, 0x56);
inline constexpr COLORREF Gold = RGB(0xDE, 0xC4, 0x86);
inline constexpr COLORREF GoldHighlight = RGB(0xEF, 0xE0, 0xB8);
inline constexpr COLORREF GoldPress = RGB(0xC6, 0xAB, 0x6C);
inline constexpr COLORREF InkPrimary = RGB(0xF1, 0xF0, 0xEB);
inline constexpr COLORREF InkSecondary = RGB(0xA4, 0xA8, 0xB2);
inline constexpr COLORREF InkMuted = RGB(0x6F, 0x74, 0x7F);
inline constexpr COLORREF DisabledInk = RGB(0x57, 0x5C, 0x67);
inline constexpr COLORREF KeycapFill = RGB(0xEA, 0xE8, 0xE0);
inline constexpr COLORREF KeycapInk = RGB(0x14, 0x16, 0x1A);
inline constexpr COLORREF ShoulderFill = RGB(0x20, 0x23, 0x2B);
inline constexpr COLORREF ShoulderBorder = RGB(0x45, 0x4A, 0x56);
inline constexpr COLORREF DangerBg = RGB(0x2A, 0x1A, 0x1F);
inline constexpr COLORREF DangerBorder = RGB(0x5C, 0x35, 0x40);
inline constexpr COLORREF DangerInk = RGB(0xEA, 0x9E, 0x98);
inline constexpr COLORREF SuccessBg = RGB(0x14, 0x2A, 0x24);
inline constexpr COLORREF SuccessInk = RGB(0x7E, 0xD4, 0xC0);
inline constexpr COLORREF IconTrayDark = RGB(0x1D, 0x20, 0x26);
inline constexpr COLORREF OverlayPill = RGB(0x10, 0x12, 0x17);
} // namespace obsidian

inline std::wstring Wide(const std::string& text) {
    if (text.empty()) return {};
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), nullptr, 0);
    if (!count) throw std::runtime_error("invalid UTF-8");
    std::wstring result(count, 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), result.data(), count);
    return result;
}

// 仅转换程序自带的手柄提示文案，路线名或核心返回的状态原文不得篡改。
struct PadButtons {
    bool playStation = false;
    std::wstring Format(std::wstring_view text) const {
        if (!playStation) return std::wstring(text);
        static constexpr std::pair<std::wstring_view, std::wstring_view> names[] = {
            {L"A", L"×"}, {L"B", L"○"}, {L"X", L"□"}, {L"Y", L"△"},
            {L"LB", L"L1"}, {L"RB", L"R1"}, {L"LT", L"L2"}, {L"RT", L"R2"}, {L"LS", L"L3"}, {L"RS", L"R3"},
            {L"Start", L"Options"}, {L"Back", L"Share / Create"}
        };
        std::wstring result;
        constexpr auto word = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_";
        for (size_t i = 0; i < text.size();) {
            const auto at = text.find_first_of(word, i);
            result.append(text.substr(i, at - i));
            if (at == text.npos) break;
            i = text.find_first_not_of(word, at);
            auto token = text.substr(at, i - at);
            for (const auto& [key, glyph] : names)
                if (key == token) { token = glyph; break; }
            result.append(token);
        }
        return result;
    }
};

// 线程局部 WIC 点位图标缓存：将本地真实 PNG 点位图标按小缩略图解码缓存，零文件句柄常驻。
class IconCache {
    ComPtr<IWICImagingFactory> factory;
    bool comOwned = false;
    bool attempted = false;
    std::unordered_map<std::wstring, Pixels> items;

    void EnsureFactory() {
        if (attempted) return;
        attempted = true;
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        comOwned = SUCCEEDED(hr);
        if (SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE) {
            CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        }
    }
public:
    ~IconCache() {
        items.clear();
        factory.Reset();
        if (comOwned) CoUninitialize();
    }
    const Pixels* Get(const std::string& utf8Path, UINT targetPixels = 40) {
        if (utf8Path.empty()) return nullptr;
        std::wstring widePath;
        try { widePath = Wide(utf8Path); } catch (...) { return nullptr; }
        const std::wstring key = widePath + L"#" + std::to_wstring(targetPixels);
        if (const auto it = items.find(key); it != items.end())
            return it->second ? &it->second : nullptr;
        if (items.size() >= 96) items.clear();
        EnsureFactory();
        Pixels decoded;
        if (factory) {
            try {
                fs::path file(widePath);
                if (fs::is_regular_file(file))
                    decoded = ReadImage(factory.Get(), Request{0, file, targetPixels, targetPixels, false});
            } catch (...) { decoded = {}; }
        }
        auto [it, _] = items.emplace(key, std::move(decoded));
        return it->second ? &it->second : nullptr;
    }
    static IconCache& ThreadLocal() {
        thread_local IconCache cache;
        return cache;
    }
};

struct Canvas {
    HDC dc;
    HBITMAP surface;
    HGDIOBJ original;
    BITMAPINFO spec{};
    void* bits{};
    int w, h;
    bool smoothText = false;

    Canvas(int width, int height) : dc(CreateCompatibleDC(nullptr)), w(width), h(height) {
        spec.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
        surface = CreateDIBSection(dc, &spec, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dc || !surface) {
            if (surface) DeleteObject(surface);
            if (dc) DeleteDC(dc);
            throw std::runtime_error("surface allocation failed");
        }
        original = SelectObject(dc, surface);
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, GetStockObject(NULL_PEN));
        SelectObject(dc, GetStockObject(DC_BRUSH));
    }
    ~Canvas() { SelectObject(dc, original); DeleteObject(surface); DeleteDC(dc); }
    Canvas(const Canvas&) = delete;

    // 仅对圆角四角做亚像素抗锯齿混合；遵循当前裁剪区，确保滚动视口不溢出。
    void Corners(RECT r, int radius, COLORREF color, bool outside = false) {
        RECT clip{}, bounds{0, 0, w, h};
        if (!GetClipBox(dc, &clip) || !IntersectRect(&clip, &bounds, &clip) || !IntersectRect(&clip, &r, &clip)) return;
        GdiFlush();
        auto tint = [&](int x, int y, int n) {
            if (!n || x < clip.left || y < clip.top || x >= clip.right || y >= clip.bottom) return;
            auto* p = static_cast<BYTE*>(bits) + 4 * (y * w + x);
            auto mix = [&](int old, int next) { return BYTE((old * (64 - n) + next * n + 32) / 64); };
            p[0] = mix(p[0], GetBValue(color));
            p[1] = mix(p[1], GetGValue(color));
            p[2] = mix(p[2], GetRValue(color));
        };
        const int rr = radius * radius * 256;
        for (int j = 0; j < radius; ++j) for (int i = 0; i < radius; ++i) {
            int n = 0;
            for (int y = j * 16 + 1; y < j * 16 + 16; y += 2)
                for (int x = i * 16 + 1; x < i * 16 + 16; x += 2) n += x * x + y * y <= rr;
            if (outside) n = 64 - n;
            const int l = r.left + radius - 1 - i, t = r.top + radius - 1 - j;
            const int right = r.right - radius + i, bottom = r.bottom - radius + j;
            tint(l, t, n); tint(right, t, n);
            tint(l, bottom, n); tint(right, bottom, n);
        }
    }

    void Box(RECT r, COLORREF color, int radius = 0) {
        radius = std::min<int>({radius, int(r.right - r.left) / 2, int(r.bottom - r.top) / 2});
        if (radius < 0 || r.right <= r.left || r.bottom <= r.top) return;
        SetDCBrushColor(dc, color);
        const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        auto fill = [&](RECT area) { FillRect(dc, &area, brush); };
        fill({r.left, r.top + radius, r.right, r.bottom - radius});
        if (!radius) return;
        fill({r.left + radius, r.top, r.right - radius, r.top + radius});
        fill({r.left + radius, r.bottom - radius, r.right - radius, r.bottom});
        Corners(r, radius, color);
    }

    // 精密 1px 描边微倒角框（黑曜石面板、卡片、输入框共用）
    void Frame(RECT r, COLORREF fill, COLORREF border, int radius = 4, int borderPx = 1) {
        if (r.right <= r.left || r.bottom <= r.top) return;
        Box(r, border, radius);
        const int b = std::max(1, borderPx);
        RECT inner{r.left + b, r.top + b, r.right - b, r.bottom - b};
        if (inner.right > inner.left && inner.bottom > inner.top)
            Box(inner, fill, std::max(0, radius - b));
    }

    void Rule(int x1, int y1, int x2, int y2, COLORREF color) {
        RECT r{x1, y1, std::max(x1 + 1, x2), std::max(y1 + 1, y2)};
        Box(r, color, 0);
    }

    // 四点菱形刻度 ◆
    void Diamond(int cx, int cy, int half, COLORREF color) {
        const int h = std::max(2, half);
        POINT pts[4] = {{cx, cy - h}, {cx + h, cy}, {cx, cy + h}, {cx - h, cy}};
        SetDCBrushColor(dc, color);
        Polygon(dc, pts, 4);
    }

    // 顶栏左侧 2×3 拖动抓手点阵
    void Grip(int x, int y, int step, int dot, COLORREF color) {
        const int d = std::max(1, dot);
        const int s = std::max(d + 2, step);
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 2; ++col)
                Box({x + col * s, y + row * s, x + col * s + d, y + row * s + d}, color, 0);
    }

    // 顶栏「复位默认位置」准星微图标
    void CrosshairIcon(int cx, int cy, int r, COLORREF color, int stroke) {
        const int t = std::max(1, stroke);
        auto pen = CreatePen(PS_SOLID, t, color);
        auto oldPen = SelectObject(dc, pen);
        auto oldBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
        const int cr = std::max(3, r * 2 / 3);
        Ellipse(dc, cx - cr, cy - cr, cx + cr + 1, cy + cr + 1);
        MoveToEx(dc, cx - r, cy, nullptr); LineTo(dc, cx - cr + 1, cy);
        MoveToEx(dc, cx + cr, cy, nullptr); LineTo(dc, cx + r + 1, cy);
        MoveToEx(dc, cx, cy - r, nullptr); LineTo(dc, cx, cy - cr + 1);
        MoveToEx(dc, cx, cy + cr, nullptr); LineTo(dc, cx, cy + r + 1);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(pen);
        Box({cx - t / 2, cy - t / 2, cx + t / 2 + 1, cy + t / 2 + 1}, color, 0);
    }

    // 顶栏「刷新」环形箭头微图标
    void RefreshIcon(int cx, int cy, int r, COLORREF color, int stroke) {
        const int t = std::max(1, stroke);
        auto pen = CreatePen(PS_SOLID, t, color);
        auto oldPen = SelectObject(dc, pen);
        // 绘制约 280° 开口圆弧
        constexpr int segs = 14;
        POINT pts[segs + 1]{};
        for (int i = 0; i <= segs; ++i) {
            const double ang = (-35.0 - i * (285.0 / segs)) * 3.14159265 / 180.0;
            pts[i] = {cx + int(std::lround(r * std::cos(ang))), cy + int(std::lround(r * std::sin(ang)))};
        }
        Polyline(dc, pts, segs + 1);
        // 顶部小箭头
        const int ax = pts[0].x, ay = pts[0].y;
        const int tip = std::max(2, r / 2);
        POINT arrow[3] = {{ax - tip, ay + 1}, {ax, ay}, {ax - 1, ay - tip}};
        Polyline(dc, arrow, 3);
        SelectObject(dc, oldPen);
        DeleteObject(pen);
    }

    // 鸣潮风格暖白圆形键帽（支持香槟金长按充能外环）
    void Keycap(int x, int y, int size, const std::wstring& glyph, bool inverted = false, double ringProgress = -1.0) {
        const int d = std::max(12, size);
        const int rad = d / 2;
        const int cx = x + rad, cy = y + rad;
        if (ringProgress >= 0.0) {
            // 像素级抗锯齿外环与香槟金进度弧
            GdiFlush();
            RECT clip{}, bounds{0, 0, w, h};
            if (GetClipBox(dc, &clip) && IntersectRect(&clip, &bounds, &clip)) {
                const double rOut = rad + std::max(2.5, d * 0.16);
                const double rIn = rad + std::max(0.8, d * 0.04);
                const int pad = int(std::ceil(rOut)) + 1;
                const int x0 = std::max<int>(clip.left, cx - pad), x1 = std::min<int>(clip.right - 1, cx + pad);
                const int y0 = std::max<int>(clip.top, cy - pad), y1 = std::min<int>(clip.bottom - 1, cy + pad);
                const double sweep = std::clamp(ringProgress, 0.0, 1.0) * 6.28318530718;
                for (int py = y0; py <= y1; ++py) {
                    for (int px = x0; px <= x1; ++px) {
                        const double dx = px - cx, dy = py - cy;
                        const double dist = std::hypot(dx, dy);
                        if (dist < rIn - 0.8 || dist > rOut + 0.8) continue;
                        double cov = std::clamp(rOut + 0.5 - dist, 0.0, 1.0) * std::clamp(dist - rIn + 0.5, 0.0, 1.0);
                        if (cov <= 0.01) continue;
                        double ang = std::atan2(dy, dx) + 1.57079632679;
                        if (ang < 0) ang += 6.28318530718;
                        const COLORREF col = (sweep > 0.01 && ang <= sweep) ? obsidian::Gold : obsidian::HairlineStrong;
                        auto* p = static_cast<BYTE*>(bits) + 4 * (py * w + px);
                        p[0] = BYTE(p[0] * (1.0 - cov) + GetBValue(col) * cov);
                        p[1] = BYTE(p[1] * (1.0 - cov) + GetGValue(col) * cov);
                        p[2] = BYTE(p[2] * (1.0 - cov) + GetRValue(col) * cov);
                    }
                }
            }
        }
        const COLORREF fill = inverted ? obsidian::KeycapInk : obsidian::KeycapFill;
        const COLORREF fg = inverted ? obsidian::IvoryPlate : obsidian::KeycapInk;
        Box({x, y, x + d, y + d}, fill, rad);
        const int fontPx = (glyph == L"□" || glyph == L"△") ? std::max(10, d - 5) : std::max(9, d - 7);
        Label({x, y, x + d, y + d}, glyph, fontPx, fg, true, true);
    }

    // 蚀刻矩形肩键帽（LB / RB / LT / RT）
    void ShoulderCap(RECT r, const std::wstring& glyph) {
        Frame(r, obsidian::ShoulderFill, obsidian::ShoulderBorder, 3, 1);
        Label(r, glyph, std::max(9, int(r.bottom - r.top) - 9), RGB(0xC8, 0xCC, 0xD6), true, true);
    }

    // 真实透明 PNG 点位图标的 Alpha 合成绘制（零黑边，支持暗底裸绘与象牙白行托底）
    void AlphaIcon(RECT dst, const Pixels& icon) {
        if (!icon || dst.right <= dst.left || dst.bottom <= dst.top) return;
        RECT clip{}, bounds{0, 0, w, h};
        if (!GetClipBox(dc, &clip) || !IntersectRect(&clip, &bounds, &clip)) return;
        RECT visible{};
        if (!IntersectRect(&visible, &clip, &dst)) return;
        GdiFlush();
        const int dw = dst.right - dst.left, dh = dst.bottom - dst.top;
        for (int py = visible.top; py < visible.bottom; ++py) {
            const double fy = (py - dst.top + 0.5) * icon.height / dh - 0.5;
            const int sy = std::clamp(int(std::lround(fy)), 0, int(icon.height) - 1);
            auto* row = static_cast<BYTE*>(bits) + 4 * (py * w);
            for (int px = visible.left; px < visible.right; ++px) {
                const double fx = (px - dst.left + 0.5) * icon.width / dw - 0.5;
                const int sx = std::clamp(int(std::lround(fx)), 0, int(icon.width) - 1);
                const uint32_t bgra = icon.data[size_t(sy) * icon.width + sx];
                const unsigned a = (bgra >> 24) & 0xFF;
                if (a == 0) continue;
                const unsigned sr = (bgra >> 16) & 0xFF;
                const unsigned sg = (bgra >> 8) & 0xFF;
                const unsigned sb = bgra & 0xFF;
                auto* p = row + 4 * px;
                if (a == 255) {
                    p[0] = BYTE(sb); p[1] = BYTE(sg); p[2] = BYTE(sr);
                } else {
                    const unsigned inv = 255 - a;
                    p[0] = BYTE((sb * a + p[0] * inv + 127) / 255);
                    p[1] = BYTE((sg * a + p[1] * inv + 127) / 255);
                    p[2] = BYTE((sr * a + p[2] * inv + 127) / 255);
                }
            }
        }
    }

    void Label(RECT r, const std::wstring& value, int px, COLORREF color, bool bold = false, bool center = false, bool rightAlign = false) {
        if (value.empty() || r.right <= r.left || r.bottom <= r.top) return;
        const UINT align = center ? DT_CENTER : (rightAlign ? DT_RIGHT : DT_LEFT);
        const UINT flags = DT_SINGLELINE | DT_NOPREFIX | DT_VCENTER | DT_END_ELLIPSIS | align;
        if (smoothText) { DrawLabel(dc, r, value, px, color, bold, flags); return; }
        const auto font = Font(px, bold);
        HGDIOBJ old = SelectObject(dc, font);
        SetTextColor(dc, color);
        DrawTextW(dc, value.c_str(), int(value.size()), &r, flags);
        SelectObject(dc, old);
        DeleteObject(font);
    }

    static HFONT Font(int px, bool bold) {
        return CreateFontW(-px, 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    }

    // 仅针对文本条做 2x 超采样降采，确保无 ClearType 桌面下的中文字体依然细腻锐利。
    static void DrawLabel(HDC target, RECT r, const std::wstring& value, int px,
                          COLORREF color, bool bold, UINT flags) {
        RECT clip{}, visible{};
        if (!GetClipBox(target, &clip) || !IntersectRect(&visible, &clip, &r)) return;
        const auto width = visible.right - visible.left;
        const auto height = std::min<LONG>(96, visible.bottom - visible.top);
        if (width <= 0 || height <= 0) return;
        Canvas strip(width * 2, height * 2);
        const auto font = Font(2 * px, bold);
        auto old = SelectObject(strip.dc, font);
        SetTextColor(strip.dc, color);
        const auto saved = SaveDC(target);
        SetStretchBltMode(target, HALFTONE);
        SetBrushOrgEx(target, 0, 0, nullptr);
        for (LONG y = visible.top; y < visible.bottom; y += height) {
            const auto rows = std::min(height, visible.bottom - y);
            StretchBlt(strip.dc, 0, 0, width * 2, rows * 2, target, visible.left, y, width, rows, SRCCOPY);
            RECT box{(r.left - visible.left) * 2, (r.top - y) * 2, (r.right - visible.left) * 2, (r.bottom - y) * 2};
            DrawTextW(strip.dc, value.c_str(), int(value.size()), &box, flags);
            StretchBlt(target, visible.left, y, width, rows, strip.dc, 0, 0, width * 2, rows * 2, SRCCOPY);
        }
        RestoreDC(target, saved);
        SelectObject(strip.dc, old);
        DeleteObject(font);
    }

    void Photo(RECT r, const Pixels& p, double zoom, int& panX, int& panY) {
        int width = r.right - r.left, height = r.bottom - r.top;
        if (width <= 0 || height <= 0 || !p) return;
        const double ratio = std::min(double(width) / p.width, double(height) / p.height) * zoom;
        const int sw = std::max(1, int(std::lround(ratio * p.width)));
        const int sh = std::max(1, int(std::lround(ratio * p.height)));
        int mx = std::max(0, (sw - width) / 2), my = std::max(0, (sh - height) / 2);
        panX = std::clamp(panX, -mx, mx);
        panY = std::clamp(panY, -my, my);
        BITMAPINFO image{};
        image.bmiHeader = {sizeof(BITMAPINFOHEADER), LONG(p.width), -LONG(p.height), 1, 32, BI_RGB};
        SaveDC(dc);
        IntersectClipRect(dc, r.left, r.top, r.right, r.bottom);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchDIBits(dc, r.left + (width - sw) / 2 + panX, r.top + (height - sh) / 2 + panY, sw, sh,
                      0, 0, p.width, p.height, p.data.data(), &image, DIB_RGB_COLORS, SRCCOPY);
        RestoreDC(dc, -1);
    }

    // 直接用已缓存的缩放位图做透明混合（零逐帧 DIB 分配、零额外依赖）。
    void BlendCached(RECT r, const Canvas& cached, double alpha) {
        if (alpha <= 0.005) return;
        RECT clip{}, bounds{0, 0, w, h}, visible{};
        if (!GetClipBox(dc, &clip) || !IntersectRect(&clip, &bounds, &clip) || !IntersectRect(&visible, &clip, &r)) return;
        const int rw = r.right - r.left, rh = r.bottom - r.top;
        if (rw <= 0 || rh <= 0 || cached.w != rw || cached.h != rh) return;
        GdiFlush();
        const unsigned a = unsigned(std::clamp(int(std::lround(alpha * 255.0)), 0, 255));
        const unsigned inv = 255 - a;
        for (int y = visible.top; y < visible.bottom; ++y) {
            auto* dst = static_cast<BYTE*>(bits) + 4 * (y * w + visible.left);
            const auto* src = static_cast<const BYTE*>(cached.bits) + 4 * ((y - r.top) * rw + (visible.left - r.left));
            const int count = visible.right - visible.left;
            for (int x = 0; x < count; ++x) {
                dst[0] = BYTE((src[0] * a + dst[0] * inv + 127) / 255);
                dst[1] = BYTE((src[1] * a + dst[1] * inv + 127) / 255);
                dst[2] = BYTE((src[2] * a + dst[2] * inv + 127) / 255);
                dst += 4;
                src += 4;
            }
        }
    }

    // 带透明度混合的图片绘制：支持传入外置可复用缓存，内存不足时优雅降级为直接绘制最终图。
    void PhotoBlend(RECT r, const Pixels& p, double zoom, int& panX, int& panY, double alpha,
                    std::unique_ptr<Canvas>* cacheSlot = nullptr) {
        if (alpha >= 0.995) { Photo(r, p, zoom, panX, panY); return; }
        if (alpha <= 0.005 || !p) return;
        const int rw = r.right - r.left, rh = r.bottom - r.top;
        if (rw <= 0 || rh <= 0) return;
        try {
            if (cacheSlot) {
                if (!*cacheSlot || (*cacheSlot)->w != rw || (*cacheSlot)->h != rh) {
                    *cacheSlot = std::make_unique<Canvas>(rw, rh);
                    (*cacheSlot)->Box({0, 0, rw, rh}, obsidian::BgFooter, 0);
                    int px = panX, py = panY;
                    (*cacheSlot)->Photo({0, 0, rw, rh}, p, zoom, px, py);
                    panX = px; panY = py;
                }
                BlendCached(r, **cacheSlot, alpha);
                return;
            }
            Canvas temp(rw, rh);
            temp.Box({0, 0, rw, rh}, obsidian::BgFooter, 0);
            int px = panX, py = panY;
            temp.Photo({0, 0, rw, rh}, p, zoom, px, py);
            panX = px; panY = py;
            BlendCached(r, temp, alpha);
        } catch (...) {
            Photo(r, p, zoom, panX, panY);
        }
    }

    void Save(const fs::path& file) {
        GdiFlush();
        std::ofstream out(file, std::ios::binary);
        DWORD offset = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
        BITMAPFILEHEADER header{0x4D42, offset + DWORD(w * h * 4), 0, 0, offset};
        out.write(reinterpret_cast<char*>(&header), sizeof(header));
        out.write(reinterpret_cast<char*>(&spec.bmiHeader), sizeof(spec.bmiHeader));
        out.write(static_cast<char*>(bits), w * h * 4);
        if (!out) throw std::runtime_error("could not save preview");
    }
};
} // namespace guide
