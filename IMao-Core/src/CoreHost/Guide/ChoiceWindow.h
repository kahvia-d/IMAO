#pragma once
#include "Canvas.h"
#include "PlacementStore.h"
#include "../../Runtime/OverlayUiScale.h"
#include "../../Runtime/DisplayLanguage.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <timeapi.h>
#include <deque>
#pragma comment(lib, "winmm.lib")

namespace guide {
using DisplayLanguage::Choose;

// 黑曜石点位助手 / 收集多候选 / 攻略多候选浮窗。
// 支持真实点位图标（暗底裸绘、象牙白聚焦行垫暗托底）、自由拖动并按类别持久化记忆位置
// （assistant 与 chooser 独立存储），以及顶栏「复位默认位置」准星微钮。
class ChoiceWindow {
    static constexpr UINT_PTR motionTimer = 1;
    std::unique_ptr<Canvas> surface;
    std::deque<std::string> commands;
    double scale = 1.;
    int hover = -1, pressed = -1, top = 0, visible = 1;
    int listTop = 0, listStep = 66, footerTop = 0;
    RECT closeRect{}, resetPosRect{}, collectAllRect{}, auxBackRect{};
    RECT lastBounds{}, lastArea{};
    bool hasCustomPos = false;
    bool everPlaced = false;
    bool motionRunning = false;
    bool highResTimer = false;
    int winX = 0, winY = 0, winW = 0, winH = 0;
    int lastScalePercent = 0;
    ULONGLONG enterStart = 0;
    double enterSlidePx = 0.;
    ULONGLONG focusStart = 0;
    double focusYFrom = 0., focusYTo = 0., focusYCur = 0.;
    bool focusSliding = false;

    int S(int value) const { return int(std::lround(scale * value)); }
    const char* PlacementKey() const { return assistantControls ? "assistant" : "chooser"; }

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

    void StopMotionTimerIfIdle() {
        if (!motionRunning || !hwnd) return;
        if (!enterStart && !focusSliding) {
            KillTimer(hwnd, motionTimer);
            motionRunning = false;
            SetHighResTimer(false);
        }
    }

    void UpdateEnterMotion(double rawT, bool& needDraw) {
        const double t = std::clamp(rawT, 0.0, 1.0);
        const double ease = 1.0 - std::pow(1.0 - t, 3.0);
        const double alphaT = std::clamp(t / 0.85, 0.0, 1.0);
        const double alphaEase = alphaT * alphaT * (3.0 - 2.0 * alphaT);
        if (t >= 1.0) {
            enterStart = 0;
            enterSlidePx = 0.;
            SetWindowAlpha(255);
            needDraw = true;
            return;
        }
        enterSlidePx = S(10) * (1.0 - ease);
        SetWindowAlpha(BYTE(std::clamp(int(std::lround(255.0 * alphaEase)), 0, 255)));
        needDraw = true;
    }

    // 收集多点位候选窗的「一键收集本组全部」作为独立置顶香槟金 CTA 绘制，不混入普通列表行。
    int CollectAllIndex() const {
        if (!rows.empty() && rows.back().action == "CompleteAll") return int(rows.size()) - 1;
        return -1;
    }
    int ListRowCount() const {
        const int ca = CollectAllIndex();
        return ca >= 0 ? ca : int(rows.size());
    }

    int Hit(LPARAM at) const {
        // 首次 WM_PAINT 前可能先到达鼠标消息，绝不解引用尚未创建的 surface。
        RECT client{};
        if (!hwnd || !GetClientRect(hwnd, &client) || client.right <= 0 || client.bottom <= 0) return -1;
        const POINT p{GET_X_LPARAM(at), GET_Y_LPARAM(at)};
        if (PtInRect(&closeRect, p)) return -2;
        if (PtInRect(&resetPosRect, p)) return -5;
        if (!IsRectEmpty(&auxBackRect) && PtInRect(&auxBackRect, p)) return -3;
        const int ca = CollectAllIndex();
        if (ca >= 0 && !IsRectEmpty(&collectAllRect) && PtInRect(&collectAllRect, p)) return ca;
        const int listCount = ListRowCount();
        // 进场滑入期间命中测试与绘制共享同一 enterOffsetY，保证鼠标所见即所点。
        const int enterOffsetY = enterStart ? int(std::lround(enterSlidePx)) : 0;
        const int adjY = p.y - enterOffsetY;
        if (p.x < S(16) || p.x >= client.right - S(16) || adjY < listTop || listStep <= 0) return -1;
        const int rel = adjY - listTop;
        const int row = rel / listStep;
        if (row < 0 || row >= visible || rel % listStep >= listStep - S(8)) return -1;
        return row + top < listCount ? row + top : -1;
    }

    void Paint(HDC target, bool forPrintClient = false) {
        RECT r{};
        GetClientRect(hwnd, &r);
        if (r.right < S(64) || r.bottom < S(64)) return;
        if (!surface || r.right != surface->w || r.bottom != surface->h)
            surface = std::make_unique<Canvas>(r.right, r.bottom);
        auto& c = *surface;
        c.smoothText = true;
        const int w = r.right, h = r.bottom;
        const int padX = S(16);
        const int hdrH = S(46);
        const int footH = S(42);
        footerTop = h - footH;
        closeRect = resetPosRect = collectAllRect = auxBackRect = {};

        // 1. 黑曜石主底面 + 1px 细银外框
        c.Frame(r, obsidian::BgMain, obsidian::BorderOuter, S(5), 1);

        // 2. 顶栏（抓手 + 菱形 + 标题 + 计数 + 复位默认位置 + 关闭）
        c.Rule(1, hdrH, w - 1, hdrH + 1, obsidian::Hairline);
        c.Grip(S(10), (hdrH - S(12)) / 2, S(4), S(2), RGB(0x52, 0x57, 0x63));
        c.Diamond(S(26), hdrH / 2, S(3), obsidian::Gold);

        closeRect = {w - S(36), (hdrH - S(26)) / 2, w - S(8), (hdrH + S(26)) / 2};
        if (hover == -2) c.Frame(closeRect, obsidian::BgHover, obsidian::HairlineStrong, S(4), 1);
        c.Label(closeRect, L"×", S(17), hover == -2 ? obsidian::InkPrimary : obsidian::InkSecondary, false, true);

        int rx = closeRect.left - S(6);
        c.Rule(rx, S(12), rx + 1, hdrH - S(12), obsidian::HairlineStrong);
        rx -= S(6);

        resetPosRect = {rx - S(26), (hdrH - S(26)) / 2, rx, (hdrH + S(26)) / 2};
        const bool posHot = hover == -5;
        if (hasCustomPos || posHot) {
            c.Frame(resetPosRect, posHot ? obsidian::BgWarmHover : obsidian::BgWarmWash,
                    posHot ? obsidian::Gold : obsidian::BorderWarmWash, S(4), 1);
        }
        c.CrosshairIcon((resetPosRect.left + resetPosRect.right) / 2, (resetPosRect.top + resetPosRect.bottom) / 2,
                        S(6), (hasCustomPos || posHot) ? obsidian::Gold : obsidian::InkMuted, std::max(1, S(1)));
        rx = resetPosRect.left - S(8);

        const int listCount = ListRowCount();
        std::wstring badge = headerBadge;
        if (badge.empty() && listCount > 0)
            badge = std::to_wstring(std::min(selected + 1, listCount)) + L" / " + std::to_wstring(listCount);
        const int badgeW = badge.empty() ? 0 : S(94);
        if (badgeW > 0)
            c.Label({rx - badgeW, 0, rx, hdrH}, badge, S(13), obsidian::Gold, false, false, true);
        c.Label({S(36), 0, rx - badgeW - S(6), hdrH}, title, S(16), obsidian::InkPrimary, true);

        // 3. 顶部精简说明文案（空则省略，节省空间）
        const std::wstring topText = (prompt ? padLabels.Format(notice) : notice) + supplement;
        int y = hdrH + S(10);
        if (!topText.empty()) {
            const int noticeH = std::max(S(20), listTop - y - S(6));
            Canvas::DrawLabel(c.dc, {padX, y, w - padX, y + noticeH}, topText, S(13), obsidian::InkSecondary, false,
                              DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);
        }

        // 4. 列表卡片行（支持真实图标、双层裁剪象牙白聚焦滑块、已完成沉暗态）
        const int caIdx = CollectAllIndex();
        const bool drawSlidePlate = focusVisible && focusSliding && selected >= top && selected < top + visible &&
            selected < listCount && rows[selected].enabled;
        auto paintRowContent = [&](int at, RECT card, int rowH, bool inverted, bool hot) {
            const auto& row = rows[at];
            int textX = card.left + S(14);
            if (!row.iconPath.empty()) {
                if (const Pixels* icon = IconCache::ThreadLocal().Get(row.iconPath, UINT(std::max(24, S(34))))) {
                    const int traySize = S(34);
                    RECT tray{card.left + S(12), card.top + (rowH - traySize) / 2,
                              card.left + S(12) + traySize, card.top + (rowH + traySize) / 2};
                    if (inverted) c.Box(tray, obsidian::IconTrayDark, S(4));
                    // 固定 S(3) 图标内边距，杜绝象牙白滑块扫过时图标尺寸 2px↔3px 跳变。
                    const int inset = S(3);
                    c.AlphaIcon({tray.left + inset, tray.top + inset, tray.right - inset, tray.bottom - inset}, *icon);
                    textX = tray.right + S(12);
                }
            }
            // 收集模式下固定右侧文案预留宽度，防止象牙白滑块穿过长标题时省略号截断位置突变。
            int rightReserve = row.completed ? S(82)
                : (collectMode && row.action.starts_with("point")) ? S(78) : S(28);
            if (row.completed) {
                c.Label({card.right - rightReserve, card.top, card.right - S(12), card.bottom},
                        Choose(L"✓ 已完成", L"✓ Done"), S(13), obsidian::Gold, false, false, true);
            } else if (inverted && collectMode && row.action.starts_with("point")) {
                c.Label({card.right - rightReserve, card.top, card.right - S(12), card.bottom},
                        Choose(L"确认完成", L"Mark"), S(13), obsidian::IvoryInk, true, false, true);
            } else if (row.enabled) {
                c.Label({card.right - S(28), card.top, card.right - S(8), card.bottom},
                        L"›", S(19), inverted ? obsidian::IvoryInk : hot ? obsidian::Gold : obsidian::InkMuted, false, true);
            }
            const COLORREF mainCol = inverted ? obsidian::IvoryInk
                : row.completed || !row.enabled ? obsidian::InkMuted : obsidian::InkPrimary;
            const COLORREF subCol = inverted ? obsidian::IvorySub : obsidian::InkSecondary;
            if (row.meta.empty()) {
                // 统一底图与裁剪象牙白层的字重（不随 inverted 突变），彻底消除滑移期字重接缝。
                c.Label({textX, card.top, card.right - rightReserve, card.bottom}, row.label, S(15), mainCol, !row.completed);
            } else {
                c.Label({textX, card.top + S(6), card.right - rightReserve, card.top + S(31)}, row.label, S(15), mainCol, true);
                c.Label({textX, card.top + S(32), card.right - rightReserve, card.bottom - S(5)}, row.meta, S(13), subCol);
            }
        };

        // 进场动效期间对列表视口施加轻柔上浮偏移（窗口物理外框保持静止，确保 GetWindowRect 与鼠标命中 100% 稳定）。
        const int enterOffsetY = (!forPrintClient && enterStart) ? int(std::lround(enterSlidePx)) : 0;
        const int listClipSaved = SaveDC(c.dc);
        if (enterOffsetY != 0)
            IntersectClipRect(c.dc, padX, listTop - S(2), w - padX, footerTop - (caIdx >= 0 ? S(52) : S(4)));

        // 第一遍：先画全部列表行底色与暗底内容（静止态聚焦行直接画象牙白；滑移态全部先按暗底浅字画好）
        for (int n = 0; n < visible && top + n < listCount; ++n) {
            const int at = top + n;
            const int rowY = listTop + n * listStep + enterOffsetY;
            const int rowH = listStep - S(8);
            const auto& row = rows[at];
            // 仅在显式键盘/手柄焦点模式下绘制象牙白聚焦板，彻底消除鼠标悬停反转（hover < 0 伪激活）。
            const bool active = focusVisible && selected == at && row.enabled;
            const bool hot = hover == at && row.enabled;
            const bool down = pressed == at && hover == at && row.enabled;
            RECT card{padX, rowY, w - padX, rowY + rowH};

            if (active && !drawSlidePlate) {
                c.Box(card, obsidian::IvoryPlate, S(4));
                c.Box({card.left + S(2), card.top + S(8), card.left + S(5), card.bottom - S(8)}, obsidian::IvoryInk, 1);
            } else if (row.completed) {
                // 助手模式下已完成点位仍可点击看攻略，悬停/按下时给出清晰微亮反馈。
                const COLORREF fill = down ? obsidian::BgFooter : hot ? obsidian::BgHover : obsidian::BgDimRow;
                const COLORREF border = hot ? obsidian::ShoulderBorder : obsidian::Hairline;
                c.Frame(card, fill, border, S(4), 1);
                c.Box({card.left + 1, card.top + S(8), card.left + S(3), card.bottom - S(8)}, obsidian::BorderWarmWash, 0);
            } else {
                const COLORREF fill = down ? obsidian::BgFooter : hot ? obsidian::BgHover : obsidian::BgRaised;
                const COLORREF border = hot ? obsidian::ShoulderBorder : obsidian::Hairline;
                c.Frame(card, fill, border, S(4), 1);
            }
            paintRowContent(at, card, rowH, active && !drawSlidePlate, hot);
        }

        // 第二遍（仅滑移中）：绘象牙白滑块后按滑块矩形精确裁剪并反色深字重绘，彻底杜绝白底白字。
        if (drawSlidePlate) {
            const int rowH = listStep - S(8);
            const int sy = int(std::lround(focusYCur)) + enterOffsetY;
            RECT plate{padX, sy, w - padX, sy + rowH};
            c.Box(plate, obsidian::IvoryPlate, S(4));
            c.Box({plate.left + S(2), plate.top + S(8), plate.left + S(5), plate.bottom - S(8)}, obsidian::IvoryInk, 1);
            const int savedDc = SaveDC(c.dc);
            IntersectClipRect(c.dc, plate.left, plate.top, plate.right, plate.bottom);
            for (int n = 0; n < visible && top + n < listCount; ++n) {
                const int at = top + n;
                const int rowY = listTop + n * listStep + enterOffsetY;
                RECT card{padX, rowY, w - padX, rowY + rowH};
                if (card.bottom <= plate.top || card.top >= plate.bottom) continue;
                paintRowContent(at, card, rowH, true, false);
            }
            RestoreDC(c.dc, savedDc);
        }
        RestoreDC(c.dc, listClipSaved);

        // 极简滚动条
        if (listCount > visible) {
            const int track = visible * listStep - S(8);
            const int len = std::max(S(14), track * visible / listCount);
            const int sy = listTop + (track - len) * top / std::max(1, listCount - visible);
            c.Box({w - S(7), sy, w - S(4), sy + len}, obsidian::HairlineStrong, S(2));
        }

        // 5. 收集候选窗底部置顶香槟金 CTA（「一键收集本组全部」：手柄仅经长按 X 触发，鼠标可直接点击）
        if (caIdx >= 0) {
            const auto& ca = rows[caIdx];
            const int btnH = S(42);
            collectAllRect = {padX, footerTop - btnH - S(10), w - padX, footerTop - S(10)};
            const bool hot = hover == caIdx && ca.enabled;
            const bool down = pressed == caIdx && hover == caIdx && ca.enabled;
            if (ca.enabled) {
                const COLORREF fill = down ? obsidian::GoldPress : hot ? obsidian::GoldHighlight : obsidian::Gold;
                c.Frame(collectAllRect, fill, hot ? obsidian::GoldHighlight : obsidian::Gold, S(4), 1);
                c.Rule(collectAllRect.left + 2, collectAllRect.top + 1, collectAllRect.right - 2, collectAllRect.top + 2, obsidian::GoldHighlight);
                if (usePad) {
                    const int kx = collectAllRect.left + S(18);
                    c.Keycap(kx, collectAllRect.top + (btnH - S(18)) / 2, S(18), padLabels.Format(L"X"), true);
                    c.Label({kx + S(26), collectAllRect.top, collectAllRect.right - S(12), collectAllRect.bottom},
                            ca.label, S(15), obsidian::IvoryInk, true);
                } else {
                    c.Label(collectAllRect, ca.label, S(15), obsidian::IvoryInk, true, true);
                }
            } else {
                c.Frame(collectAllRect, obsidian::BgRaised, obsidian::Hairline, S(4), 1);
                c.Label(collectAllRect, ca.label, S(15), obsidian::DisabledInk, false, true);
            }
            if (progress > 0.01) {
                c.Box({collectAllRect.left + 2, collectAllRect.bottom + S(2),
                       collectAllRect.left + 2 + int((collectAllRect.right - collectAllRect.left - 4) * progress),
                       collectAllRect.bottom + S(4)}, obsidian::Gold, 1);
            }
        }

        // 6. 沉降脚栏（手柄键帽 / 鼠标点击动作）
        c.Box({1, footerTop, w - 1, h - 1}, obsidian::BgFooter, 0);
        c.Rule(1, footerTop, w - 1, footerTop + 1, obsidian::Hairline);
        const int cy = footerTop + (footH - S(18)) / 2;
        if (assistantControls) {
            // 地图助手职责单一聚焦于光标与附近点位查看，底栏仅保留纯粹的「看攻略」与「返回」。
            int fx = padX;
            c.Keycap(fx, cy, S(18), padLabels.Format(L"A"));
            c.Label({fx + S(24), footerTop, fx + S(96), h}, Choose(L"看攻略", L"Guide"), S(13), obsidian::InkPrimary);
            auxBackRect = {w - S(96), footerTop + S(6), w - padX, h - S(6)};
            if (hover == -3) c.Frame(auxBackRect, obsidian::BgHover, obsidian::HairlineStrong, S(4), 1);
            c.Keycap(auxBackRect.left + S(4), cy, S(18), padLabels.Format(L"B"));
            c.Label({auxBackRect.left + S(28), footerTop, auxBackRect.right, h}, Choose(L"返回", L"Back"), S(13),
                    hover == -3 ? obsidian::InkPrimary : obsidian::InkSecondary);
        } else if (usePad) {
            int fx = padX;
            c.Keycap(fx, cy, S(18), padLabels.Format(L"A"));
            c.Label({fx + S(24), footerTop, fx + S(96), h},
                    collectMode ? Choose(L"完成所选", L"Collect") : Choose(L"打开攻略", L"Guide"), S(13), obsidian::InkPrimary);
            if (collectMode) {
                fx += S(100);
                c.Keycap(fx, cy, S(18), padLabels.Format(L"X"), false, progress);
                c.Label({fx + S(26), footerTop, fx + S(100), h}, Choose(L"长按全收", L"Hold all"), S(13), obsidian::Gold);
            }
            c.Keycap(w - S(98), cy, S(18), padLabels.Format(L"B"));
            c.Label({w - S(74), footerTop, w - padX, h}, Choose(L"返回游戏", L"Game"), S(13), obsidian::InkSecondary);
        } else {
            c.Label({padX, footerTop, w - padX, h}, padLabels.Format(hint), S(13), obsidian::InkSecondary);
        }

        BitBlt(target, 0, 0, c.w, c.h, c.dc, 0, 0, SRCCOPY);
    }

    static LRESULT CALLBACK Procedure(HWND h, UINT msg, WPARAM w, LPARAM l) {
        auto self = reinterpret_cast<ChoiceWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (self) try {
            switch (msg) {
            case WM_PRINTCLIENT: self->Paint(reinterpret_cast<HDC>(w), true); return 0;
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                auto dc = BeginPaint(h, &ps);
                try { self->Paint(dc, false); } catch (...) { self->failed = true; }
                EndPaint(h, &ps);
                return 0;
            }
            case WM_ERASEBKGND: return 1;
            case WM_CLOSE: self->Input("Back"); return 0;
            case WM_MOUSEMOVE:
                if (int at = self->Hit(l); at != self->hover || self->focusVisible) {
                    self->hover = at;
                    self->focusVisible = false;
                    self->focusSliding = false;
                    TRACKMOUSEEVENT track{sizeof(TRACKMOUSEEVENT), TME_LEAVE, h, 0};
                    TrackMouseEvent(&track);
                    self->Draw();
                }
                SetCursor(LoadCursorW(nullptr, self->hover == -1 ? IDC_ARROW : IDC_HAND));
                return 0;
            case WM_MOUSELEAVE:
                self->hover = -1; self->Draw();
                return 0;
            case WM_LBUTTONDOWN:
                self->focusVisible = false;
                self->focusSliding = false;
                self->pressed = self->Hit(l);
                if (self->enterStart) {
                    self->enterStart = 0;
                    self->enterSlidePx = 0.;
                    self->SetWindowAlpha(255);
                    self->StopMotionTimerIfIdle();
                }
                self->Draw();
                if (self->pressed == -1 && GET_Y_LPARAM(l) < self->S(46))
                    return DefWindowProcW(h, WM_NCLBUTTONDOWN, HTCAPTION, GetMessagePos());
                SetCapture(h);
                return 0;
            case WM_EXITSIZEMOVE:
                // 保存与恢复严格统一使用工作区裁剪后的 lastArea 基准矩形，避免跨屏或任务栏交集漂移。
                if (self->lastArea.right > self->lastArea.left) {
                    RECT cur{};
                    if (GetWindowRect(h, &cur)) {
                        if (PlacementStore::CaptureAndSave(self->PlacementKey(), cur, self->lastArea))
                            self->hasCustomPos = true;
                        self->Draw();
                    }
                }
                return 0;
            case WM_CAPTURECHANGED: self->pressed = -1; self->Draw(); return 0;
            case WM_LBUTTONUP: {
                auto at = std::exchange(self->pressed, -1);
                if (GetCapture() == h) ReleaseCapture();
                if (at == self->Hit(l)) {
                    if (at == -2 || at == -3) self->Input("Back");
                    else if (at == -5) self->ResetPosition();
                    else if (at >= 0 && at < int(self->rows.size()) && self->rows[at].enabled) {
                        // 鼠标直接点击底部香槟金「一键收集本组全部」时直接提交 CompleteAll，不把手柄列表焦点移出列表。
                        if (at == self->CollectAllIndex()) {
                            self->Input("CompleteAll");
                        } else {
                            // 鼠标显式点选列表项时直接提交该行动作，避免被隐藏焦点态的键盘/手柄盲按保护吞掉。
                            self->Select(at);
                            if (self->commands.empty()) self->commands.push_back(self->rows[at].action);
                        }
                    }
                }
                return 0;
            }
            case WM_MOUSEWHEEL: {
                // 鼠标滚轮仅滚动列表视口，绝不点亮象牙白焦点板；若原聚焦行滚出视口则失效焦点板，并同步刷新悬停行（P1-B）。
                const int listCount = self->ListRowCount();
                const int maxTop = std::max(0, listCount - self->visible);
                const int dir = GET_WHEEL_DELTA_WPARAM(w) > 0 ? -1 : 1;
                const int nextTop = std::clamp(self->top + dir, 0, maxTop);
                if (nextTop != self->top) {
                    self->top = nextTop;
                    self->focusSliding = false;
                    if (self->selected < listCount && (self->selected < self->top || self->selected >= self->top + self->visible))
                        self->focusVisible = false;
                    POINT pt{};
                    if (GetCursorPos(&pt) && ScreenToClient(h, &pt))
                        self->hover = self->Hit(MAKELPARAM(pt.x, pt.y));
                    else
                        self->hover = -1;
                    self->Draw();
                }
                return 0;
            }
            case WM_KEYDOWN:
                if (w == VK_UP || w == VK_DOWN) self->Input(w == VK_UP ? "Up" : "Down");
                if (!(l & (1L << 30)) && (w == VK_RETURN || w == VK_ESCAPE)) self->Input(w == VK_RETURN ? "Accept" : "Back");
                return 0;
            case WM_TIMER:
                if (w == motionTimer) {
                    bool needDraw = false;
                    const ULONGLONG now = GetTickCount64();
                    if (self->enterStart) {
                        const double t = double(now - self->enterStart) / 165.0;
                        self->UpdateEnterMotion(t, needDraw);
                    }
                    if (self->focusSliding) {
                        // 140ms Smoothstep 滑移曲线，节奏舒展丝滑不跳帧。
                        const double t = std::clamp(double(now - self->focusStart) / 140.0, 0.0, 1.0);
                        const double ease = t * t * (3.0 - 2.0 * t);
                        self->focusYCur = self->focusYFrom + (self->focusYTo - self->focusYFrom) * ease;
                        if (t >= 1.0) { self->focusSliding = false; self->focusYCur = self->focusYTo; }
                        needDraw = true;
                    }
                    if (needDraw) RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
                    self->StopMotionTimerIfIdle();
                }
                return 0;
            }
        } catch (...) { self->failed = true; return 0; }
        return DefWindowProcW(h, msg, w, l);
    }

public:
    HWND hwnd{};
    bool failed = false, assistantControls = false, compact = false, collectMode = false, usePad = false;
    bool focusVisible = false;
    struct Row {
        std::wstring label, meta;
        std::string action;
        bool enabled = true;
        bool completed = false;
        std::string iconPath;
    };
    std::vector<Row> rows;
    PadButtons padLabels;
    bool prompt = false;
    std::wstring title, notice, hint, summary, supplement, headerBadge;
    int selected = 0;
    double progress = 0;

    int ScrollTop() const { return top; }

    // 保留重绘前的滚动偏移（由随后 Refit/Select 统一钳位边界），避免连续点选收集时列表弹回顶部。
    void RestoreScrollTopRaw(int nextTop) {
        top = std::max(0, nextTop);
        focusSliding = false;
    }

    void Notice(std::wstring text) {
        const bool hadNotice = !notice.empty() || !supplement.empty();
        prompt = false;
        supplement.clear();
        notice = std::move(text);
        const bool hasNotice = !notice.empty();
        // 从无顶部提示变为有提示（或反之）时同步重算 listTop，防止提示文字压住首行卡片。
        if (hadNotice != hasNotice && everPlaced) Refit();
    }

    ChoiceWindow() {
        WNDCLASSW wc{};
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"IMao.CoreHost.Choices";
        wc.lpfnWndProc = Procedure;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) throw std::runtime_error("choices class");
        hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED, wc.lpszClassName, Choose(L"点位选择 · IMao", L"Marker choices · IMao"),
            WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
        if (!hwnd) throw std::runtime_error("choices window");
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        // 显式关闭 Win11 系统外框与圆角，由 SetWindowRgn 自裁 4px 圆角 + GPU 透明淡入，杜绝残影框。
        DWORD noRound = 1; // DWMWCP_DONOTROUND
        DWORD noBorder = 0xFFFFFFFEu; // DWMWA_COLOR_NONE
        DwmSetWindowAttribute(hwnd, 33, &noRound, sizeof(noRound));
        DwmSetWindowAttribute(hwnd, 34, &noBorder, sizeof(noBorder));
    }
    ~ChoiceWindow() {
        if (motionRunning && hwnd) KillTimer(hwnd, motionTimer);
        SetHighResTimer(false);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hwnd);
    }

    bool HasCustomPosition() const { return hasCustomPos; }

    void ResetPosition() {
        PlacementStore::Clear(PlacementKey());
        hasCustomPos = false;
        if (lastBounds.right > lastBounds.left) Place(lastBounds, true);
        Draw();
    }

    // 供自动化测试精确点击助手底栏按钮与顶栏复位/关闭钮。
    std::optional<POINT> AuxButtonCenter(int id) const {
        const RECT* rc = id == -3 ? &auxBackRect : id == -5 ? &resetPosRect : id == -2 ? &closeRect : nullptr;
        if (!rc || IsRectEmpty(rc)) return std::nullopt;
        return POINT{(rc->left + rc->right) / 2, (rc->top + rc->bottom) / 2};
    }

    void Place(RECT bounds, bool ignoreSaved = false) {
        MONITORINFO info{sizeof(info)};
        RECT area{};
        if (!GetMonitorInfoW(MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST), &info) ||
            !IntersectRect(&area, &bounds, &info.rcWork)) throw std::runtime_error("choices monitor");
        lastBounds = bounds;
        lastArea = area;
        const int w = area.right - area.left, h = area.bottom - area.top;
        lastScalePercent = OverlayUiScale::Percent(OverlayUiScale::Part::Guide);
        const UINT monitorDpi = PlacementStore::MonitorDpiForRect(bounds, hwnd);
        scale = std::min({OverlayUiScale::Effective(OverlayUiScale::Part::Guide, monitorDpi, w, h), w / 450., h / 460.});
        if (scale < 0.5) throw std::runtime_error("choices bounds");

        const bool hasNotice = !notice.empty() || !supplement.empty();
        const int noticeBlock = hasNotice ? S(!supplement.empty() ? 52 : 30) : S(8);
        listTop = S(46) + S(8) + noticeBlock;
        listStep = S(66);
        const int caReserve = CollectAllIndex() >= 0 ? S(58) : S(6);
        const int fixed = listTop + caReserve + S(42);
        const int listCount = ListRowCount();
        const int minRows = std::max(1, std::min(listCount, 3));
        const int maxFit = std::max(minRows, (h - fixed - S(24)) / listStep);
        visible = std::clamp(listCount, minRows, std::min(maxFit, 8));
        top = std::clamp(top, 0, std::max(0, listCount - visible));
        Select(selected, !focusVisible);
        const int nextW = S(436);
        const int nextH = fixed + visible * listStep;

        int x = area.left + S(16);
        int y = area.top + (h - nextH) / 2;
        if (!ignoreSaved) {
            if (const auto custom = PlacementStore::Load(PlacementKey())) {
                const POINT pt = PlacementStore::Resolve(*custom, area, info.rcWork, nextW, nextH);
                x = pt.x; y = pt.y;
                hasCustomPos = true;
            } else {
                hasCustomPos = false;
            }
        }
        RECT cur{};
        const bool hasCur = everPlaced && GetWindowRect(hwnd, &cur) != FALSE;
        const bool geometryChanged = !hasCur || cur.left != x || cur.top != y ||
            (cur.right - cur.left) != nextW || (cur.bottom - cur.top) != nextH;
        const bool sizeChanged = !hasCur || (cur.right - cur.left) != nextW || (cur.bottom - cur.top) != nextH;
        winX = x; winY = y; winW = nextW; winH = nextH;
        if (geometryChanged) {
            if (!SetWindowPos(hwnd, HWND_TOPMOST, x, y, winW, winH, SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS))
                throw std::runtime_error("choices position");
            if (sizeChanged) ApplyWindowRegion(0, 0, winW, winH, S(4), false);
        }
        everPlaced = true;
        if (IsWindowVisible(hwnd)) {
            // 几何未变时（如 RB 助手 80ms 重试）走普通异步重绘，避免与进场淡入争抢同步 RedrawWindow 引发闪烁。
            if (geometryChanged) RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
            else Draw();
        }
    }

    // 显式在 ShowWindow 时刻启动 165ms 透明淡入 + 内容微上浮，彻底修复旧版在隐藏态提前跑完淡入的问题。
    void BeginEnterMotion() {
        if (!hwnd) return;
        if (!SystemAnimationsEnabled() || winW <= 0 || winH <= 0) {
            ShowImmediate();
            return;
        }
        enterStart = GetTickCount64();
        enterSlidePx = S(10);
        SetWindowAlpha(0);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        if (!StartMotionTimer()) ShowImmediate();
    }

    void ShowImmediate() {
        if (!hwnd) return;
        enterStart = 0;
        enterSlidePx = 0.;
        SetWindowAlpha(255);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        StopMotionTimerIfIdle();
    }

    // 切换列表页与路线菜单页时按新行数重新适配高度，避免 3 项路线菜单出现多余滚动条。
    void Refit() {
        focusSliding = false;
        if (lastBounds.right > lastBounds.left) Place(lastBounds);
    }

    // 实时响应设置页 Guide 缩放滑条变化。
    void SyncScale() {
        if (lastBounds.right > lastBounds.left && OverlayUiScale::Percent(OverlayUiScale::Part::Guide) != lastScalePercent) {
            Place(lastBounds);
            Draw();
        }
    }

    void Draw() { InvalidateRect(hwnd, nullptr, FALSE); }

    void Select(int index, bool preserveViewport = false) {
        const int prevSelected = selected;
        const int prevTop = top;
        const int listCount = ListRowCount();
        // 收集候选窗中，方向焦点严格限定在上方点位列表内，绝不落到底部香槟金全收按钮（全收由长按 X 或鼠标点击触发）。
        const int maxIdx = (collectMode && CollectAllIndex() >= 0 && listCount > 0)
            ? listCount - 1 : std::max(0, int(rows.size()) - 1);
        selected = std::clamp(index, 0, maxIdx);
        if (selected < listCount) {
            if (!preserveViewport) {
                if (selected < top) top = selected;
                if (selected >= top + visible) top = selected - visible + 1;
            }
            top = std::clamp(top, 0, std::max(0, listCount - visible));
            // 仅在同屏可见列表行切换且已首次定位后触发 140ms 象牙白焦框滑移。
            if (everPlaced && focusVisible && prevSelected != selected && prevTop == top &&
                prevSelected >= top && prevSelected < top + visible && prevSelected < listCount &&
                SystemAnimationsEnabled()) {
                focusYFrom = focusSliding ? focusYCur : double(listTop + (prevSelected - top) * listStep);
                focusYTo = double(listTop + (selected - top) * listStep);
                focusYCur = focusYFrom;
                focusStart = GetTickCount64();
                focusSliding = true;
                if (!StartMotionTimer()) { focusSliding = false; focusYCur = focusYTo; }
            } else {
                focusSliding = false;
            }
        } else {
            focusSliding = false;
        }
        Draw();
    }

    void Reset() {
        // 直接清空字段而不经 Notice({}) 触发中途 Refit() 缩高与同步重绘，
        // 彻底消除 RB 助手 80ms 重试时「缩成无提示短窗→又拉回高窗」造成的闪烁与双底栏残影。
        prompt = false;
        notice.clear();
        supplement.clear();
        assistantControls = compact = collectMode = usePad = focusVisible = false;
        summary.clear();
        headerBadge.clear();
        rows.clear();
        commands.clear();
        pressed = hover = -1;
        progress = 0;
        top = selected = 0;
    }

    void Input(const std::string& action) {
        const int prevHover = hover;
        if (hover != -1) { hover = -1; Draw(); }
        if (action == "Left" || action == "Right") return;
        const int step = action == "Up" ? -1 : action == "Down" ? 1 : 0;
        const int navLimit = (collectMode && CollectAllIndex() >= 0) ? ListRowCount() : int(rows.size());
        if (step) {
            focusVisible = true;
            for (int at = selected + step; at >= 0 && at < navLimit; at += step)
                if (rows[at].enabled) { Select(at); break; }
            Draw();
        } else if (commands.empty()) {
            if (action != "Accept") commands.push_back(action);
            else if (selected >= 0 && selected < int(rows.size())) {
                // 1) 若当前选中列表行已被滚轮滚出可见视口，或 2) 隐藏焦点板下存在悬停冲突/处于收集改写模式
                // （collectMode），首次按 A/Enter 绝不静默提交屏外或隐藏旧项：优先同步到当前可见悬停项、
                // 或视口内首个可用项并亮起焦点板等待二次确认（P1-B）。
                const int listCount = ListRowCount();
                const bool offscreen = selected < listCount && (selected < top || selected >= top + visible);
                const bool prevHoverVisible = prevHover >= 0 && prevHover < navLimit && rows[prevHover].enabled &&
                    (prevHover >= listCount || (prevHover >= top && prevHover < top + visible));
                const bool hoverDisagrees = prevHoverVisible && prevHover != selected;
                if (offscreen || (!focusVisible && (hoverDisagrees || collectMode))) {
                    int targetRow = -1;
                    if (prevHoverVisible)
                        targetRow = prevHover;
                    else if (offscreen) {
                        const int visEnd = std::min(listCount, top + visible);
                        for (int at = std::max(0, top); at < visEnd; ++at) {
                            if (rows[at].enabled) { targetRow = at; break; }
                        }
                        if (targetRow < 0) { focusVisible = false; Draw(); return; }
                    } else if (rows[selected].enabled) {
                        targetRow = selected;
                    }
                    if (targetRow >= 0) {
                        Select(targetRow);
                        focusVisible = true;
                    }
                    Draw();
                    return;
                }
                if (!rows[selected].enabled) return;
                // 提交层二次兜底：收集模式下短按 A 绝不执行 CompleteAll（全收须经长按 X 或鼠标点击）。
                if (collectMode && rows[selected].action == "CompleteAll") return;
                commands.push_back(rows[selected].action);
            }
        }
    }

    std::string Take() {
        if (commands.empty()) return {};
        auto action = std::move(commands.front());
        commands.pop_front();
        return action;
    }
};
} // namespace guide
