#pragma once
#include "Content.h"
#include "PlacementStore.h"
#include "../../Runtime/OverlayUiScale.h"
#include "../../Runtime/RuntimeHotkeys.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")

namespace guide {
enum class Action { None, Dismiss, Complete, Skip, Back, Forward, Enlarge, Source, Link, Refresh, Retry, Reset, Original, Translate, ResetPos };

// 攻略与放大图 Win32 窗口（运行于常驻 NativeGuide 线程）。
// 严格只负责呈现与用户交互：默认靠左停靠、支持顶栏自由拖动并按游戏窗口比例持久化记忆、
// 顶栏提供「复位默认位置」准星微钮；不提供复制文本按钮。
class Window {
    static constexpr UINT_PTR holdTimer = 16;
    static constexpr const char* placementKey = "guide";
    std::vector<std::pair<RECT, Action>> buttons;
    Action hover = Action::None, pressed = Action::None;
    int scroll = 0, limit = 0, panX = 0, panY = 0, line = 1;
    int headerBottom = 0;
    double scale = 1., zoom = 1.;
    bool dragging = false, barDrag = false, hasCustomPos = false;
    POINT last{};
    RECT saved{}, viewport{}, bar{}, anchor{}, lastBase{}, lastArea{};
    std::unique_ptr<Canvas> buffer;
    std::unique_ptr<Loader> loader;
    Pixels thumb, large;
    fs::path current;
    bool preview = false;
    bool photoFailed = false;
    bool showOriginal = false;
    std::wstring photoStatus;
    static constexpr UINT_PTR motionTimer = 2;
    ULONGLONG holdStart = 0;
    ULONGLONG enterStart = 0;
    int enterDuration = 0;
    int enterOffsetX = 0, enterOffsetY = 0;
    int targetX = 0, targetY = 0;
    ULONGLONG photoFadeStart = 0;
    int photoFadeDuration = 0;
    bool photoFadeOverThumb = false;
    BYTE enterStartAlpha = 0;
    std::unique_ptr<Canvas> photoFadeCache;
    bool motionRunning = false;
    bool highResTimer = false;
    double scrollTarget = 0.;
    double scrollCurrent = 0.;
    int lastScalePercent = 0;
    int winW = 0, winH = 0;

    int S(int x) const { return int(std::lround(scale * x)); }
    void ResetZoom() { zoom = 1.; panX = panY = 0; }

    static bool SystemAnimationsEnabled() {
        BOOL enabled = TRUE;
        return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) ? enabled != FALSE : true;
    }

    void ApplyWindowRegion(int rx, int ry, int rw, int rh, int radius, bool redraw = false) {
        if (!hwnd || rw <= 0 || rh <= 0) return;
        const int r = std::max(0, std::min(radius, std::min(rw, rh) / 2));
        HRGN rgn = r > 0 ? CreateRoundRectRgn(rx, ry, rx + rw + 1, ry + rh + 1, r * 2, r * 2)
                         : CreateRectRgn(rx, ry, rx + rw, ry + rh);
        if (rgn && !SetWindowRgn(hwnd, rgn, redraw ? TRUE : FALSE)) DeleteObject(rgn);
    }

    void SetWindowAlpha(BYTE alpha) {
        if (hwnd) SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA);
    }

    void SetHighResTimer(bool enable) {
        if (enable && !highResTimer) {
            if (timeBeginPeriod(1) == TIMERR_NOERROR) highResTimer = true;
        } else if (!enable && highResTimer) {
            timeEndPeriod(1);
            highResTimer = false;
        }
    }

    bool StartMotionTimer() {
        if (!hwnd) return false;
        if (motionRunning) return true;
        SetHighResTimer(true);
        if (SetTimer(hwnd, motionTimer, 10, nullptr)) { motionRunning = true; return true; }
        SetHighResTimer(false);
        return false;
    }

    void SetScrollImmediate(int next) {
        scroll = std::clamp(next, 0, limit);
        scrollCurrent = scrollTarget = double(scroll);
        StopMotionTimerIfIdle();
    }

    void StopMotionTimerIfIdle() {
        if (!motionRunning || !hwnd) return;
        const bool scrollBusy = std::abs(scrollTarget - scrollCurrent) > 0.6;
        if (!enterStart && !photoFadeStart && !scrollBusy) {
            KillTimer(hwnd, motionTimer);
            motionRunning = false;
            SetHighResTimer(false);
        }
    }

    void CancelEnterMotion(bool snapToTarget = false) {
        if (!enterStart) return;
        enterStart = 0;
        enterOffsetX = enterOffsetY = 0;
        if (snapToTarget && hwnd && winW > 0 && winH > 0)
            SetWindowPos(hwnd, nullptr, targetX, targetY, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
        SetWindowAlpha(255);
        StopMotionTimerIfIdle();
    }

    // 空间滑入 + GPU 透明淡入：
    // 对起始偏移做工作区钳位避免多屏越界，定时器创建失败时立即恢复满不透明度与目标位，绝不遗留透明窗口。
    void BeginEnterMotion(int durationMs, int offsetX, int offsetY, BYTE startAlpha = 0) {
        if (!hwnd) return;
        auto showSettled = [&] {
            enterStart = 0;
            enterOffsetX = enterOffsetY = 0;
            SetWindowPos(hwnd, HWND_TOPMOST, targetX, targetY, winW, winH, SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS);
            ApplyWindowRegion(0, 0, winW, winH, S(4), false);
            SetWindowAlpha(255);
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        };
        if (!SystemAnimationsEnabled() || durationMs <= 0) {
            showSettled();
            return;
        }
        int startX = targetX + offsetX;
        int startY = targetY + offsetY;
        if (lastArea.right > lastArea.left && lastArea.bottom > lastArea.top) {
            startX = std::clamp(startX, int(lastArea.left), std::max<int>(lastArea.left, int(lastArea.right) - winW));
            startY = std::clamp(startY, int(lastArea.top), std::max<int>(lastArea.top, int(lastArea.bottom) - winH));
        }
        enterDuration = durationMs;
        enterOffsetX = startX - targetX;
        enterOffsetY = startY - targetY;
        enterStartAlpha = startAlpha;
        enterStart = GetTickCount64();
        SetWindowAlpha(startAlpha);
        SetWindowPos(hwnd, HWND_TOPMOST, startX, startY, winW, winH, SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS);
        ApplyWindowRegion(0, 0, winW, winH, S(4), false);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        if (!StartMotionTimer()) showSettled();
    }

    void UpdateEnterMotion(double rawT) {
        const double t = std::clamp(rawT, 0.0, 1.0);
        const double ease = 1.0 - std::pow(1.0 - t, 3.0);
        const double alphaT = std::clamp(t / 0.82, 0.0, 1.0);
        const double alphaEase = alphaT * alphaT * (3.0 - 2.0 * alphaT);
        if (t >= 1.0) {
            enterStart = 0;
            enterOffsetX = enterOffsetY = 0;
            SetWindowPos(hwnd, nullptr, targetX, targetY, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
            SetWindowAlpha(255);
            return;
        }
        const int curX = targetX + int(std::lround(enterOffsetX * (1.0 - ease)));
        const int curY = targetY + int(std::lround(enterOffsetY * (1.0 - ease)));
        SetWindowPos(hwnd, nullptr, curX, curY, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
        const double curAlpha = double(enterStartAlpha) + (255.0 - double(enterStartAlpha)) * alphaEase;
        SetWindowAlpha(BYTE(std::clamp(int(std::lround(curAlpha)), 0, 255)));
    }

    // Position 严格只负责计算布局尺寸与目标坐标（不触碰透明度或进场动效状态），彻底根除 Show() Alpha=0 被覆写为 255 的闪烁。
    void Position(bool big, bool ignoreSaved = false, bool applyNow = true) {
        RECT area{};
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &info)) throw std::runtime_error("monitor");
        area = info.rcWork;
        RECT base{};
        if (!IntersectRect(&base, &area, &anchor)) base = area;
        lastArea = area;
        lastBase = base;
        const int curScalePercent = OverlayUiScale::Percent(OverlayUiScale::Part::Guide);
        if ((!saved.right || lastScalePercent != curScalePercent) && !big) {
            const UINT monitorDpi = PlacementStore::MonitorDpiForRect(anchor, hwnd);
            const double automatic = OverlayUiScale::Effective(OverlayUiScale::Part::Guide,
                monitorDpi, anchor.right - anchor.left, anchor.bottom - anchor.top);
            // 钳位基数对齐新版 440×640 卡片尺寸，让 50%~200% 缩放滑条线性顺滑。
            scale = std::min({automatic, (base.right - base.left) / 420., (base.bottom - base.top) * .85 / 540.});
            if (scale < .5) throw std::runtime_error("guide area too small");
            lastScalePercent = curScalePercent;
        }
        // 默认停靠左侧（小地图与探索度下方），保持玩家熟悉的视线锚点。
        int x = base.left + S(16), y = base.top + (base.bottom - base.top) / 4 + S(16);
        int w = std::min(S(440), int(base.right - base.left) - S(32));
        int h = std::min(S(640), int(base.bottom - base.top) * 3 / 4 - S(24));
        if (h < S(360)) h = std::min(S(640), int(base.bottom - base.top) - S(32));
        if (y + h > area.bottom - S(12)) y = std::max<int>(area.top + S(12), area.bottom - h - S(12));

        if (big) {
            const Pixels& image = large ? large : thumb;
            const int chrome = S(96);
            h = int(std::lround((area.bottom - area.top) * .78));
            const double aspect = image ? double(image.width) / image.height : 1.6;
            w = int(std::lround((h - chrome) * aspect)) + S(24);
            if (w > area.right - area.left - 16) {
                w = area.right - area.left - 16;
                h = std::min(h, chrome + std::max(120, int(std::lround((w - S(24)) / aspect))));
            }
            w = std::min(int(area.right - area.left), std::max(w, S(360)));
            x = std::clamp(int(base.left + base.right - w) / 2, int(area.left), int(area.right - w));
            y = std::clamp(int(base.top + base.bottom - h) / 2, int(area.top), int(area.bottom - h));
        } else if (!ignoreSaved && saved.right > saved.left) {
            x = std::clamp(int(saved.left), int(area.left), std::max<int>(area.left, int(area.right) - w));
            y = std::clamp(int(saved.top), int(area.top), std::max<int>(area.top, int(area.bottom) - h));
        } else if (!ignoreSaved) {
            if (const auto custom = PlacementStore::Load(placementKey)) {
                const POINT pt = PlacementStore::Resolve(*custom, base, area, w, h);
                x = pt.x; y = pt.y;
                hasCustomPos = true;
            } else {
                hasCustomPos = false;
            }
        }
        targetX = x; targetY = y;
        winW = w; winH = h;
        if (w <= 0 || h <= 0) throw std::runtime_error("guide placement");
        if (applyNow) {
            if (!SetWindowPos(hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS))
                throw std::runtime_error("guide placement");
            ApplyWindowRegion(0, 0, winW, winH, S(4), false);
            if (IsWindowVisible(hwnd)) RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        }
    }

    static int Measure(HDC dc, const std::wstring& value, int width, int px, COLORREF color, RECT* draw = nullptr) {
        if (width <= 0) return px;
        auto font = Canvas::Font(px * 2, false);
        auto old = SelectObject(dc, font);
        RECT bounds{0, 0, width * 2, 0};
        constexpr UINT flags = DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL;
        DrawTextW(dc, value.c_str(), -1, &bounds, flags | DT_CALCRECT);
        SelectObject(dc, old);
        DeleteObject(font);
        if (draw) Canvas::DrawLabel(dc, *draw, value, px, color, false, flags);
        return (bounds.bottom + 1) / 2;
    }

    void Paint(HDC dc, bool forPrintClient = false) {
        RECT frame{};
        GetClientRect(hwnd, &frame);
        int w = frame.right, h = frame.bottom;
        // WS_EX_LAYERED 在窗口尚未正式 Position（1×1 初始态）时可能先派发 WM_PAINT，直接跳过避免误抛视口异常。
        if (w < S(64) || h < S(64)) return;
        if (!buffer || buffer->w != w || buffer->h != h) buffer = std::make_unique<Canvas>(w, h);
        auto& c = *buffer;
        c.smoothText = true;
        buttons.clear();

        // 主黑曜石底面 + 1px 细银外框
        c.Frame(frame, obsidian::BgMain, obsidian::BorderOuter, S(5), 1);

        auto addHit = [&](RECT r, Action op, bool clipped = false) {
            RECT hit = r;
            if (clipped) IntersectRect(&hit, &r, &viewport);
            if (!IsRectEmpty(&hit)) buttons.emplace_back(hit, op);
        };

        auto paintPhoto = [&](RECT box) {
            const auto& image = DisplayedPhoto();
            if (image) {
                double fadeAlpha = 1.0;
                if (!forPrintClient && photoFadeStart && photoFadeDuration > 0) {
                    const double raw = std::clamp(double(GetTickCount64() - photoFadeStart) / photoFadeDuration, 0.0, 1.0);
                    fadeAlpha = raw * raw * (3.0 - 2.0 * raw);
                }
                if (fadeAlpha < 0.995) {
                    if (photoFadeOverThumb && expanded && large && thumb) {
                        int tx = panX, ty = panY;
                        c.Photo(box, thumb, zoom, tx, ty);
                    }
                    c.PhotoBlend(box, image, zoom, panX, panY, fadeAlpha, &photoFadeCache);
                } else {
                    c.Photo(box, image, zoom, panX, panY);
                }
            }
            if (!photoStatus.empty()) {
                if (!image) c.Label(box, photoStatus, S(13), obsidian::InkSecondary, false, true);
                if (photoFailed || FAILED(thumb.error) || FAILED(large.error)) {
                    RECT retry{box.left + (box.right - box.left) / 2 - S(48), box.bottom - S(42),
                               box.left + (box.right - box.left) / 2 + S(48), box.bottom - S(12)};
                    const bool hot = hover == Action::Retry;
                    c.Frame(retry, hot ? obsidian::BgHover : obsidian::BgRaised, hot ? obsidian::Gold : obsidian::HairlineStrong, S(4), 1);
                    c.Label(retry, Choose(L"重新加载", L"Retry"), S(12), obsidian::InkPrimary, false, true);
                    addHit(retry, Action::Retry, !expanded);
                }
            }
        };

        const int count = int(detail.pictures.size());
        const auto num = std::to_wstring(page + 1), total = std::to_wstring(count);
        const auto& titleText = detail.name.empty() ? std::wstring(Choose(L"点位攻略", L"Marker guide")) : DisplayedName();

        // ======================== 放大图片模式 ========================
        if (expanded) {
            const int hdrH = S(44), footH = S(42);
            headerBottom = hdrH;
            c.Rule(1, hdrH, w - 1, hdrH + 1, obsidian::Hairline);
            c.Diamond(S(18), hdrH / 2, S(3), obsidian::Gold);
            const std::wstring hdrLabel = Choose(L"攻略图片", L"Guide image");
            c.Label({S(28), 0, S(108), hdrH}, hdrLabel, S(16), obsidian::InkPrimary, true);
            c.Rule(S(112), S(12), S(113), hdrH - S(12), obsidian::HairlineStrong);
            c.Label({S(122), 0, w - S(148), hdrH},
                titleText + L" · " + Choose(L"第 ", L"") + num + L" / " + total + Choose(L" 张", L""),
                S(14), obsidian::InkSecondary);

            // 顶栏右侧：缩放复位按钮 + 关闭按钮
            RECT resetBtn{w - S(132), S(8), w - S(46), hdrH - S(8)};
            const bool resetHot = hover == Action::Reset;
            c.Frame(resetBtn, resetHot ? obsidian::BgWarmHover : obsidian::BgWarmWash,
                    resetHot ? obsidian::Gold : obsidian::BorderWarmWash, S(4), 1);
            c.Label(resetBtn, std::to_wstring(int(std::lround(zoom * 100))) + L"% " + Choose(L"复位", L"Reset"),
                    S(13), obsidian::Gold, false, true);
            addHit(resetBtn, Action::Reset);

            RECT closeBtn{w - S(38), S(7), w - S(8), hdrH - S(7)};
            const bool closeHot = hover == Action::Dismiss;
            if (closeHot) c.Frame(closeBtn, obsidian::BgHover, obsidian::HairlineStrong, S(4), 1);
            c.Label(closeBtn, L"×", S(17), closeHot ? obsidian::InkPrimary : obsidian::InkSecondary, false, true);
            addHit(closeBtn, Action::Dismiss);

            // 全画幅黑曜石看图区
            viewport = {S(12), hdrH + S(10), w - S(12), h - footH - S(10)};
            c.Frame(viewport, obsidian::BgFooter, obsidian::Hairline, S(4), 1);
            RECT innerImg{viewport.left + 1, viewport.top + 1, viewport.right - 1, viewport.bottom - 1};
            paintPhoto(innerImg);

            // 左右悬浮翻图箭头（多图时显示）
            if (count > 1) {
                const int midY = (viewport.top + viewport.bottom) / 2;
                auto navArrow = [&](RECT r, Action op, bool enabled) {
                    const bool hot = enabled && hover == op;
                    c.Frame(r, hot ? obsidian::BgHover : obsidian::OverlayPill,
                            hot ? obsidian::Gold : obsidian::BorderOuter, S(4), 1);
                    c.Label(r, op == Action::Back ? L"‹" : L"›", S(22),
                            !enabled ? obsidian::DisabledInk : hot ? obsidian::Gold : obsidian::InkPrimary, true, true);
                    if (enabled) addHit(r, op);
                };
                navArrow({viewport.left + S(12), midY - S(26), viewport.left + S(44), midY + S(26)}, Action::Back, page > 0);
                navArrow({viewport.right - S(44), midY - S(26), viewport.right - S(12), midY + S(26)}, Action::Forward, page + 1 < count);
            }

            // 沉降底栏
            const int fy = h - footH;
            c.Box({1, fy, w - 1, h - 1}, obsidian::BgFooter, 0);
            c.Rule(1, fy, w - 1, fy + 1, obsidian::Hairline);
            if (pad) {
                int x = S(16);
                const int cy = fy + (footH - S(20)) / 2;
                c.ShoulderCap({x, cy, x + S(26), cy + S(20)}, padLabels.Format(L"LT")); x += S(30);
                c.ShoulderCap({x, cy, x + S(26), cy + S(20)}, padLabels.Format(L"RT")); x += S(32);
                c.Label({x, fy, x + S(44), h}, Choose(L"缩放", L"Zoom"), S(13), obsidian::InkSecondary); x += S(48);
                if (count > 1) {
                    c.ShoulderCap({x, cy, x + S(26), cy + S(20)}, padLabels.Format(L"LB")); x += S(30);
                    c.ShoulderCap({x, cy, x + S(26), cy + S(20)}, padLabels.Format(L"RB")); x += S(32);
                    c.Label({x, fy, x + S(64), h}, Choose(L"切换图片", L"Images"), S(13), obsidian::InkSecondary); x += S(68);
                }
                c.Rule(x, fy + S(12), x + 1, h - S(12), obsidian::HairlineStrong); x += S(12);
                c.Label({x, fy, w - S(128), h}, Choose(L"右摇杆 / 拖拽平移", L"Right stick / Drag pan"), S(13), obsidian::InkMuted);
                c.Keycap(w - S(112), fy + (footH - S(18)) / 2, S(18), padLabels.Format(L"B"));
                c.Label({w - S(88), fy, w - S(12), h}, Choose(L"返回攻略", L"Back"), S(13), obsidian::InkPrimary);
            } else {
                c.Label({S(16), fy, w - S(140), h},
                    photoStatus.empty() ? Choose(L"滚轮缩放 · 拖动平移 · 左右键切图 · Enter / Esc 返回攻略", L"Scroll zoom · Drag pan · Esc back") : photoStatus,
                    S(13), obsidian::InkSecondary);
                c.Label({w - S(130), fy, w - S(16), h}, Choose(L"Esc 返回攻略", L"Esc Back"), S(13), obsidian::InkMuted, false, false, true);
            }
            BitBlt(dc, 0, 0, w, h, c.dc, 0, 0, SRCCOPY);
            return;
        }

        // ======================== 攻略详情卡片（默认靠左） ========================
        const int padX = S(16);
        const int hdrH = S(60);
        headerBottom = hdrH;
        c.Rule(1, hdrH, w - 1, hdrH + 1, obsidian::Hairline);

        // 顶栏左侧：拖动抓手 + 真实点位图标（裸绘）+ 标题 + 元信息
        c.Grip(S(10), (hdrH - S(14)) / 2, S(4), S(2), RGB(0x52, 0x57, 0x63));
        int titleLeft = S(26);
        if (const Pixels* icon = IconCache::ThreadLocal().Get(iconPath, UINT(std::max(24, S(34))))) {
            RECT iconBox{S(24), (hdrH - S(34)) / 2, S(58), (hdrH + S(34)) / 2};
            c.AlphaIcon(iconBox, *icon);
            titleLeft = S(66);
        } else {
            c.Diamond(S(30), hdrH / 2 - S(7), S(4), obsidian::Gold);
            titleLeft = S(42);
        }

        // 顶栏右侧微钮：复位默认位置（准星）+ 刷新（非自由点）+ 分隔线 + 关闭（无复制按钮！）
        RECT closeBtn{w - S(36), (hdrH - S(28)) / 2, w - S(8), (hdrH + S(28)) / 2};
        const bool closeHot = hover == Action::Dismiss;
        if (closeHot) c.Frame(closeBtn, obsidian::BgHover, obsidian::HairlineStrong, S(4), 1);
        c.Label(closeBtn, L"×", S(17), closeHot ? obsidian::InkPrimary : obsidian::InkSecondary, false, true);
        addHit(closeBtn, Action::Dismiss);

        int rx = closeBtn.left - S(8);
        c.Rule(rx, S(16), rx + 1, hdrH - S(16), obsidian::HairlineStrong);
        rx -= S(6);

        if (!free) {
            RECT refreshBtn{rx - S(28), (hdrH - S(28)) / 2, rx, (hdrH + S(28)) / 2};
            const bool refHot = !loading && hover == Action::Refresh;
            if (refHot) c.Frame(refreshBtn, obsidian::BgHover, obsidian::HairlineStrong, S(4), 1);
            c.RefreshIcon((refreshBtn.left + refreshBtn.right) / 2, (refreshBtn.top + refreshBtn.bottom) / 2,
                          S(6), loading ? obsidian::DisabledInk : refHot ? obsidian::InkPrimary : obsidian::InkSecondary, std::max(1, S(1)));
            if (!loading) addHit(refreshBtn, Action::Refresh);
            rx = refreshBtn.left - S(4);
        }

        RECT resetPosBtn{rx - S(28), (hdrH - S(28)) / 2, rx, (hdrH + S(28)) / 2};
        const bool posHot = hover == Action::ResetPos;
        if (hasCustomPos || posHot) {
            c.Frame(resetPosBtn, posHot ? obsidian::BgWarmHover : obsidian::BgWarmWash,
                    posHot ? obsidian::Gold : obsidian::BorderWarmWash, S(4), 1);
        }
        c.CrosshairIcon((resetPosBtn.left + resetPosBtn.right) / 2, (resetPosBtn.top + resetPosBtn.bottom) / 2,
                        S(7), (hasCustomPos || posHot) ? obsidian::Gold : obsidian::InkMuted, std::max(1, S(1)));
        addHit(resetPosBtn, Action::ResetPos);

        const int titleRight = resetPosBtn.left - S(8);
        c.Label({titleLeft, S(7), titleRight, S(34)}, titleText, S(17), obsidian::InkPrimary, true);
        c.Label({titleLeft, S(34), titleRight, hdrH - S(5)}, detail.metadata, S(13), obsidian::Gold);

        // 底部区域自下而上排布：沉降脚栏 + 操作按钮（跳过 / 标记完成）+ 源链接行
        const int footH = S(40);
        const int fy = h - footH;
        c.Box({1, fy, w - 1, h - 1}, obsidian::BgFooter, 0);
        c.Rule(1, fy, w - 1, fy + 1, obsidian::Hairline);
        if (pad) {
            int fx = padX;
            const int cy = fy + (footH - S(18)) / 2;
            if (count > 1) {
                c.ShoulderCap({fx, cy, fx + S(24), cy + S(18)}, padLabels.Format(L"LB")); fx += S(28);
                c.ShoulderCap({fx, cy, fx + S(24), cy + S(18)}, padLabels.Format(L"RB")); fx += S(28);
                c.Label({fx, fy, fx + S(40), h}, Choose(L"切图", L"Img"), S(13), obsidian::InkSecondary); fx += S(42);
            }
            if (!assistant) {
                c.ShoulderCap({fx, cy, fx + S(24), cy + S(18)}, padLabels.Format(L"LS")); fx += S(28);
                c.Label({fx, fy, fx + S(44), h}, Choose(L"聚焦", L"Focus"), S(13), obsidian::InkMuted);
            }
            int rightX = w - padX;
            const std::wstring bLabel = assistant ? Choose(L"列表", L"List") : Choose(L"游戏", L"Game");
            const int bW = S(56);
            c.Keycap(rightX - bW, cy, S(18), padLabels.Format(L"B"));
            c.Label({rightX - bW + S(24), fy, rightX, h}, bLabel, S(13), obsidian::InkSecondary);
            rightX -= bW + S(10);
            if (thumb) {
                const int xW = S(58);
                c.Keycap(rightX - xW, cy, S(18), padLabels.Format(L"X"));
                c.Label({rightX - xW + S(24), fy, rightX, h}, Choose(L"放大", L"Zoom"), S(13), obsidian::InkSecondary);
            }
        } else {
            const auto keys = RuntimeHotkeys::Snapshot();
            std::wstring keyHint = count > 1
                ? Wide(RuntimeHotkeys::Label(keys.guidePreviousImageKey) + " / " + RuntimeHotkeys::Label(keys.guideNextImageKey)) + Choose(L" 切图 · ", L" Img · ")
                : L"";
            keyHint += Choose(L"拖动顶栏调位置并记忆", L"Drag header to reposition");
            c.Label({padX, fy, w - padX, h}, keyHint, S(13), obsidian::InkMuted);
        }

        int bottomY = fy - S(12);
        // 跳过当前目标按钮（仅路线当前目标显示）
        if (skip) {
            RECT skipBtn{padX, bottomY - S(38), w - padX, bottomY};
            const bool hot = hover == Action::Skip;
            const bool down = pressed == Action::Skip;
            // 跳过条仅响应键盘长按或手柄长按 Y（SkipGuideStop），避免长按 A 完成时误渲染在跳过条上。
            const double padSkip = (pad && padHoldAction == "SkipGuideStop") ? padProgress : 0.;
            const bool skipCommitted = pad && padCommitted && padHoldAction == "SkipGuideStop";
            double prog = holdStart ? std::min(1., (GetTickCount64() - holdStart) / 600.) : padSkip;
            c.Frame(skipBtn, skipCommitted ? obsidian::SuccessBg : down ? obsidian::BgFooter : hot ? obsidian::BgHover : obsidian::BgRaised,
                    skipCommitted ? obsidian::SuccessInk : hot ? obsidian::Gold : obsidian::HairlineStrong, S(4), 1);
            const std::wstring skipText = skipCommitted
                ? Choose(L"✓ 已跳过目标", L"✓ Target skipped")
                : (pad ? Choose(L"长按跳过当前目标", L"Hold to skip target") : Choose(L"跳过当前目标", L"Skip target"));
            if (pad && !skipCommitted) {
                const int cx = (skipBtn.left + skipBtn.right) / 2 - S(64);
                c.Keycap(cx, skipBtn.top + (skipBtn.bottom - skipBtn.top - S(18)) / 2, S(18), padLabels.Format(L"Y"));
                c.Label({cx + S(24), skipBtn.top, skipBtn.right - S(8), skipBtn.bottom}, skipText, S(14), obsidian::InkPrimary);
            } else {
                c.Label(skipBtn, skipText, S(14), skipCommitted ? obsidian::SuccessInk : obsidian::InkPrimary, skipCommitted, true);
            }
            if (prog > 0.01) {
                c.Box({skipBtn.left + 2, skipBtn.bottom - S(3),
                       skipBtn.left + 2 + int((skipBtn.right - skipBtn.left - 4) * prog), skipBtn.bottom - 1},
                      skipCommitted ? obsidian::SuccessInk : obsidian::Gold, 1);
            }
            addHit(skipBtn, Action::Skip);
            bottomY = skipBtn.top - S(8);
        }

        // 主操作按钮：香槟金「标记为已完成」或暗面「已完成 · 撤销标记」；长按 600ms 瞬间落盘并切为青玉绿「✓ 已标记完成」
        RECT completeBtn{padX, bottomY - S(42), w - padX, bottomY};
        const bool primaryGold = !completed;
        const bool compHot = hover == Action::Complete;
        const bool compDown = pressed == Action::Complete;
        // 长按 A 完成进度的进度条严格按实际动作 Complete 渲染，无论当前目标是否支持跳过。
        const bool showCompleteProgress = pad && padProgress > 0.01 &&
            (padHoldAction == "Complete" || (padHoldAction.empty() && !skip));
        const bool completeCommitted = pad && padCommitted && padHoldAction == "Complete";
        if (completeCommitted) {
            c.Frame(completeBtn, obsidian::SuccessBg, obsidian::SuccessInk, S(4), 1);
        } else if (primaryGold) {
            const COLORREF fill = compDown ? obsidian::GoldPress : compHot ? obsidian::GoldHighlight : obsidian::Gold;
            c.Frame(completeBtn, fill, obsidian::Gold, S(4), 1);
            c.Rule(completeBtn.left + 2, completeBtn.top + 1, completeBtn.right - 2, completeBtn.top + 2, obsidian::GoldHighlight);
        } else {
            c.Frame(completeBtn, compDown ? obsidian::BgFooter : compHot ? obsidian::BgHover : obsidian::BgRaised,
                    compHot ? obsidian::Gold : obsidian::BorderWarmWash, S(4), 1);
        }
        const std::wstring compLabel = completeCommitted
            ? Choose(L"✓ 已标记完成", L"✓ Marked done")
            : pad
                ? (completed ? Choose(L"长按撤销完成", L"Hold to undo") : Choose(L"长按标记完成", L"Hold to mark done"))
                : (completed ? Choose(L"已完成 · 撤销标记", L"Done · Undo") : Choose(L"标记为已完成", L"Mark as done"));
        const COLORREF compFg = completeCommitted ? obsidian::SuccessInk : primaryGold ? obsidian::IvoryInk : obsidian::Gold;
        if (pad && !completeCommitted) {
            const int cx = (completeBtn.left + completeBtn.right) / 2 - S(58);
            c.Keycap(cx, completeBtn.top + (completeBtn.bottom - completeBtn.top - S(18)) / 2, S(18),
                     padLabels.Format(L"A"), primaryGold);
            c.Label({cx + S(24), completeBtn.top, completeBtn.right - S(8), completeBtn.bottom}, compLabel, S(15), compFg, true);
        } else {
            c.Label(completeBtn, compLabel, S(15), compFg, true, true);
        }
        if (showCompleteProgress) {
            c.Box({completeBtn.left + 2, completeBtn.bottom - S(3),
                   completeBtn.left + 2 + int((completeBtn.right - completeBtn.left - 4) * padProgress), completeBtn.bottom - 1},
                  completeCommitted ? obsidian::SuccessInk : primaryGold ? obsidian::IvoryInk : obsidian::Gold, 1);
        }
        addHit(completeBtn, Action::Complete);
        bottomY = completeBtn.top - S(12);

        // 分隔线 + 库街区来源链接与状态行
        c.Rule(padX, bottomY, w - padX, bottomY + 1, obsidian::Hairline);
        bottomY -= S(28);
        if (!free && !detail.source.empty()) {
            RECT srcBtn{padX, bottomY, padX + S(136), bottomY + S(24)};
            const bool srcHot = hover == Action::Source;
            c.Label(srcBtn, Choose(L"在库街区查看原帖 ↗", L"Open on KuroBBS ↗"), S(13),
                    srcHot ? obsidian::GoldHighlight : obsidian::Gold);
            addHit(srcBtn, Action::Source);
        }
        const std::wstring rightStatus = !detail.status.empty() ? detail.status
            : (hasCustomPos ? Choose(L"已记忆自定义位置", L"Custom position saved") : L"");
        if (!rightStatus.empty()) {
            c.Label({free ? padX : padX + S(140), bottomY, w - padX, bottomY + S(24)},
                    rightStatus, S(13), obsidian::InkMuted, false, false, !free);
        }

        // 滚动内容视口：图集在上、文字说明在下（与黑曜石定稿 missing-guide-left-panel.png 对齐）
        viewport = {padX, hdrH + S(12), w - padX, bottomY - S(8)};
        const int innerW = viewport.right - viewport.left;
        const auto& text = DisplayedText();
        const int bodyH = Measure(c.dc, text, innerW, S(14), obsidian::InkPrimary);
        line = S(20);
        const int translationH = detail.translatedText.empty() ? 0 : S(30);
        const int galleryH = count ? S(220) : 0;
        const int linkH = detail.link.empty() ? 0 : S(36);
        const int extent = (galleryH ? galleryH + S(14) : 0) + translationH + bodyH + S(10) + linkH;
        const int viewH = viewport.bottom - viewport.top;
        if (viewH < line) throw std::runtime_error("guide viewport");
        limit = std::max(0, extent - viewH);
        scroll = std::clamp(scroll, 0, limit);

        const int savedDc = SaveDC(c.dc);
        IntersectClipRect(c.dc, viewport.left, viewport.top, viewport.right, viewport.bottom);
        int y = viewport.top - scroll;

        if (count) {
            RECT box{viewport.left, y, viewport.right, y + galleryH};
            c.Frame(box, obsidian::BgFooter, obsidian::Hairline, S(4), 1);
            RECT innerBox{box.left + 1, box.top + 1, box.right - 1, box.bottom - 1};
            paintPhoto(innerBox);
            if (thumb) addHit(innerBox, Action::Enlarge, true);

            // 左下角悬浮页码/翻页微条 ‹ 1/3 ›
            const int pillH = S(26), pillY = box.bottom - pillH - S(8);
            RECT pager{box.left + S(8), pillY, box.left + S(100), pillY + pillH};
            c.Frame(pager, obsidian::OverlayPill, obsidian::BorderOuter, S(4), 1);
            RECT prevR{pager.left, pager.top, pager.left + S(26), pager.bottom};
            RECT nextR{pager.right - S(26), pager.top, pager.right, pager.bottom};
            c.Label(prevR, L"‹", S(15), page > 0 ? (hover == Action::Back ? obsidian::Gold : obsidian::InkPrimary) : obsidian::DisabledInk, true, true);
            c.Label({prevR.right, pager.top, nextR.left, pager.bottom}, num + L"/" + total, S(13), obsidian::InkPrimary, false, true);
            c.Label(nextR, L"›", S(15), page + 1 < count ? (hover == Action::Forward ? obsidian::Gold : obsidian::InkPrimary) : obsidian::DisabledInk, true, true);
            // 先对整个页码微条占位拦截点击，防止禁用态翻页箭头或页码文字穿透触发下层大图放大。
            addHit(pager, Action::None, true);
            if (page > 0) addHit(prevR, Action::Back, true);
            if (page + 1 < count) addHit(nextR, Action::Forward, true);

            // 右下角悬浮「放大图片」微钮
            if (thumb) {
                RECT zoomPill{box.right - S(88), pillY, box.right - S(8), pillY + pillH};
                const bool zHot = hover == Action::Enlarge;
                c.Frame(zoomPill, zHot ? obsidian::BgHover : obsidian::OverlayPill,
                        zHot ? obsidian::Gold : obsidian::BorderOuter, S(4), 1);
                c.Label(zoomPill, Choose(L"放大图片", L"Enlarge"), S(13), zHot ? obsidian::Gold : obsidian::InkPrimary, false, true);
                addHit(zoomPill, Action::Enlarge, true);
            }
            y = box.bottom + S(14);
        }

        if (translationH) {
            RECT tr{viewport.left, y, viewport.left + S(160), y + S(24)};
            c.Label(tr, showOriginal ? L"Show English" : L"Show Chinese original", S(12),
                    hover == Action::Translate ? obsidian::GoldHighlight : obsidian::Gold);
            addHit(tr, Action::Translate, true);
            y += translationH;
        }

        RECT paragraph{viewport.left, y, viewport.right, y + bodyH};
        Measure(c.dc, text, innerW, S(14), obsidian::InkPrimary, &paragraph);
        y += bodyH + S(10);

        if (!detail.link.empty()) {
            RECT linkR{viewport.left, y, viewport.left + S(128), y + S(28)};
            c.Label(linkR, Choose(L"打开攻略链接 ↗", L"Open guide link ↗"), S(12),
                    hover == Action::Link ? obsidian::GoldHighlight : obsidian::Gold);
            addHit(linkR, Action::Link, true);
        }
        RestoreDC(c.dc, savedDc);

        bar = {};
        if (limit) {
            const int length = std::max(S(14), viewH * viewH / extent);
            const int top = viewport.top + (viewH - length) * scroll / limit;
            bar = {w - S(7), top, w - S(4), top + length};
            c.Box(bar, obsidian::HairlineStrong, S(2));
        }

        BitBlt(dc, 0, 0, w, h, c.dc, 0, 0, SRCCOPY);
    }

    Action Hit(POINT p) const {
        // 反向命中测试，让悬浮于图片之上的页码与放大微钮优先响应。
        for (auto it = buttons.rbegin(); it != buttons.rend(); ++it)
            if (PtInRect(&it->first, p)) return it->second;
        return Action::None;
    }

    LRESULT Message(UINT m, WPARAM wp, LPARAM lp) {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        switch (m) {
        case WM_ERASEBKGND: return 1;
        case WM_PRINTCLIENT: Paint(reinterpret_cast<HDC>(wp), true); return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint;
            HDC dc = BeginPaint(hwnd, &paint);
            try { Paint(dc, false); } catch (...) { EndPaint(hwnd, &paint); throw; }
            EndPaint(hwnd, &paint);
            return 0;
        }
        case ImageReady:
            if (!loader) return 0;
            if (auto pixels = loader->Take(wp)) {
                if (!preview && bool(lp) != expanded) return 0;
                const bool upgradingToLarge = lp != 0 && bool(thumb);
                auto& target = lp ? large : thumb;
                target = std::move(*pixels);
                photoFailed = !target && !preview;
                if (preview && (!target || expanded)) {
                    if (!target) Note("preview-decode-failed");
                    action(Action::Original);
                } else if (target) {
                    photoStatus.clear();
                    photoFadeCache.reset();
                    // 新解码完成的攻略图/高清大图平滑淡入，复用单次缩放缓存，定时器失败直接显示最终图。
                    if (IsWindowVisible(hwnd) && SystemAnimationsEnabled()) {
                        photoFadeStart = GetTickCount64();
                        photoFadeDuration = upgradingToLarge ? 110 : 120;
                        photoFadeOverThumb = upgradingToLarge;
                        if (!StartMotionTimer()) {
                            photoFadeStart = 0;
                            photoFadeOverThumb = false;
                        }
                    }
                } else {
                    Note("photo-decode-failed");
                    photoStatus = Choose(L"图片无法显示，可在库街区查看", L"View this image on KuroBBS.");
                }
                Draw();
            }
            return 0;
        case WM_LBUTTONDOWN:
            pressed = Hit(pt);
            // 仅在真正按住顶栏拖动时冻结当前视觉坐标；普通按钮点击先吸附目标位，避免放大后固化滑入偏移。
            if (pressed == Action::None && pt.y < headerBottom) {
                CancelEnterMotion(false);
                SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            } else {
                CancelEnterMotion(true);
                if (pressed != Action::None) {
                    SetCapture(hwnd);
                    Draw();
                } else if (expanded || !IsRectEmpty(&bar) && pt.x >= bar.left - S(4) && pt.x <= bar.right + S(4)) {
                    SetCapture(hwnd); dragging = true; barDrag = !expanded; last = pt;
                    if (barDrag) SetScrollImmediate(scroll);
                }
            }
            return 0;
        case WM_EXITSIZEMOVE:
            if (!expanded && lastBase.right > lastBase.left) {
                RECT currentRect{};
                if (GetWindowRect(hwnd, &currentRect)) {
                    saved = currentRect;
                    if (PlacementStore::CaptureAndSave(placementKey, currentRect, lastBase))
                        hasCustomPos = true;
                    Draw();
                }
            }
            return 0;
        case WM_LBUTTONUP: {
            const auto op = std::exchange(pressed, Action::None);
            if (GetCapture() == hwnd) ReleaseCapture();
            Draw();
            if (op != Action::None && op == Hit(pt)) {
                if (op == Action::ResetPos) ResetPosition();
                else action(op);
            }
            return 0;
        }
        case WM_CAPTURECHANGED: dragging = false; pressed = Action::None; Draw(); return 0;
        case WM_MOUSELEAVE: hover = Action::None; Draw(); return 0;
        case WM_MOUSEMOVE:
            if (dragging) {
                if (barDrag) SetScrollImmediate(scroll + int((pt.y - last.y) * double(limit) / std::max<LONG>(1, viewport.bottom - viewport.top - bar.bottom + bar.top)));
                else { panX += pt.x - last.x; panY += pt.y - last.y; photoFadeCache.reset(); }
                last = pt; Draw();
            } else if (hover != Hit(pt)) {
                hover = Hit(pt);
                TRACKMOUSEEVENT event{sizeof(event), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&event);
                Draw();
            }
            SetCursor(LoadCursorW(nullptr, hover == Action::None ? IDC_ARROW : IDC_HAND));
            return 0;
        case WM_MOUSEWHEEL:
            if (expanded) Zoom(std::pow(1.25, GET_WHEEL_DELTA_WPARAM(wp) / 120.));
            else SmoothScroll(-3 * line * GET_WHEEL_DELTA_WPARAM(wp) / 120);
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_UP || wp == VK_DOWN) SmoothScroll(wp == VK_UP ? -line : line);
            if (!(lp & (1LL << 30))) {
                if (wp == VK_RETURN) action(expanded ? Action::Dismiss : Action::Enlarge);
                if (wp == VK_ESCAPE && expanded) action(Action::Dismiss);
                if (expanded && (wp == VK_LEFT || wp == VK_RIGHT)) action(wp == VK_LEFT ? Action::Back : Action::Forward);
            }
            return 0;
        case WM_CLOSE: action(Action::Dismiss); return 0;
        case WM_TIMER:
            if (wp == holdTimer && holdStart) {
                if (GetTickCount64() - holdStart >= 600) { Hold(false); action(Action::Skip); }
                else Draw();
            } else if (wp == motionTimer) {
                bool needDraw = false;
                const ULONGLONG now = GetTickCount64();
                if (enterStart) {
                    const double t = double(now - enterStart) / std::max(1, enterDuration);
                    UpdateEnterMotion(t);
                }
                if (photoFadeStart) {
                    if (now - photoFadeStart >= ULONGLONG(std::max(1, photoFadeDuration))) {
                        photoFadeStart = 0;
                        photoFadeOverThumb = false;
                        photoFadeCache.reset();
                    }
                    needDraw = true;
                }
                if (std::abs(scrollTarget - scrollCurrent) > 0.6) {
                    scrollCurrent += (scrollTarget - scrollCurrent) * 0.28;
                    scroll = std::clamp(int(std::lround(scrollCurrent)), 0, limit);
                    needDraw = true;
                } else if (scrollCurrent != scrollTarget) {
                    scrollCurrent = scrollTarget;
                    scroll = std::clamp(int(std::lround(scrollCurrent)), 0, limit);
                    needDraw = true;
                }
                if (needDraw) RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
                StopMotionTimerIfIdle();
            }
            return 0;
        default: return DefWindowProcW(hwnd, m, wp, lp);
        }
    }

    static LRESULT CALLBACK Procedure(HWND wnd, UINT msg, WPARAM w, LPARAM l) {
        auto self = reinterpret_cast<Window*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
        if (!self) return DefWindowProcW(wnd, msg, w, l);
        try { return self->Message(msg, w, l); }
        catch (...) { self->failed = true; Note("native-window-failed"); return 0; }
    }

public:
    HWND hwnd{};
    Detail detail;
    std::string iconPath;
    std::function<void(Action)> action;
    PadButtons padLabels;
    bool failed = false, expanded = false, skip = false, completed = false, free = false, pad = false, assistant = false, loading = false, padCommitted = false;
    int page = 0;
    double padProgress = 0;
    std::string padHoldAction;

    Window() {
        WNDCLASSW wc{};
        wc.lpszClassName = L"IMao.CoreHost.MarkerGuide";
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpfnWndProc = Procedure;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) throw std::runtime_error("guide class");
        hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED, wc.lpszClassName, Choose(L"点位攻略 · IMao", L"Marker guide · IMao"),
            WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
        if (!hwnd) throw std::runtime_error("guide window");
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        // 显式关闭 Win11 系统外框与系统圆角，改由 SetWindowRgn 自裁 4px 圆角 + GPU 透明淡入，杜绝残影框与裁切撕裂。
        DWORD noRound = 1; // DWMWCP_DONOTROUND
        DWORD noBorder = 0xFFFFFFFEu; // DWMWA_COLOR_NONE
        DwmSetWindowAttribute(hwnd, 33, &noRound, sizeof(noRound));
        DwmSetWindowAttribute(hwnd, 34, &noBorder, sizeof(noBorder));
    }
    ~Window() {
        if (motionRunning && hwnd) KillTimer(hwnd, motionTimer);
        SetHighResTimer(false);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        loader.reset();
        DestroyWindow(hwnd);
    }

    bool HasCustomPosition() const { return hasCustomPos; }

    // 清除持久化自定义位置并立刻回弹至默认左侧停靠位。
    void ResetPosition() {
        CancelEnterMotion(false);
        PlacementStore::Clear(placementKey);
        saved = {};
        hasCustomPos = false;
        if (!expanded && anchor.right > anchor.left) Position(false, true, true);
        Draw();
    }

    // 供自动化测试按语义查真实按钮中心坐标，避免脆弱像素硬编码。
    std::optional<POINT> ButtonCenter(Action op) const {
        for (auto it = buttons.rbegin(); it != buttons.rend(); ++it)
            if (it->second == op)
                return POINT{(it->first.left + it->first.right) / 2, (it->first.top + it->first.bottom) / 2};
        return std::nullopt;
    }

    void Draw() { InvalidateRect(hwnd, nullptr, FALSE); }
    void Zoom(double factor) {
        if (factor <= 0) ResetZoom();
        else zoom = std::clamp(zoom * factor, 1., 6.);
        photoFadeCache.reset();
        Draw();
    }
    void ScrollPad(int x, int y) { Scroll(S(x), S(y)); }
    void Scroll(int x, int y) {
        if (expanded) { panX -= x; panY -= y; photoFadeCache.reset(); Draw(); return; }
        SetScrollImmediate(scroll + y);
        Draw();
    }
    void SmoothScroll(int dy) {
        if (expanded) return;
        scrollTarget = std::clamp(scrollTarget + dy, 0.0, double(limit));
        if (!SystemAnimationsEnabled() || !StartMotionTimer()) {
            SetScrollImmediate(int(std::lround(scrollTarget)));
            Draw();
            return;
        }
    }
    // 当用户在设置页拖动 Guide 缩放滑条时，实时重排当前已打开的攻略窗口。
    void SyncScale() {
        if (!expanded && anchor.right > anchor.left && OverlayUiScale::Percent(OverlayUiScale::Part::Guide) != lastScalePercent) {
            CancelEnterMotion(false);
            Position(false, false, true);
            Draw();
        }
    }
    void Hold(bool down) {
        if (down && skip && !expanded && !holdStart) {
            holdStart = GetTickCount64();
            if (!SetTimer(hwnd, holdTimer, 30, nullptr)) throw std::runtime_error("guide timer");
        } else if (!down && holdStart) { KillTimer(hwnd, holdTimer); holdStart = 0; Draw(); }
    }
    bool HasPreview() const { return bool(thumb); }
    // 方案 1：放大看图期间在原图未解码完成前无缝延续缩略图，彻底消除“正在加载图片…”黑帧闪烁。
    const Pixels& DisplayedPhoto() const { return expanded && large && !photoFailed ? large : thumb; }
    const std::wstring& DisplayedName() const {
        return showOriginal || detail.translatedName.empty() ? detail.name : detail.translatedName;
    }
    const std::wstring& DisplayedText() const {
        return showOriginal || detail.translatedText.empty() ? detail.description : detail.translatedText;
    }
    void ToggleTranslation() {
        if (detail.translatedText.empty() || expanded) return;
        showOriginal = !showOriginal;
        SetScrollImmediate(0);
        Draw();
    }
    void ClearPhoto() {
        if (loader) loader->Cancel();
        current.clear(); preview = false; photoFailed = false; large = {}; thumb = {}; ResetZoom();
        photoFadeStart = 0; photoFadeOverThumb = false; photoFadeCache.reset();
        photoStatus = detail.pictures.empty() ? L"" : Choose(L"正在加载图片…", L"Loading image…");
        Draw();
    }
    void ShowPhoto(fs::path file, bool isPreview = false) {
        photoFailed = file.empty();
        if (file.empty()) { photoStatus = Choose(L"图片暂时无法加载，可刷新或在库街区查看", L"Image unavailable. Reload or open KuroBBS."); Draw(); return; }
        current = std::move(file);
        preview = isPreview;
        if (!loader) loader = std::make_unique<Loader>(hwnd);
        const bool full = expanded && !preview;
        loader->Load(current, full ? 4096 : UINT(S(400)), full ? 2880 : UINT(S(240)), full);
        Draw();
    }
    bool Expand(bool open) {
        if (open == expanded || (open && !thumb)) return false;
        Hold(false);
        CancelEnterMotion(true);
        if (open) GetWindowRect(hwnd, &saved);
        expanded = open;
        photoFailed = false;
        photoFadeStart = 0;
        photoFadeOverThumb = false;
        photoFadeCache.reset();
        ResetZoom();
        large = {};
        if (loader) loader->Cancel();
        // 放大时已有缩略图可直接呈现，仅在底部状态提示高清原图加载中，不再盖住整块黑底占位。
        if (open) photoStatus = Choose(L"正在加载高清原图…", L"Loading high-res image…");
        else if (thumb) photoStatus.clear();
        SetWindowTextW(hwnd, open ? Choose(L"攻略图片 · IMao", L"Guide image · IMao") : Choose(L"点位攻略 · IMao", L"Marker guide · IMao"));
        const bool animate = IsWindowVisible(hwnd) != FALSE;
        Position(open, false, !animate);
        // 放大/缩小从 Alpha=48 起柔和上浮淡入，避免整窗瞬间完全消失 1 帧。
        if (animate) BeginEnterMotion(open ? 185 : 155, open ? 0 : -S(14), open ? S(18) : 0, 48);
        if (open && preview) {
            action(Action::Original);
        } else if (open || !thumb) {
            if (!current.empty()) ShowPhoto(current, preview);
        }
        Draw();
        return true;
    }
    void Show(RECT game) {
        const bool wasVisible = IsWindowVisible(hwnd) != FALSE;
        anchor = game;
        if (wasVisible) {
            CancelEnterMotion(false);
            Position(false, false, true);
            SetWindowAlpha(255);
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        } else {
            Position(false, false, false);
            BeginEnterMotion(175, -S(18), 0);
        }
    }
};
} // namespace guide
