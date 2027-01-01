using IMao_WinUI.Core.Helpers;
#nullable enable
using IMao_WinUI.Models;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
namespace IMao_WinUI.Services;

internal sealed partial class GameToolsWindow
{
    private const string WindowClass = "IMao.GameTools";
    private static readonly WindowProcedure procedure = Dispatch;
    private static readonly SubclassProcedure editSubclass = EditDispatch;
    [ThreadStatic] private static GameToolsWindow? active;

    // 按 (路径, 目标像素尺寸) 维护固定上限 LRU 预乘 Alpha 位图缓存，杜绝满 120 项整表清空与每图标 GDI+ Graphics 建删。
    private const int MaxCachedIcons = 256;
    private const int MaxCachedFonts = 48;
    private sealed class IconCacheEntry
    {
        public required (string Path, int Pixels) Key;
        public nint Bitmap;
    }
    private readonly Dictionary<(string Path, int Pixels), LinkedListNode<IconCacheEntry>> iconCache = new();
    private readonly LinkedList<IconCacheEntry> iconLru = new();
    private readonly Dictionary<(int Pixels, bool Bold), nint> fontCache = new();
    private nint iconSrcDc;
    private nint imaging, edit, editFont, backgroundBrush;
    private bool reportedShapeFailure, reportedGlyphFailure, editSubclassed;
    private double scale = 1;
    private int width, height, fontPixels, hover = -1;
    private string? pressed;
    private int pressedIndex = -1;
    private Point? lastScreenPointer;

    // 轻量只读诊断计数（零内存分配，供自动化回归验证热缓存 0 字体重建、0 PNG 解码与滚动快速路径命中率）。
    internal int FontCreateCount { get; private set; }
    internal int IconDecodeCount { get; private set; }
    internal int FullPaintCount { get; private set; }
    internal int RollingScrollPaintCount { get; private set; }
    internal int ScrollPaintSkippedCount { get; private set; }
    internal int CachedIconCount => iconCache.Count;
    internal int CachedFontCount => fontCache.Count;

    // 黑曜石测绘体系色板（与 C++ NativeGuide / ImGui HUD 共享同一套色值基线）
    private const uint BgMain = 0x131519;
    private const uint BgRaised = 0x181B21;
    private const uint BgHover = 0x20232B;
    private const uint BgFooter = 0x0D0F13;
    private const uint BgInput = 0x0F1116;
    private const uint BgWarmWash = 0x1E1B15;
    private const uint BgWarmHover = 0x262219;
    private const uint BorderWarmWash = 0x4E432D;
    private const uint BorderOuter = 0x3D414A;
    private const uint Hairline = 0x242830;
    private const uint HairlineStrong = 0x343944;
    private const uint IvoryPlate = 0xEEECE4;
    private const uint IvoryInk = 0x131519;
    private const uint IvorySub = 0x4B4E56;
    private const uint Gold = 0xDEC486;
    private const uint GoldHighlight = 0xEFE0B8;
    private const uint GoldPress = 0xC6AB6C;
    private const uint InkPrimary = 0xF1F0EB;
    private const uint InkSecondary = 0xA4A8B2;
    private const uint InkMuted = 0x6F747F;
    private const uint DisabledInk = 0x575C67;
    private const uint KeycapFill = 0xEAE8E0;
    private const uint KeycapInk = 0x14161A;
    private const uint KeycapDisabledFill = 0x252932;
    private const uint ShoulderFill = 0x20232B;
    private const uint ShoulderBorder = 0x454A56;
    private const uint DangerBg = 0x2A1A1F;
    private const uint DangerHover = 0x5B202A;
    private const uint DangerBorder = 0x5C3540;
    private const uint DangerHoverBorder = 0xC95663;
    private const uint DangerFocusFill = 0x9E2A36;
    private const uint DangerFocusBorder = 0xF4B8B4;
    private const uint DangerPressFill = 0x3D151C;
    private const uint DangerInk = 0xEA9E98;
    private const uint SuccessBg = 0x142A24;
    private const uint SuccessInk = 0x7ED4C0;
    private const uint IconTrayDark = 0x1D2026;

    // 命中测试专用扩展编码：合集翻页微钮、下拉外区域、管理态右侧退出微钮与路线卡片右上角「⋯」管理入口。
    private const int HitSubPrev = -6;
    private const int HitSubNext = -7;
    private const int HitOutsidePicker = -8;
    private const int HitRouteManageExit = -9;
    private const int RouteCardManageHitBase = 100000;

    private static Slot CardManageRect(Slot card) => new(card.End - 30, card.Y + 7, 24, 22);

    [StructLayout(LayoutKind.Sequential)]
    private struct MouseTracking { public uint Size, Flags; public nint Window; public uint Delay; }
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool TrackMouseEvent(ref MouseTracking data);

    private void ClearHover() { hover = -1; }
    private void Hover(int hit)
    {
        if (hover == hit) return;
        hover = hit;
        var tracking = new MouseTracking
        {
            Size = (uint)Marshal.SizeOf<MouseTracking>(),
            Window = Handle,
            Flags = 2u,
            Delay = 0
        };
        if (!TrackMouseEvent(ref tracking)) core.ReportGamepadDiagnostic("game-tools-hover-failed");
        Draw();
    }

    private bool syncing;
    private Rect position;
    private int S(int value) => (int)Math.Round(value * scale);

    // 事件驱动 VSync 丝滑动效引擎：全部动效归位即自动挂起等待线程，静止态 0% CPU。
    private const nuint MotionTimerId = 42;
    // 底栏常规提示自动回退定时器：3.2 秒后静默恢复原有快捷提示，不抖动布局。
    private const nuint NoticeTimerId = 43;
    private const uint NoticeAutoClearMs = 3200;
    private MotionFramePacer? pacer;
    private bool motionTimerActive;
    private bool fallbackTimerActive;
    private bool highResTimerAcquired;
    private bool noticeTimerActive;

    // 持久化离屏画布缓存与 DirectComposition GPU 原子合成舞台
    private nint cacheDc, cacheBmp, cacheOldBmp;
    private int cacheW, cacheH, cacheHeadPx, cacheFootPx;
    private bool cacheDirty = true;
    private bool scrollFastPathValid;
    private int cachedScrollPx, cachedBodyTopPx, cachedBodyBottomPx;
    private bool lastEditVisible, lastEditReadOnly;
    private int lastEditX, lastEditY, lastEditW, lastEditH;
    private bool suppressBakedUnderline;
    private nint morphOldDc, morphOldBmp, morphOldOrig;
    private int morphOldW, morphOldH, morphOldHeadPx, morphOldFootPx;
    private ToolsCompositionStage? stage;
    private bool stageMorphActive;
    private bool inLayoutPass;
    private int animateGeneration;

    // 1) 顶栏香槟金下划线 150ms Cubic-Out 丝滑横移（同高页面直接自绘，变高切签交由 DComp 独立图层同步驱动）
    private bool tabSliding;
    private long tabSlideStart;
    private int tabSlideDuration = 150;
    private double tabFromX, tabFromW, tabCurX, tabCurW;

    // 2) 统一控件焦点视觉归类与 140ms Smoothstep 滑移/渐变（静态绘制与动画共用唯一事实源，杜绝双焦点）
    private enum FocusVisualKind { None, SolidRail, SolidMenuRow, SolidCard, SolidButton, OutlineCard, OutlineChip, ModalButton }
    private enum FocusAnimMode { SolidSlide, BorderSlide, Crossfade }
    private bool focusSliding;
    private FocusAnimMode focusAnimMode;
    private FocusVisualKind focusVisualKind;
    private bool focusPinned;
    private int focusPrevIndex = -1;
    private double focusEase = 1.0;
    private long focusSlideStart;
    private double focusFromX, focusFromY, focusFromW, focusFromH;
    private double focusToX, focusToY, focusToW, focusToH;
    private double focusCurX, focusCurY, focusCurW, focusCurH;
    // 模态弹窗与路线管理底栏逐按钮 140ms 双向对称焦点插值表（支持中途折返无跳帧）。
    private readonly double[] modalFocusFrom = new double[8];
    private readonly double[] modalFocusCur = new double[8];
    private int modalFocusBase;

    // 3) 面板切签底部锚定高度过渡（175ms 增高 / 160ms 变矮，由 DComp 单次 Commit 硬件 VSync 原子合成）
    private bool heightMorphing;
    private long heightMorphStart;
    private int heightMorphDuration = 175;
    private int heightMorphFromH, heightMorphTargetH;
    private string heightMorphSurface = "";
    private string heightMorphTargetSignature = "";
    private bool heightMorphTargetChanged;

    // 高度过渡舞台对应的逻辑页面标识：区分“同页异步内容回刷”与“同高异页连续切签”。
    private string MorphSurfaceId() =>
        $"{Page}|{CanvasTool}|{groupPage}|{mode}|{(prompt != null ? "P" : returnFailed ? "R" : "")}";

    // 舞台快照可见交互目标指纹（选中项 + 滚动位 + 裁切区 + 聚焦路线 + 全部条目按序键、可用态与可见命中矩形）：
    // 一次覆盖等量路线换位/替换、loan 提示条导致整网格下移、以及后台预览就绪改变 Y 快捷目标等全部交互变化。
    private string BuildMorphTargetSignature()
    {
        var sb = new StringBuilder(entries.Count * 32 + 48);
        sb.Append(selected).Append('|').Append(scroll).Append('|').Append(clipTop).Append('|').Append(limit).Append('|');
        if (Page == "routes") sb.Append(routeManageActive ? "M:" + managedRouteId : ResolveFocusedRoute()?.Id ?? "");
        for (int i = 0; i < entries.Count; i++)
        {
            var e = entries[i];
            sb.Append(';').Append(e.Key).Append(e.Enabled ? '+' : '-');
            if (i < slots.Length)
            {
                var r = Visible(slots[i]);
                sb.Append('@').Append(r.X).Append(',').Append(r.Y).Append(',').Append(r.W).Append(',').Append(r.H);
            }
        }
        return sb.ToString();
    }

    // 4) 滚轮平滑追随（QPC 高精度临界阻尼弹簧 + 物理像素偏移，杜绝 15.6ms 锯齿与双重量化抖动）
    private double scrollCurrent;
    private double scrollTarget;
    private double scrollVelocity;
    private int scrollPx;
    private bool scrollSmoothing;
    private long scrollLastTick;
    private int MaxScrollPx => maxScroll > 0 ? S(maxScroll) : 0;

    private static double ElapsedMs(long startTicks, long nowTicks) =>
        Stopwatch.GetElapsedTime(startTicks, nowTicks).TotalMilliseconds;

    private void SetScrollRaw(int logicalScroll)
    {
        scroll = logicalScroll;
        scrollCurrent = logicalScroll;
        scrollTarget = logicalScroll;
        scrollVelocity = 0;
        scrollPx = logicalScroll > 0 ? S(logicalScroll) : 0;
        scrollSmoothing = false;
        if (!HasActiveMotion) StopMotionTimer();
    }

    private void SetScrollImmediate(int logicalScroll)
    {
        int clamped = Math.Clamp(logicalScroll, 0, maxScroll);
        scroll = clamped;
        scrollCurrent = clamped;
        scrollTarget = clamped;
        scrollVelocity = 0;
        scrollPx = clamped > 0 ? Math.Clamp(S(clamped), 0, MaxScrollPx) : 0;
        scrollSmoothing = false;
        if (!HasActiveMotion) StopMotionTimer();
    }

    private void ClampScrollToRange()
    {
        if (maxScroll <= 0)
        {
            SetScrollImmediate(0);
            return;
        }
        // 无论是否处于平滑状态均保留双精度累计位移，避免关闭动画时高分微步滚轮在布局刷新后丢失小数余量。
        scrollCurrent = Math.Clamp(scrollCurrent, 0, maxScroll);
        scrollTarget = scrollSmoothing ? Math.Clamp(scrollTarget, 0, maxScroll) : scrollCurrent;
        scroll = Math.Clamp((int)Math.Round(scrollCurrent), 0, maxScroll);
        scrollPx = Math.Clamp((int)Math.Round(scrollCurrent * scale), 0, MaxScrollPx);
        if (scrollSmoothing && Math.Abs(scrollTarget - scrollCurrent) < 0.25 && Math.Abs(scrollVelocity) < 8.0)
            SetScrollImmediate((int)Math.Round(scrollTarget));
    }

    // 临界阻尼弹簧精确解析解（ω=32 rad/s）：零超调、速度连续，单步上限 50ms 内严格时间不变。
    private void AdvanceScrollPhysics(long now)
    {
        scrollTarget = Math.Clamp(scrollTarget, 0, maxScroll);
        double dtSec = Math.Clamp(Stopwatch.GetElapsedTime(scrollLastTick, now).TotalSeconds, 0.0, 0.05);
        scrollLastTick = now;
        if (dtSec <= 0.0) return;

        const double omega = 32.0;
        double err = scrollCurrent - scrollTarget;
        double b = scrollVelocity + omega * err;
        double decay = Math.Exp(-omega * dtSec);
        scrollCurrent = scrollTarget + (err + b * dtSec) * decay;
        scrollVelocity = (scrollVelocity - omega * b * dtSec) * decay;

        if (scrollCurrent <= 0.0)
        {
            scrollCurrent = 0.0;
            if (scrollVelocity < 0.0) scrollVelocity = 0.0;
        }
        else if (scrollCurrent >= maxScroll)
        {
            scrollCurrent = maxScroll;
            if (scrollVelocity > 0.0) scrollVelocity = 0.0;
        }

        if (Math.Abs(scrollTarget - scrollCurrent) < 0.25 && Math.Abs(scrollVelocity) < 8.0)
        {
            scrollCurrent = scrollTarget;
            scrollVelocity = 0.0;
            scrollSmoothing = false;
        }
    }

    private bool HasActiveMotion => tabSliding || focusSliding || heightMorphing || scrollSmoothing;

    private void AnchorCursorForGamepad()
    {
        if (GetCursorPos(out var pt)) lastScreenPointer = pt;
    }

    private void SetHighResTimer(bool enable)
    {
        if (enable && !highResTimerAcquired)
        {
            if (timeBeginPeriod(1) == 0) highResTimerAcquired = true;
        }
        else if (!enable && highResTimerAcquired)
        {
            timeEndPeriod(1);
            highResTimerAcquired = false;
        }
    }

    private static void ReleaseSurface(ref nint dc, ref nint bmp, ref nint orig, ref int w, ref int h)
    {
        if (dc != 0)
        {
            if (orig != 0) SelectObject(dc, orig);
            if (bmp != 0) DeleteObject(bmp);
            DeleteDC(dc);
        }
        else if (bmp != 0) DeleteObject(bmp);
        dc = bmp = orig = 0;
        w = h = 0;
    }

    private static bool EnsureSurface(nint refDc, ref nint dc, ref nint bmp, ref nint orig, ref int cw, ref int ch, int w, int h)
    {
        if (w <= 0 || h <= 0 || refDc == 0) return false;
        if (dc != 0 && bmp != 0 && cw == w && ch == h) return true;
        ReleaseSurface(ref dc, ref bmp, ref orig, ref cw, ref ch);
        dc = CreateCompatibleDC(refDc);
        bmp = CreateCompatibleBitmap(refDc, w, h);
        if (dc == 0 || bmp == 0)
        {
            ReleaseSurface(ref dc, ref bmp, ref orig, ref cw, ref ch);
            return false;
        }
        orig = SelectObject(dc, bmp);
        cw = w;
        ch = h;
        return true;
    }

    private void ReleaseMorphSurfaces()
    {
        ReleaseSurface(ref morphOldDc, ref morphOldBmp, ref morphOldOrig, ref morphOldW, ref morphOldH);
        morphOldHeadPx = morphOldFootPx = 0;
    }

    private void SetPanelAlpha(byte alpha)
    {
        if (Handle != 0) SetLayeredWindowAttributes(Handle, 0, alpha, 2); // LWA_ALPHA
    }

    // 原子交接回主体 HWND：先确保主体已完成最终帧重绘并恢复满不透明度，再隐藏 DComp 舞台，数学级杜绝 1 帧消失。
    private void RevealHostAndHideStage()
    {
        if (!IsClosed)
        {
            scrollFastPathValid = false;
            cacheDirty = true;
            RedrawWindow(Handle, 0, 0, 0x0101); // RDW_INVALIDATE | RDW_UPDATENOW
            SetPanelAlpha(255);
        }
        stage?.Hide();
        stageMorphActive = false;
    }

    // 将当前页完整渲染进持久化离屏 cacheDc，供 DComp 舞台直接上传表面。
    private bool RenderCurrentToCache(bool omitUnderline)
    {
        if (IsClosed || width <= 0 || height <= 0) return false;
        nint wndDc = AcquireWindowDC(Handle);
        if (wndDc == 0) return false;
        bool prevSuppress = suppressBakedUnderline;
        suppressBakedUnderline = omitUnderline;
        scrollFastPathValid = false;
        cacheDirty = true;
        try
        {
            Paint(wndDc, forWindow: true, blitToTarget: false);
            if (omitUnderline) { cacheDirty = true; scrollFastPathValid = false; }
            cacheHeadPx = headerHeight > 0 ? Math.Min(S(headerHeight + 1), height) : 0;
            cacheFootPx = footerHeight > 0 ? Math.Min(S(footerHeight), Math.Max(0, height - cacheHeadPx)) : 0;
            return cacheDc != 0 && cacheW == width && cacheH == height;
        }
        finally
        {
            suppressBakedUnderline = prevSuppress;
            FreeWindowDC(Handle, wndDc);
        }
    }

    private int CurrentMorphVisibleHeight(long now)
    {
        if (!heightMorphing) return height;
        double t = Math.Clamp(ElapsedMs(heightMorphStart, now) / Math.Max(1.0, heightMorphDuration), 0, 1);
        double ease = 1.0 - Math.Pow(1.0 - t, 3);
        int maxH = Math.Max(heightMorphFromH, heightMorphTargetH);
        return Math.Clamp((int)Math.Round(heightMorphFromH + (heightMorphTargetH - heightMorphFromH) * ease), 1, Math.Max(1, maxH));
    }

    private bool EnsureMotionTimer()
    {
        if (IsClosed) return false;
        if (motionTimerActive)
        {
            if (fallbackTimerActive || pacer?.IsHealthy == true) return true;
            // 工作线程异常退出时立即切回原生定时器兜底，防止高度过渡期间主体窗口卡死透明。
            motionTimerActive = false;
            core.ReportGamepadDiagnostic("game-tools-pacer-fallback");
        }
        // 优先启用合成器时钟 VSync 帧调度器，原生贴合真实刷新率且普通投递优先级不被鼠标移动饿死。
        pacer ??= new MotionFramePacer(Handle);
        if (pacer.Start())
        {
            motionTimerActive = true;
            return true;
        }
        // 极端环境下线程/内核事件创建失败时退回原生定时器。
        SetHighResTimer(true);
        if (SetTimer(Handle, MotionTimerId, 16, 0) != 0)
        {
            motionTimerActive = true;
            fallbackTimerActive = true;
            return true;
        }
        if (!IsAnimating) SetHighResTimer(false);
        return false;
    }

    private void StopMotionTimer(nint hwnd = 0)
    {
        nint target = hwnd != 0 ? hwnd : Handle;
        pacer?.Stop();
        if (fallbackTimerActive && target != 0)
            KillTimer(target, MotionTimerId);
        fallbackTimerActive = false;
        motionTimerActive = false;
        if (!IsAnimating) SetHighResTimer(false);
    }

    // 常规临时提示采用一次性 3.2 秒自动恢复定时器；失败兜底态或模态弹窗期绝不误清。
    private void ResetNoticeAutoClear()
    {
        if (IsClosed || returnFailed || prompt != null || notice.Length == 0)
        {
            StopNoticeTimer();
            return;
        }
        noticeTimerActive = SetTimer(Handle, NoticeTimerId, NoticeAutoClearMs, 0) != 0;
    }

    private void StopNoticeTimer(nint hwnd = 0)
    {
        nint target = hwnd != 0 ? hwnd : Handle;
        if (noticeTimerActive && target != 0)
            KillTimer(target, NoticeTimerId);
        noticeTimerActive = false;
    }

    private bool IsRailTileKey(ToolEntry e) => e.MapTool ||
        (Page == "nav" && e.Key is "pause" or "resume" or "guide" or "skip" or "undoSkip") ||
        (Page == "hand" && e.Key is "handStart" or "handStart:collectible" or "handStart:daily" or "handFinish" or "handUndo");

    private bool IsFooterActionKey(ToolEntry e) =>
        (Page == "route" && e.Key is "undo" or "clear" or "end") ||
        (Page == "nav" && e.Key == "farm");

    private bool IsRouteManageButton(int index) =>
        Page == "routes" && routeManageActive && prompt == null && !returnFailed && index >= routesFooterStart;

    private bool IsRightCtaKey(ToolEntry e) =>
        e.PreviewAction || e.Key is "replan" or "stop" or "handCommit" or "handDiscard" or "saveCurrent";

    // 全控件唯一焦点视觉分类表：静态绘制与焦点动画严格共用，彻底根除“实心高亮 + 空心白框”双焦点冲突。
    private FocusVisualKind GetFocusVisual(int index)
    {
        if (index < 0 || index >= entries.Count) return FocusVisualKind.None;
        var e = entries[index];
        if (e.Key == "search" || (CanvasTool != "pan" && prompt == null && !returnFailed))
            return FocusVisualKind.None;
        if (prompt != null || returnFailed || IsRouteManageButton(index))
            return e.Enabled ? FocusVisualKind.ModalButton : FocusVisualKind.None;
        if (IsFocusableRouteCard(index))
            return FocusVisualKind.SolidCard;
        if (!e.Enabled) return FocusVisualKind.None;
        if (e.Key == "clear-search") return FocusVisualKind.OutlineChip;
        if (IsRailTileKey(e)) return FocusVisualKind.SolidRail;
        // 严格排除声骸编辑二级页，防止 facet:* 条件卡被普通下拉菜单行分支提前拦截。
        if (Filtering && !EditingEnemy && groupPage.Length > 0 && index >= gridStart) return FocusVisualKind.SolidMenuRow;
        if (e.Key.StartsWith("facet:", StringComparison.Ordinal))
            return FocusVisualKind.SolidCard;
        if (e.Key.StartsWith("item:", StringComparison.Ordinal))
            return FocusVisualKind.OutlineCard;
        if (e.Key is "autoReplan" or "autoRotate" or "selected" or "gapFill" or "list" or "resetEnemy" or "applyEnemy" ||
            IsFooterActionKey(e) ||
            (e.Key == "enemy" && enemyFeedback.Phase == EnemyPadPhase.Applied))
            return FocusVisualKind.OutlineChip;
        if (IsRightCtaKey(e))
            return e.Primary || e.Destructive ? FocusVisualKind.OutlineChip : FocusVisualKind.SolidButton;
        return FocusVisualKind.SolidButton;
    }

    private void ClearFocusMotion()
    {
        focusSliding = false;
        focusPrevIndex = -1;
        focusVisualKind = FocusVisualKind.None;
        if (!HasActiveMotion) StopMotionTimer();
    }

    private void CaptureTabSlideFrom(string nextPage)
    {
        if (nextPage == Page || !IsWindowVisible(Handle) || IsAnimating || !AnimationsEnabled())
        {
            tabSliding = false;
            return;
        }
        long now = Stopwatch.GetTimestamp();
        if (tabSliding)
        {
            // 先按当前高精度时间戳采样实时位置，确保连续快速切签无缝续滑、绝不回跳。
            int curActive = headerTabs.FindIndex(t => t.Active);
            if (curActive >= 0)
            {
                var curDst = headerTabs[curActive].Area;
                double dstX = curDst.X + 4;
                double dstW = Math.Max(8, curDst.W - 8);
                double t = Math.Clamp(ElapsedMs(tabSlideStart, now) / Math.Max(1.0, tabSlideDuration), 0, 1);
                double ease = 1.0 - Math.Pow(1.0 - t, 3);
                tabCurX = tabFromX + (dstX - tabFromX) * ease;
                tabCurW = tabFromW + (dstW - tabFromW) * ease;
            }
            tabFromX = tabCurX;
            tabFromW = tabCurW;
            tabSlideStart = now;
            tabSlideDuration = 150;
            if (!EnsureMotionTimer()) tabSliding = false;
            return;
        }
        foreach (var tab in headerTabs)
        {
            if (tab.Active)
            {
                tabFromX = tab.Area.X + 4;
                tabFromW = Math.Max(8, tab.Area.W - 8);
                tabCurX = tabFromX;
                tabCurW = tabFromW;
                tabSliding = true;
                tabSlideStart = now;
                tabSlideDuration = 150;
                if (!EnsureMotionTimer()) tabSliding = false;
                return;
            }
        }
    }

    private static uint LerpRgb(uint fromRgb, uint toRgb, double t)
    {
        double k = Math.Clamp(t, 0, 1);
        uint r = (uint)Math.Round(((fromRgb >> 16) & 255) + (((int)((toRgb >> 16) & 255) - (int)((fromRgb >> 16) & 255)) * k));
        uint g = (uint)Math.Round(((fromRgb >> 8) & 255) + (((int)((toRgb >> 8) & 255) - (int)((fromRgb >> 8) & 255)) * k));
        uint b = (uint)Math.Round((fromRgb & 255) + (((int)(toRgb & 255) - (int)(fromRgb & 255)) * k));
        return (r << 16) | (g << 8) | b;
    }

    // 计算 sRGB 颜色的 WCAG 2.x 相对亮度，供 140ms 焦点过渡中段选择纯白/纯黑字色以保证对比度 >= 4.5:1。
    private static double RelativeLuminance(uint rgb)
    {
        static double Linearize(double channel) =>
            channel <= 0.03928 ? channel / 12.92 : Math.Pow((channel + 0.055) / 1.055, 2.4);
        double r = Linearize(((rgb >> 16) & 255) / 255.0);
        double g = Linearize(((rgb >> 8) & 255) / 255.0);
        double b = Linearize((rgb & 255) / 255.0);
        return 0.2126 * r + 0.7152 * g + 0.0722 * b;
    }

    private void StartFocusSlide(int prevIdx, Slot from, Slot to)
    {
        if (!ShowFocusVisual)
        {
            ClearFocusMotion();
            return;
        }
        var fromKind = GetFocusVisual(prevIdx);
        var toKind = GetFocusVisual(selected);
        if (toKind == FocusVisualKind.None)
        {
            ClearFocusMotion();
            return;
        }

        FocusAnimMode? mode = null;
        if (fromKind == FocusVisualKind.ModalButton && toKind == FocusVisualKind.ModalButton)
        {
            mode = FocusAnimMode.Crossfade;
            int baseIdx = prompt != null || returnFailed ? 0 : routesFooterStart;
            int count = Math.Min(modalFocusFrom.Length, Math.Max(0, entries.Count - baseIdx));
            bool continuing = focusSliding && focusVisualKind == FocusVisualKind.ModalButton && modalFocusBase == baseIdx;
            modalFocusBase = baseIdx;
            for (int k = 0; k < count; k++)
            {
                double startVal = continuing ? modalFocusCur[k] : (baseIdx + k == prevIdx ? 1.0 : 0.0);
                modalFocusFrom[k] = startVal;
                modalFocusCur[k] = startVal;
            }
        }
        else if (fromKind == FocusVisualKind.SolidRail && toKind == FocusVisualKind.SolidRail &&
            Math.Abs(from.Y - to.Y) <= 4 && Math.Abs(from.H - to.H) <= 4)
        {
            mode = FocusAnimMode.SolidSlide;
        }
        else if (fromKind == FocusVisualKind.SolidMenuRow && toKind == FocusVisualKind.SolidMenuRow)
        {
            mode = FocusAnimMode.SolidSlide;
        }
        else if (toKind is FocusVisualKind.SolidCard or FocusVisualKind.SolidButton)
        {
            mode = FocusAnimMode.Crossfade;
        }
        else if (fromKind == toKind && toKind is FocusVisualKind.OutlineCard or FocusVisualKind.OutlineChip)
        {
            mode = FocusAnimMode.BorderSlide;
        }

        if (!mode.HasValue)
        {
            ClearFocusMotion();
            return;
        }

        focusPrevIndex = (mode == FocusAnimMode.Crossfade &&
            (fromKind is FocusVisualKind.SolidCard or FocusVisualKind.SolidButton or FocusVisualKind.ModalButton))
            ? prevIdx : -1;

        if (focusSliding && focusPinned == to.Pinned && focusAnimMode == mode.Value && focusVisualKind == toKind &&
            mode.Value != FocusAnimMode.Crossfade)
        {
            focusFromX = focusCurX; focusFromY = focusCurY;
            focusFromW = focusCurW; focusFromH = focusCurH;
        }
        else
        {
            focusFromX = from.X; focusFromY = from.Y;
            focusFromW = from.W; focusFromH = from.H;
            focusCurX = from.X; focusCurY = from.Y;
            focusCurW = from.W; focusCurH = from.H;
        }
        focusToX = to.X; focusToY = to.Y;
        focusToW = to.W; focusToH = to.H;
        focusPinned = to.Pinned;
        focusAnimMode = mode.Value;
        focusVisualKind = toKind;
        focusEase = 0.0;
        focusSlideStart = Stopwatch.GetTimestamp();
        focusSliding = true;
        if (!EnsureMotionTimer()) ClearFocusMotion();
    }

    private void CancelHeightMorph(bool applySettledBounds, bool keepTabSlide = false)
    {
        if (!heightMorphing && !stageMorphActive) return;
        heightMorphing = false;
        if (!keepTabSlide) tabSliding = false;
        heightMorphSurface = "";
        heightMorphTargetSignature = "";
        heightMorphTargetChanged = false;
        ReleaseMorphSurfaces();
        if (applySettledBounds && !IsClosed && position.Right > 0 && position.Bottom > 0)
        {
            try { ApplyBounds(position, atomic: true); }
            finally
            {
                RevealHostAndHideStage();
                PlaceEditor();
                if (keepTabSlide && tabSliding && !EnsureMotionTimer()) tabSliding = false;
            }
        }
        else
        {
            stage?.Hide();
            stageMorphActive = false;
            if (!IsClosed && !IsAnimating) SetPanelAlpha(255);
        }
    }

    private void TickMotion()
    {
        if (IsClosed || IsAnimating)
        {
            StopMotionTimer();
            return;
        }
        long now = Stopwatch.GetTimestamp();
        bool fullChanged = false;
        bool scrollChanged = false;
        bool morphFinished = false;

        // 1) 面板底部锚定高度过渡（DComp 硬件 VSync 独立运行，此处仅在到达完成时刻做原子回切）
        if (heightMorphing)
        {
            if (ElapsedMs(heightMorphStart, now) >= heightMorphDuration + 16.0)
            {
                heightMorphing = false;
                tabSliding = false;
                heightMorphSurface = "";
                heightMorphTargetSignature = "";
                heightMorphTargetChanged = false;
                ReleaseMorphSurfaces();
                RevealHostAndHideStage();
                PlaceEditor();
                morphFinished = true;
            }
            else
            {
                // 仍在 DComp 硬件合成期，绝不向主体 HWND 派发逐帧重绘或 SetWindowRgn。
                return;
            }
        }

        // 2) 同高切签香槟金下划线 150ms Cubic-Out 横移
        if (tabSliding)
        {
            int activeTab = headerTabs.FindIndex(t => t.Active);
            if (activeTab < 0)
            {
                tabSliding = false;
            }
            else
            {
                var dst = headerTabs[activeTab].Area;
                double dstX = dst.X + 4;
                double dstW = Math.Max(8, dst.W - 8);
                double t = Math.Clamp(ElapsedMs(tabSlideStart, now) / Math.Max(1.0, tabSlideDuration), 0, 1);
                double ease = 1.0 - Math.Pow(1.0 - t, 3);
                tabCurX = tabFromX + (dstX - tabFromX) * ease;
                tabCurW = tabFromW + (dstW - tabFromW) * ease;
                if (t >= 1) tabSliding = false;
                fullChanged = true;
            }
        }

        // 3) 同页象牙白焦框 140ms Smoothstep 丝滑滑移 / 双向对称渐变
        if (focusSliding)
        {
            if (selected >= 0 && selected < slots.Length)
            {
                var dst = Visible(slots[selected]);
                focusToX = dst.X; focusToY = dst.Y; focusToW = dst.W; focusToH = dst.H;
            }
            double t = Math.Clamp(ElapsedMs(focusSlideStart, now) / 140.0, 0, 1);
            focusEase = t * t * (3.0 - 2.0 * t);
            focusCurX = focusFromX + (focusToX - focusFromX) * focusEase;
            focusCurY = focusFromY + (focusToY - focusFromY) * focusEase;
            focusCurW = focusFromW + (focusToW - focusFromW) * focusEase;
            focusCurH = focusFromH + (focusToH - focusFromH) * focusEase;
            if (focusVisualKind == FocusVisualKind.ModalButton)
            {
                int count = Math.Min(modalFocusCur.Length, Math.Max(0, entries.Count - modalFocusBase));
                for (int k = 0; k < count; k++)
                {
                    double dstVal = modalFocusBase + k == selected ? 1.0 : 0.0;
                    modalFocusCur[k] = modalFocusFrom[k] + (dstVal - modalFocusFrom[k]) * focusEase;
                }
            }
            if (t >= 1) { focusSliding = false; focusPrevIndex = -1; }
            fullChanged = true;
        }

        // 4) 滚轮高精度物理追随（仅在实际物理像素位移变化时触发重绘；停稳瞬间补一次静止鼠标命中恢复悬停态）
        if (scrollSmoothing)
        {
            AdvanceScrollPhysics(now);
            int nextScrollPx = Math.Clamp((int)Math.Round(scrollCurrent * scale), 0, MaxScrollPx);
            int nextScroll = Math.Clamp((int)Math.Round(scrollCurrent), 0, maxScroll);
            if (nextScrollPx != scrollPx || nextScroll != scroll)
            {
                bool pxMoved = nextScrollPx != scrollPx;
                scrollPx = nextScrollPx;
                scroll = nextScroll;
                if (editor.W > 0 && !editor.Pinned) PlaceEditor();
                if (pxMoved) scrollChanged = true;
            }
            if (!scrollSmoothing && !usingPad && IsWindowVisible(Handle) &&
                GetCursorPos(out var curPt) && GetWindowRect(Handle, out var curWr))
            {
                int lx = curPt.X - curWr.X;
                int ly = curPt.Y - curWr.Y;
                if (lx >= 0 && lx < width && ly >= 0 && ly < height)
                {
                    int settledHit = HitWindow((nint)((lx & 0xFFFF) | ((ly & 0xFFFF) << 16)));
                    if (settledHit != hover)
                    {
                        hover = settledHit;
                        fullChanged = true;
                    }
                }
            }
        }

        if (!HasActiveMotion) StopMotionTimer();
        if (fullChanged)
        {
            scrollFastPathValid = false;
            cacheDirty = true;
        }
        else if (scrollChanged)
        {
            // 纯滚轮位移保留 scrollFastPathValid，由 Paint 走离屏滚动画布快速路径。
            cacheDirty = true;
        }

        if (!morphFinished)
        {
            if (fullChanged || scrollChanged || cacheDirty)
                RedrawWindow(Handle, 0, 0, 0x0101);
            else if (scrollSmoothing)
                ScrollPaintSkippedCount++;
        }
    }

    private void CreatePanel()
    {
        if (active != null) throw new InvalidOperationException(UiText.Get("已有工具台窗口"));
        var cls = new Class
        {
            Instance = GetModuleHandleW(null),
            Cursor = LoadCursorW(0, 32512),
            Name = WindowClass,
            Proc = Marshal.GetFunctionPointerForDelegate(procedure)
        };
        if (RegisterClassW(ref cls) == 0 && Marshal.GetLastWin32Error() != 1410)
            throw new InvalidOperationException(UiText.Get("无法登记工具台"));
        // 主体窗口挂 WS_EX_LAYERED（不挂 NOREDIRECTIONBITMAP，确保子 EDIT 控件原生正常绘制），
        // 静止态 Alpha=255，在 DComp 舞台动画期间透明避让并在终帧原子切换。
        Handle = CreateWindowExW(0x00080088, WindowClass, UiText.Get("地图工具台 · IMao"), 0x82000000, 0, 0, 1, 1, 0, 0, cls.Instance, 0);
        if (Handle == 0) throw new InvalidOperationException(UiText.Get("无法创建工具台"));
        active = this;
        SetPanelAlpha(255);
        // 禁用 Win11 DWM 自动圆角与系统外框描边，静止态由静态微倒角 + 自绘 1px 细银边收口，
        // 动画态由独立 DirectComposition 舞台硬件抗锯齿合成。
        int noRound = 1; // DWMWCP_DONOTROUND
        DwmSetWindowAttribute(Handle, 33, ref noRound, 4);
        int noBorder = unchecked((int)0xFFFFFFFE); // DWMWA_COLOR_NONE
        DwmSetWindowAttribute(Handle, 34, ref noBorder, 4);
        edit = CreateWindowExW(0, "EDIT", "", 0x40000080, 0, 0, 1, 1, Handle, 101, cls.Instance, 0);
        if (edit == 0) { Close(); throw new InvalidOperationException(UiText.Get("无法创建输入框")); }
        SendMessageW(edit, 0xc5, 80, 0);
        // 子类化原生 EDIT，确保在 WinUI 主消息循环与轻量后台泵下按 Enter / Esc 都能可靠退出输入；
        // 若安装失败则记录诊断，便于定位异常环境。
        editSubclassed = SetWindowSubclass(edit, Marshal.GetFunctionPointerForDelegate(editSubclass), 1, 0);
        if (!editSubclassed) core.ReportGamepadDiagnostic("game-tools-edit-subclass-failed", Marshal.GetLastWin32Error().ToString());
        backgroundBrush = CreateSolidBrush(Color(BgInput));
    }

    public void Close()
    {
        if (IsClosed) return;
        if (loaded is not null) loaded.Changed -= FilterChanged;
        var old = Handle;
        var oldEdit = edit;
        StopMotionTimer(old);
        StopNoticeTimer(old);
        pacer?.Dispose();
        pacer = null;
        SetHighResTimer(false);
        ClearRouteManage();
        tabSliding = focusSliding = heightMorphing = scrollSmoothing = stageMorphActive = heightMorphTargetChanged = scrollFastPathValid = false;
        heightMorphSurface = "";
        heightMorphTargetSignature = "";
        stage?.Dispose();
        stage = null;
        Handle = 0;
        edit = 0;
        active = null;
        if (prompt != null) Answer(null);
        if (editSubclassed && oldEdit != 0)
        {
            RemoveWindowSubclass(oldEdit, Marshal.GetFunctionPointerForDelegate(editSubclass), 1);
            editSubclassed = false;
        }
        DestroyWindow(old);
        ReleaseMorphSurfaces();
        ReleaseSurface(ref cacheDc, ref cacheBmp, ref cacheOldBmp, ref cacheW, ref cacheH);
        ReleaseFonts();
        if (editFont != 0) { DeleteObject(editFont); editFont = 0; }
        if (backgroundBrush != 0) { DeleteObject(backgroundBrush); backgroundBrush = 0; }
        ReleaseImages();
        if (imaging != 0) { GdiplusShutdown(imaging); imaging = 0; }
        Closed?.Invoke();
    }

    private void ReleaseFonts()
    {
        foreach (var font in fontCache.Values) if (font != 0) DeleteObject(font);
        fontCache.Clear();
    }

    private void ReleaseImages()
    {
        foreach (var entry in iconLru)
            if (entry.Bitmap != 0) DeleteObject(entry.Bitmap);
        iconLru.Clear();
        iconCache.Clear();
        if (iconSrcDc != 0)
        {
            DeleteDC(iconSrcDc);
            iconSrcDc = 0;
        }
    }

    public object PhysicalBounds()
    {
        if (heightMorphing && position.Right > 0 && position.Bottom > 0)
            return new { left = position.X, top = position.Y, right = position.X + position.Right, bottom = position.Y + position.Bottom };
        if (!GetWindowRect(Handle, out var r)) throw new InvalidOperationException(UiText.Get("无法读取工具台位置"));
        return new { left = r.X, top = r.Y, right = r.Right, bottom = r.Bottom };
    }

    public bool LayoutForGame()
    {
        if (game == 0 || IsClosed || !GetClientRect(game, out var rect)) return false;
        Point p = default;
        if (!ClientToScreen(game, ref p) || rect.Right < 100 || rect.Bottom < 100) return false;
        var oldScale = scale;
        var oldPos = position;
        scale = Math.Min(OverlayUiScale.Effective(GetDpiForWindow(game), rect.Right, rect.Bottom, core.Configuration.ToolsScalePercent),
            Math.Min(rect.Right / 460.0, rect.Bottom / 400.0));
        string measurePage = prompt != null || returnFailed ? "prompt" : Page;
        (width, height, int bottomInset) = GameToolPages.Measure(measurePage, CanvasTool, rect.Right, rect.Bottom, scale, state, EditingEnemy);
        if (prompt != null && !farmQuestion && subtitle.Length > 72)
            height = Math.Min(S(236), Math.Max(1, rect.Bottom - bottomInset));
        var next = new Rect(p.X + (rect.Right - width) / 2, p.Y + rect.Bottom - bottomInset - height, width, height);
        bool changed = oldPos != next || scale != oldScale;
        if (!changed && !layoutDirty) return false;
        Arrange();
        EnsureSelectedHasVisibleSlot();
        if (changed)
        {
            long now = Stopwatch.GetTimestamp();
            int prevVisH = heightMorphing ? CurrentMorphVisibleHeight(now) : oldPos.Bottom;
            int newHeadCandidate = headerHeight > 0 ? Math.Min(S(headerHeight + 1), next.Bottom) : 0;
            int newFootCandidate = footerHeight > 0 ? Math.Min(S(footerHeight), Math.Max(0, next.Bottom - newHeadCandidate)) : 0;
            // 统一覆盖全部高度变化（包含 routes 460 <-> filter 476 的 16px 差异），仅在窄屏 54px 微条高度小于新顶底栏之和时跳过防重叠。
            bool canHeightMorph = !IsAnimating && IsWindowVisible(Handle) && AnimationsEnabled() &&
                oldPos.Right > 0 && oldPos.Bottom > 0 &&
                next.Right == oldPos.Right && Math.Abs(scale - oldScale) < 0.001 &&
                Math.Abs((next.Y + next.Bottom) - (oldPos.Y + oldPos.Bottom)) <= 2 &&
                Math.Abs(next.Bottom - prevVisH) >= 1 &&
                prevVisH >= newHeadCandidate + newFootCandidate;
            position = next;
            if (canHeightMorph)
            {
                // 1) 把上一页已缓存的离屏位图及真实页眉/页脚高度保存为旧帧快照，供 DComp 覆盖淡入使用。
                int oldW = cacheW, oldH = cacheH, oldHead = cacheHeadPx, oldFoot = cacheFootPx;
                bool hasOldSnapshot = false;
                nint wndDc = AcquireWindowDC(Handle);
                if (wndDc != 0)
                {
                    try
                    {
                        if (cacheDc != 0 && oldW == next.Right && oldH > 0 &&
                            EnsureSurface(wndDc, ref morphOldDc, ref morphOldBmp, ref morphOldOrig, ref morphOldW, ref morphOldH, oldW, oldH))
                        {
                            if (BitBlt(morphOldDc, 0, 0, oldW, oldH, cacheDc, 0, 0, 0xcc0020))
                            {
                                morphOldHeadPx = oldHead;
                                morphOldFootPx = oldFoot;
                                hasOldSnapshot = true;
                            }
                        }
                    }
                    finally { FreeWindowDC(Handle, wndDc); }
                }

                inLayoutPass = true;
                try { Select(selected); }
                finally { inLayoutPass = false; }

                int activeTab = headerTabs.FindIndex(t => t.Active);
                bool hasUnderline = activeTab >= 0 && headerHeight > 0;
                float dstUlX = 0, dstUlW = 0, srcUlX = 0, srcUlW = 0;
                if (hasUnderline)
                {
                    var dstArea = headerTabs[activeTab].Area;
                    dstUlX = (float)((dstArea.X + 4) * scale);
                    dstUlW = (float)(Math.Max(8, dstArea.W - 8) * scale);
                    srcUlX = tabSliding ? (float)(tabFromX * scale) : dstUlX;
                    srcUlW = tabSliding ? (float)(tabFromW * scale) : dstUlW;
                }

                // 2) 使用固定底边最大包络的舞台高度，连切期间不再移动舞台 HWND 的 Y，彻底根除 22px 舞台跳位！
                int backingH = Math.Max(prevVisH, next.Bottom);
                int maxPanelH = Math.Min(Math.Max(1, rect.Bottom - bottomInset), S(480));
                int envH = Math.Max(backingH, maxPanelH);
                int envY = next.Y + next.Bottom - envH;
                int durMs = Math.Abs(next.Bottom - prevVisH) <= S(32) ? 140
                    : next.Bottom > prevVisH ? 175 : 160;
                stage ??= new ToolsCompositionStage();
                bool stageWasVisible = stage.IsVisible;
                bool startedDComp = RenderCurrentToCache(omitUnderline: hasUnderline) &&
                    stage.StartHeightMorph(new ToolsCompositionStage.HeightMorphParams(
                        X: next.X, EnvelopeY: envY, Width: next.Right, EnvelopeH: envH,
                        FromH: prevVisH, TargetH: next.Bottom, CornerRadius: S(4),
                        OldDc: hasOldSnapshot ? morphOldDc : 0, OldH: morphOldH, OldHeadPx: morphOldHeadPx, OldFootPx: morphOldFootPx,
                        NewDc: cacheDc, NewH: height, NewHeadPx: cacheHeadPx, NewFootPx: cacheFootPx,
                        HasUnderline: hasUnderline, TabFromX: srcUlX, TabFromW: srcUlW, TabToX: dstUlX, TabToW: dstUlW,
                        UnderlineOffsetY: S(headerHeight - 2), UnderlineH: Math.Max(2, S(2)),
                        DurationMs: durMs));

                if (startedDComp)
                {
                    // 3) 首次显露舞台时先等 1 个 DWM 垂直同步周期确认舞台首帧已上屏，再把主体隐至 Alpha=1，彻底消灭 9 次起手 1 帧透明闪漏！
                    long commitTick = Stopwatch.GetTimestamp();
                    if (!stageWasVisible) DwmFlush();
                    ShowWindow(edit, 0);
                    SetPanelAlpha(1);
                    if (!SetWindowPos(Handle, 0, next.X, next.Y, next.Right, next.Bottom, 0x011C)) // SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS
                    {
                        stage.Hide();
                        SetPanelAlpha(255);
                        ReleaseMorphSurfaces();
                        throw new InvalidOperationException(UiText.Get("无法放置工具台"));
                    }
                    GamePanelMotion.ApplyRestRegion(Handle, width, height, S(4), redraw: false);
                    heightMorphFromH = prevVisH;
                    heightMorphTargetH = next.Bottom;
                    heightMorphDuration = durMs;
                    heightMorphStart = commitTick;
                    heightMorphSurface = MorphSurfaceId();
                    heightMorphTargetSignature = BuildMorphTargetSignature();
                    heightMorphTargetChanged = false;
                    heightMorphing = true;
                    stageMorphActive = true;
                    if (hasUnderline)
                    {
                        tabSlideDuration = durMs;
                        tabSlideStart = commitTick;
                    }
                    if (!EnsureMotionTimer())
                    {
                        // 定时器创建失败时立即回滚恢复主体可见，绝不遗留永久透明窗口。
                        CancelHeightMorph(true);
                        return true;
                    }
                    GeometryChanged?.Invoke();
                    return true;
                }

                // 降级兜底（无 DComp 环境）：直接原子切换至最终高度，带 SWP_NOCOPYBITS 绝不留残影。
                ReleaseMorphSurfaces();
                CancelHeightMorph(false);
                cacheDirty = true;
                ApplyBounds(next, atomic: true);
                PlaceEditor();
                return true;
            }
            else
            {
                CancelHeightMorph(false);
                cacheDirty = true;
                if (!IsAnimating) ApplyBounds(next, atomic: IsWindowVisible(Handle));
            }
        }
        else if (heightMorphing && heightMorphSurface != MorphSurfaceId())
        {
            // 高度动画期间连续切到同高异页（如 476→196 选点→196 导航）：立即收口旧页舞台并保留金线续滑，避免画面与业务页脱节。
            CancelHeightMorph(applySettledBounds: true, keepTabSlide: true);
        }
        // 同页同尺寸内容刷新（例如切入路线列表后的异步 list 回刷）绝不在高度动画中途重建 DComp 舞台，
        // 避免新页淡入归零、旧主体下跳与金线倒退；仅更新业务/布局状态并记录交互目标是否发生变化，由动画收尾原子交接呈现。
        cacheDirty = true;
        // 仅在窗口几何与目标按钮槽位均未发生变化时保留正在进行的 140ms 焦点过渡动画（P2-B）。
        bool keepFocusMotion = preserveFocusMotionOnLayoutPass && !changed &&
            selected >= 0 && selected < slots.Length && Visible(slots[selected]) == preRenderFocusSlot;
        preserveFocusMotionOnLayoutPass = keepFocusMotion;
        inLayoutPass = true;
        try { Select(selected); }
        finally { inLayoutPass = false; preserveFocusMotionOnLayoutPass = false; }
        if (heightMorphing && heightMorphSurface == MorphSurfaceId())
        {
            if (BuildMorphTargetSignature() != heightMorphTargetSignature)
                heightMorphTargetChanged = true;
        }
        return changed;
    }

    // 此处 Rect 存的是 SetWindowPos 语义的 (x, y, width, height)；始终带 SWP_NOCOPYBITS 杜绝 DWM 拷贝陈旧位图。
    private void ApplyBounds(Rect bounds, bool atomic = false)
    {
        uint flags = atomic ? 0x0118u : 0x0110u; // SWP_NOCOPYBITS | SWP_NOACTIVATE (| SWP_NOREDRAW)
        if (!SetWindowPos(Handle, -1, bounds.X, bounds.Y, bounds.Right, bounds.Bottom, flags))
            throw new InvalidOperationException(UiText.Get("无法放置工具台"));
        if (!IsAnimating && !heightMorphing)
            GamePanelMotion.ApplyRestRegion(Handle, bounds.Right, bounds.Bottom, S(4), redraw: !atomic);
        if (atomic) RedrawWindow(Handle, 0, 0, 0x0101);
        GeometryChanged?.Invoke();
    }

    private bool AnimationsEnabled()
    {
        if (SystemParametersInfoW(0x1042, 0, out var enabled, 0)) return enabled != 0;
        core.ReportGamepadDiagnostic("game-tools-animation-setting-unavailable");
        return false;
    }

    private void ShowPanel()
    {
        // 激活前直接以 Alpha=1（视觉不可见但可被可见性采样命中）配合完整静态微倒角呈现，
        // 绝不在激活握手回调内同步冷启 D3D11（避免拖慢激活或触碰 500ms 激活超时）；
        // 随后在 AnimateAsync 中由 DirectComposition 舞台平滑展开（若不支持则立刻切回 Alpha=255）。
        if (!IsWindowVisible(Handle) && AnimationsEnabled())
        {
            SetPanelAlpha(1);
            GamePanelMotion.ApplyRestRegion(Handle, width, height, S(4), redraw: false);
        }
        ShowWindow(Handle, 5);
    }

    public async Task AnimateAsync(bool expanding, CancellationToken token)
    {
        if (IsClosed) return;
        int myGen = ++animateGeneration;
        CancelHeightMorph(false);
        ClearFocusMotion();
        if (!AnimationsEnabled())
        {
            SetPanelAlpha(255);
            if (expanding && !GamePanelMotion.ApplyRestRegion(Handle, width, height, S(4), redraw: true))
                core.ReportGamepadDiagnostic("game-tools-motion-reset-failed");
            return;
        }
        IsAnimating = true;
        ShowWindow(edit, 0);

        // 优先走 DirectComposition GPU 硬件开合（170ms 展开 / 125ms 收起，与黑曜石基准节拍一致）
        stage ??= new ToolsCompositionStage();
        int dcompDuration = GameToolPages.Duration(expanding);
        bool usedDComp = false;
        try
        {
            if (RenderCurrentToCache(omitUnderline: false) &&
                stage.StartOpenClose(new ToolsCompositionStage.OpenCloseParams(
                    Expanding: expanding, X: position.X, Y: position.Y, Width: width, Height: height,
                    CornerRadius: S(4), SlidePx: S(12), PanelDc: cacheDc, DurationMs: dcompDuration)))
            {
                usedDComp = true;
                // 收起前等 1 个 DWM VSync 让舞台无缝接管，再隐主体避免 1 帧闪烁。
                if (!expanding) DwmFlush();
                SetPanelAlpha(0);
                GamePanelMotion.ApplyRestRegion(Handle, width, height, S(4), redraw: false);
                await Task.Delay(dcompDuration + 8, token);
                return;
            }

            // 降级路径（无 DComp 环境）：恢复满不透明度走原 SetWindowRgn 路径
            SetPanelAlpha(255);
            SetHighResTimer(true);
            var start = Stopwatch.GetTimestamp();
            while (!IsClosed)
            {
                token.ThrowIfCancellationRequested();
                double t = ElapsedMs(start, Stopwatch.GetTimestamp()) / Math.Max(1.0, GameToolPages.Duration(expanding));
                if (!GamePanelMotion.ShowFrame(Handle, width, height, S(56), GameToolPages.Reveal(expanding, t), restRadius: S(4)))
                {
                    core.ReportGamepadDiagnostic("game-tools-motion-failed");
                    break;
                }
                if (t >= 1) break;
                await Task.Delay(10, token);
            }
        }
        finally
        {
            // 代次保护：若已有新一轮开合启动，旧任务绝不覆盖新动画的舞台或主体透明度。
            if (myGen == animateGeneration)
            {
                IsAnimating = false;
                if (!motionTimerActive) SetHighResTimer(false);
                if (!IsClosed)
                {
                    if (expanding || token.IsCancellationRequested)
                    {
                        if (usedDComp)
                        {
                            ApplyBounds(position, atomic: true);
                            RevealHostAndHideStage();
                        }
                        else
                        {
                            SetPanelAlpha(255);
                            if (!GamePanelMotion.ShowFrame(Handle, width, height, S(56), 1, restRadius: S(4)))
                                core.ReportGamepadDiagnostic("game-tools-motion-reset-failed");
                            ApplyBounds(position);
                        }
                        PlaceEditor();
                        Draw();
                    }
                    else if (usedDComp)
                    {
                        SetPanelAlpha(0);
                        stage?.Hide();
                    }
                }
            }
        }
    }

    private void ActivateEditor()
    {
        // 用户主动点击或聚焦搜索/命名输入框时立即收口高度与焦框过渡，保证输入零等待。
        CancelHeightMorph(true);
        ClearFocusMotion();
        PlaceEditor(true);
        SetFocus(edit);
    }

    private void PlaceEditor(bool activate = false)
    {
        if (IsClosed || edit == 0) return;
        string text = Filtering ? query : HandRouteName;
        int offsetY = editor.Pinned ? 0 : -scrollPx;
        int editTopPx = S(editor.Y) + offsetY;
        int editBottomPx = S(editor.Bottom) + offsetY;
        bool show = !IsAnimating && !heightMorphing && editor.W > 0 &&
            (editor.Pinned || editTopPx >= S(clipTop) && editBottomPx <= S(limit)) &&
            (activate || GetFocus() == edit || text.Length != 0);
        if (show)
        {
            if (editFont == 0 || fontPixels != S(14))
            {
                fontPixels = S(14);
                var font = Font(14, false);
                SendMessageW(edit, 0x30, font, 1);
                if (editFont != 0) DeleteObject(editFont);
                editFont = font;
            }
            int leftPad = Filtering ? 30 : 10;
            int rightPad = Filtering && query.Length > 0 ? 32 : 10;
            int ex = S(editor.X + leftPad);
            int ey = S(editor.Y + (editor.H - 20) / 2) + offsetY;
            int ew = Math.Max(10, S(editor.W - leftPad - rightPad));
            int eh = S(20);
            if (!lastEditVisible || ex != lastEditX || ey != lastEditY || ew != lastEditW || eh != lastEditH)
            {
                SetWindowPos(edit, 0, ex, ey, ew, eh, 0x14);
                lastEditX = ex; lastEditY = ey; lastEditW = ew; lastEditH = eh;
            }
            if (EditText() != text)
            {
                syncing = true;
                try { SetWindowTextW(edit, text); }
                finally { syncing = false; }
            }
            bool readOnly = Page == "hand" && state.HandEditingRouteId.Length > 0;
            if (!lastEditVisible || readOnly != lastEditReadOnly)
            {
                SendMessageW(edit, 0xcf, readOnly ? 1 : 0, 0);
                lastEditReadOnly = readOnly;
            }
        }
        bool currentlyVisible = IsWindowVisible(edit);
        if (show != currentlyVisible) ShowWindow(edit, show ? 4 : 0);
        lastEditVisible = show;
    }

    private string EditText()
    {
        var value = new StringBuilder(82);
        GetWindowTextW(edit, value, value.Capacity);
        return value.ToString();
    }

    private int Hit(nint at)
    {
        int x = unchecked((short)at), y = unchecked((short)(at >> 16));
        bool Inside(Slot r, int offsetY = 0) => r.W > 0 && x >= S(r.X) && x < S(r.End) && y >= S(r.Y) + offsetY && y < S(r.Bottom) + offsetY;
        if (Inside(close)) return -2;
        if (Inside(back)) return -3;
        for (int t = 0; t < headerTabs.Count; t++)
            if (Inside(headerTabs[t].Area)) return -(10 + t);
        if (!Filtering && editor.W > 0 && Inside(editor, editor.Pinned ? 0 : -scrollPx)) return -4;

        // 分类/预设下拉展开时视作轻量模态层：仅命中下拉列表、对应触发钮（按实际滚动偏移）与顶栏，点击背景工具栏统一收起下拉防误点全选/全禁。
        if (Filtering && !EditingEnemy && groupPage.Length > 0)
        {
            int triggerIdx = IndexOf(groupPage);
            if (triggerIdx >= 0 && triggerIdx < slots.Length)
            {
                var tr = slots[triggerIdx];
                if (tr.W > 0 && Inside(tr, tr.Pinned ? 0 : -scrollPx)) return triggerIdx;
            }
            int pickerTopPx = S(clipTop), pickerLimitPx = S(limit);
            for (int i = slots.Length - 1; i >= gridStart; i--)
            {
                var r = slots[i];
                if (r.W > 0 && y >= pickerTopPx && y < pickerLimitPx && Inside(r, -scrollPx)) return i;
            }
            return HitOutsidePicker;
        }

        // 路线列表合集翻页微钮（LT/RT 对应鼠标 < > 切换合集）与管理态右侧可点击退出微钮
        if (Page == "routes" && prompt == null && !returnFailed)
        {
            if (routeManageActive)
            {
                if (routeManageExit.W > 0 && Inside(routeManageExit)) return HitRouteManageExit;
            }
            else
            {
                if (leftSubTrigger.W > 0 && Inside(leftSubTrigger)) return HitSubPrev;
                if (rightSubTrigger.W > 0 && Inside(rightSubTrigger)) return HitSubNext;
            }
        }

        // 先判置顶控件，再判滚动区，与自绘物理偏移保持严格同源一致，避免表头/底栏下的滚动项误截获点击。
        for (int i = slots.Length - 1; i >= 0; i--)
        {
            var r = slots[i];
            if (r.W > 0 && r.Pinned && Inside(r)) return i;
        }
        int clipTopPx = S(clipTop), limitPx = S(limit);
        for (int i = slots.Length - 1; i >= 0; i--)
        {
            var r = slots[i];
            if (r.W > 0 && !r.Pinned && y >= clipTopPx && y < limitPx && Inside(r, -scrollPx))
            {
                // 路线卡片右上角「⋯」独立管理入口优先于卡片主体启动导航，支持键鼠免启动直接管理/删除（含损坏路线）。
                if (Page == "routes" && i >= routesGridStart && i < routesFooterStart &&
                    entries[i].Key.StartsWith("switch:", StringComparison.Ordinal) &&
                    Inside(CardManageRect(r), -scrollPx))
                    return RouteCardManageHitBase + i;
                return i;
            }
        }
        return -1;
    }

    private string? At(int hit)
    {
        if (hit == -2) return "close";
        if (hit == -3) return "back";
        if (hit == HitSubPrev) return "sub:prev";
        if (hit == HitSubNext) return "sub:next";
        if (hit == HitOutsidePicker) return "back";
        if (hit == HitRouteManageExit) return "back";
        if (hit >= RouteCardManageHitBase)
        {
            int ci = hit - RouteCardManageHitBase;
            return ci >= 0 && ci < entries.Count && entries[ci].Key.StartsWith("switch:", StringComparison.Ordinal)
                ? "manage:" + entries[ci].Key[7..] : null;
        }
        if (hit <= -10)
        {
            int idx = -(hit + 10);
            return idx >= 0 && idx < headerTabs.Count ? "page:" + headerTabs[idx].PageKey : null;
        }
        return hit >= 0 ? entries.ElementAtOrDefault(hit)?.Key : null;
    }

    // 窗口消息命中测试：主体 HWND 始终维持最终逻辑尺寸，直接委托 Hit 即可。
    private int HitWindow(nint at) => Hit(at);

    // 键鼠与手柄输入模式互切时同步重排顶栏肩键、底栏提示避让与输入框位置，并钳位滚动边界与校验可见焦点。
    private void SyncInputModeLayout()
    {
        if (!usingPad) padPressedButton = GamepadButtons.None;
        if (!ShowFocusVisual) ClearFocusMotion();
        Arrange();
        EnsureSelectedHasVisibleSlot();
        ClampScrollToRange();
        PlaceEditor();
    }

    private void Wheel(int wheelDelta)
    {
        if (maxScroll <= 0 || wheelDelta == 0 || IsAnimating) return;
        CancelHeightMorph(true);
        ClearFocusMotion();
        double step = Filtering && groupPage.Length == 0 ? 86.0 : 64.0;
        double deltaLogical = (-wheelDelta / 120.0) * step;
        bool switchedToMouse = usingPad;
        bool hadFocusVisual = ShowFocusVisual;
        usingPad = false;
        keyboardFocus = false;
        bool hadVisualClear = hover != -1 || pressed != null || hadFocusVisual;
        ClearHover();
        pressed = null;
        if (switchedToMouse) SyncInputModeLayout();
        if (!AnimationsEnabled() || !IsWindowVisible(Handle))
        {
            // 关闭系统动画时保留双精度累计位移，确保高分辨率微步滚轮（如 120 次 -1）比例严格守恒。
            scrollCurrent = Math.Clamp(scrollCurrent + deltaLogical, 0, maxScroll);
            scrollTarget = scrollCurrent;
            scrollVelocity = 0.0;
            scrollSmoothing = false;
            if (!HasActiveMotion) StopMotionTimer();
            int nextPx = Math.Clamp((int)Math.Round(scrollCurrent * scale), 0, MaxScrollPx);
            int nextLogical = Math.Clamp((int)Math.Round(scrollCurrent), 0, maxScroll);
            bool changed = nextPx != scrollPx || nextLogical != scroll || switchedToMouse || hadVisualClear;
            scrollPx = nextPx;
            scroll = nextLogical;
            if (changed) { PlaceEditor(); Draw(); }
            return;
        }

        long now = Stopwatch.GetTimestamp();
        if (scrollSmoothing)
        {
            // 先按真实流逝时间积分当前速度与位置，绝不重置丢弃已有时间差；反向滚轮适当衰减旧向惯性让手感更跟手。
            AdvanceScrollPhysics(now);
            if (scrollVelocity * deltaLogical < 0)
                scrollVelocity *= 0.25;
        }
        else
        {
            scrollCurrent = Math.Clamp(scrollCurrent, 0, maxScroll);
            scrollTarget = scrollCurrent;
            scrollVelocity = 0.0;
            scrollLastTick = now;
        }

        scrollTarget = Math.Clamp(scrollTarget + deltaLogical, 0, maxScroll);

        // 已在顶/底边界且无剩余位移与速度时，绝不空启帧调度或制造无效脏帧。
        bool needMotion = Math.Abs(scrollTarget - scrollCurrent) >= 0.25 || Math.Abs(scrollVelocity) >= 8.0;
        if (!needMotion)
        {
            int nextPx = Math.Clamp((int)Math.Round(scrollTarget * scale), 0, MaxScrollPx);
            int nextLogical = Math.Clamp((int)Math.Round(scrollTarget), 0, maxScroll);
            bool moved = nextPx != scrollPx || nextLogical != scroll;
            SetScrollImmediate(nextLogical);
            if (switchedToMouse || hadVisualClear || moved)
            {
                PlaceEditor();
                Draw();
            }
            return;
        }

        scrollSmoothing = true;
        if (switchedToMouse || hadVisualClear)
        {
            // 输入模式切换或清除悬停态需重绘全画布，交给下一帧统一上屏，绝不在 WM_MOUSEWHEEL 内同步阻塞绘制。
            scrollFastPathValid = false;
            cacheDirty = true;
        }
        if (!EnsureMotionTimer())
        {
            SetScrollImmediate((int)Math.Round(scrollTarget));
            PlaceEditor();
            Draw();
        }
    }

    private void Draw()
    {
        scrollFastPathValid = false;
        cacheDirty = true;
        // DComp 舞台接管高度过渡期间宿主处于透明避让态，仅标脏待收尾交接重绘，避免无意义 WM_PAINT。
        if (!IsClosed && !heightMorphing) InvalidateRect(Handle, 0, false);
    }

    private static nint EditDispatch(nint h, uint msg, nint w, nint l, nuint id, nuint refData)
    {
        if (active is { } self && h == self.edit && msg == 0x100 && w is 13 or 27)
        {
            SetFocus(self.Handle);
            return 0;
        }
        return DefSubclassProc(h, msg, w, l);
    }

    private static nint Dispatch(nint h, uint msg, nint w, nint l)
    {
        if (active is { } self && self.Handle == h) try
        {
            switch (msg)
            {
                case 0x0f:
                    var dc = BeginPaint(h, out var info);
                    try { self.Paint(dc, forWindow: true); } finally { EndPaint(h, ref info); }
                    return 0;
                case 0x318: self.Paint(w, forWindow: true); return 0;
                case WmAppMotionFrame:
                    self.pacer?.AcknowledgeFrame();
                    self.TickMotion();
                    return 0;
                case WmAppMotionFallback:
                    if (self.HasActiveMotion && !self.EnsureMotionTimer())
                        self.CancelHeightMorph(true);
                    return 0;
                case 0x113 when (nuint)w == MotionTimerId:
                    self.TickMotion();
                    return 0;
                case 0x113 when (nuint)w == NoticeTimerId:
                    self.StopNoticeTimer();
                    if (!self.returnFailed && self.prompt == null && self.notice.Length > 0)
                        self.SetNotice("");
                    return 0;
                case 0x14: return 1;
                case 0x10: _ = self.InvokeAsync("close"); return 0;
                case 0x138:
                case 0x133:
                    SetTextColor(w, Color(InkPrimary));
                    SetBkColor(w, Color(BgInput));
                    return self.backgroundBrush;
                case 0x111 when l == self.edit && (w >> 16) == 0x200:
                    if (self.EditText().Length == 0) ShowWindow(self.edit, 0);
                    self.Draw();
                    return 0;
                case 0x111 when l == self.edit && (w >> 16) == 0x300 && !self.syncing:
                    if (self.Filtering) { self.query = self.EditText(); self.groupPage = ""; self.Render(true); }
                    else self.name = self.EditText();
                    return 0;
                case 0x200:
                {
                    // 换算为屏幕绝对坐标比对，避免面板变高盖到静置鼠标指针时触发伪 WM_MOUSEMOVE 把手柄玩家踢回键鼠模式。
                    int cx = unchecked((short)l), cy = unchecked((short)(l >> 16));
                    var screenPt = GetWindowRect(h, out var wr)
                        ? new Point { X = wr.X + cx, Y = wr.Y + cy }
                        : new Point { X = cx, Y = cy };
                    bool moved = !self.lastScreenPointer.HasValue ||
                        Math.Abs(screenPt.X - self.lastScreenPointer.Value.X) >= 2 ||
                        Math.Abs(screenPt.Y - self.lastScreenPointer.Value.Y) >= 2;
                    if (moved)
                    {
                        self.lastScreenPointer = screenPt;
                        bool switched = self.usingPad;
                        bool hadKeyFocus = self.keyboardFocus;
                        bool hadFocusMotion = self.focusSliding;
                        self.usingPad = false;
                        self.keyboardFocus = false;
                        self.ClearFocusMotion();
                        if (switched) self.SyncInputModeLayout();
                        // Hover() 仅在命中项改变时自调 Draw()；此处仅在输入模式切换、退出键盘焦点或清除焦点动画时补一次重绘，
                        // 彻底杜绝滚轮途中鼠标轻微抖动触发无意义整窗重绘。
                        self.Hover(self.HitWindow(l));
                        if (switched || hadKeyFocus || hadFocusMotion) self.Draw();
                    }
                    return 0;
                }
                case 0x2a3:
                    if (!self.usingPad) self.lastScreenPointer = null;
                    self.ClearHover(); self.Draw(); return 0;
                case 0x201:
                {
                    bool morphTargetShifted = self.heightMorphing && self.heightMorphTargetChanged;
                    self.CancelHeightMorph(true);
                    self.ClearFocusMotion();
                    bool wasPad = self.usingPad;
                    string? keyBeforeShift = wasPad ? self.At(self.HitWindow(l)) : null;
                    self.usingPad = false;
                    self.keyboardFocus = false;
                    if (wasPad) self.SyncInputModeLayout();
                    self.ClearHover();
                    SetFocus(h);
                    if (!self.CanInteract && self.prompt == null) return 0;
                    self.preferredX = null; self.preferredColumn = -1;
                    var down = self.HitWindow(l);
                    string? downKey = self.At(down);
                    // 动画期异步回刷改变了可见列表或焦点时，正文区域首次点击仅收口呈现最新内容（页签切换与返回/关闭不受阻）。
                    if (morphTargetShifted && down >= 0 && downKey != null && !downKey.StartsWith("page:", StringComparison.Ordinal))
                    {
                        self.Draw();
                        return 0;
                    }
                    // 1) 模态弹窗在手柄→键鼠切布局时（如英文 ChooseFarm 两行变一行）只要按下前后命中按钮变化即吸收本次点击，
                    //    防止原「取消」坐标瞬间落入「开启并绘制」（P1-1）；
                    // 2) 非弹窗页面防护手柄→键鼠重排导致原非破坏按钮坐标瞬间落进破坏性按钮。
                    if (wasPad &&
                        ((self.prompt != null && keyBeforeShift != downKey) ||
                         (down >= 0 && down < self.entries.Count && self.entries[down].Destructive &&
                          keyBeforeShift != null && keyBeforeShift != self.entries[down].Key)))
                    {
                        self.Draw();
                        return 0;
                    }
                    if (down == -4 && self.CanInteract) { self.ActivateEditor(); return 0; }
                    if (down >= 0 && down < self.entries.Count && !self.entries[down].Enabled) return 0;
                    self.pressedIndex = down;
                    self.pressed = downKey;
                    if (self.pressed != null) SetCapture(h);
                    self.Draw();
                    return 0;
                }
                case 0x215: self.pressed = null; self.Draw(); return 0;
                case 0x202:
                    var index = self.HitWindow(l); var key = self.pressed;
                    self.pressed = null;
                    if (GetCapture() == h) ReleaseCapture();
                    self.Draw();
                    if (key != null && index == self.pressedIndex && key == self.At(index) &&
                        (index < 0 || index >= RouteCardManageHitBase || self.entries[index].Enabled))
                    {
                        // 管理锁定态下点击顶栏「刷新」等非底栏按钮时，保持管理底栏焦点区间不被带偏。
                        if (index >= 0 && index < self.entries.Count &&
                            (!self.routeManageActive || index >= self.routesFooterStart))
                            self.Select(index);
                        _ = self.InvokeAsync(key);
                    }
                    return 0;
                case 0x205:
                {
                    // 路线列表卡片右键快捷入口：直接进入该路线管理态（含损坏路线），免启动导航即可修改或删除。
                    if (self.Page == "routes" && self.CanInteract && self.prompt == null && !self.returnFailed)
                    {
                        self.usingPad = false;
                        self.keyboardFocus = false;
                        int rHit = self.HitWindow(l);
                        int cardIdx = rHit >= RouteCardManageHitBase ? rHit - RouteCardManageHitBase : rHit;
                        if (cardIdx >= self.routesGridStart && cardIdx < self.routesFooterStart &&
                            cardIdx < self.entries.Count && self.entries[cardIdx].Key.StartsWith("switch:", StringComparison.Ordinal))
                        {
                            _ = self.InvokeAsync("manage:" + self.entries[cardIdx].Key[7..]);
                        }
                    }
                    return 0;
                }
                case 0x20a: self.Wheel(unchecked((short)((long)w >> 16))); return 0;
                case 0x100:
                    if ((w == 13 || w == 27) && (l & (1 << 30)) != 0) return 0;
                    var action = (int)w switch
                    {
                        13 => GamepadAction.Accept,
                        27 => GamepadAction.Back,
                        37 => GamepadAction.Left,
                        38 => GamepadAction.Up,
                        39 => GamepadAction.Right,
                        40 => GamepadAction.Down,
                        _ => (GamepadAction?)null
                    };
                    if (action.HasValue) _ = self.HandleKeyboardActionAsync(action.Value);
                    return 0;
            }
        }
        catch (Exception ex) { self.core.ReportGamepadDiagnostic("game-tools-window", ex.GetType().Name); }
        return DefWindowProcW(h, msg, w, l);
    }

    internal static bool LeaveEditor(nint h, uint msg, nuint key)
    {
        if (active == null || h != active.edit || msg != 0x100 || key is not (13 or 27)) return false;
        SetFocus(active.Handle);
        return true;
    }

    private static uint Color(uint rgb) => ((rgb & 255) << 16) | (rgb & 0xff00) | (rgb >> 16);
    private nint Font(int size, bool bold) => CreateFontW(-S(size), 0, 0, 0, bold ? 600 : 400, 0, 0, 0, 1, 0, 0, 5, 0, "Microsoft YaHei UI");

    // 窗口级字体复用缓存（按真实物理字号与字重索引），热滚动期间零 CreateFontW / DeleteObject；
    // 达到容量上限清理前先将目标 DC 恢复为系统字体，避免删除仍被选入 DC 的 HFONT。
    private nint GetOrCreateFont(nint dc, int size, bool bold)
    {
        int pixels = Math.Max(1, S(size));
        var key = (pixels, bold);
        if (fontCache.TryGetValue(key, out var cached) && cached != 0)
            return cached;
        if (fontCache.Count >= MaxCachedFonts)
        {
            if (dc != 0) SelectObject(dc, GetStockObject(17));
            ReleaseFonts();
        }
        nint created = CreateFontW(-pixels, 0, 0, 0, bold ? 600 : 400, 0, 0, 0, 1, 0, 0, 5, 0, "Microsoft YaHei UI");
        if (created != 0)
        {
            fontCache[key] = created;
            FontCreateCount++;
        }
        return created;
    }

    private void Paint(nint target) => Paint(target, forWindow: false, blitToTarget: true);

    private void Paint(nint target, bool forWindow, bool blitToTarget = true)
    {
        if (width <= 0 || height <= 0 || target == 0) return;

        // 未标脏的静止态 WM_PAINT 直接从离屏缓存原样上屏，零 GDI+ 重复绘制。
        if (forWindow && blitToTarget && !cacheDirty && !suppressBakedUnderline &&
            cacheDc != 0 && cacheW == width && cacheH == height)
        {
            BitBlt(target, 0, 0, width, height, cacheDc, 0, 0, 0xcc0020);
            return;
        }

        int clipTopPx = S(clipTop);
        int limitPx = S(limit);
        int bodyH = limitPx - clipTopPx;
        // 避开外框 1px 抗锯齿描边像素，确保滚动画布平移与滚动条清理绝不蹭伤左右细银边。
        int borderPadPx = Math.Max(2, (int)Math.Ceiling(1.5 * scale) + 1);
        int bodyLeftPx = borderPadPx;
        int bodyRightPx = Math.Clamp(S(LogicalWidth - 10), bodyLeftPx, Math.Max(bodyLeftPx, width - borderPadPx));
        int scrollLaneRightPx = Math.Max(bodyRightPx, width - borderPadPx);
        int bodyW = bodyRightPx - bodyLeftPx;
        int deltaPx = scrollPx - cachedScrollPx;
        bool canRollingScroll = forWindow && blitToTarget &&
            scrollFastPathValid && !suppressBakedUnderline &&
            cacheDc != 0 && cacheW == width && cacheH == height &&
            cachedBodyTopPx == clipTopPx && cachedBodyBottomPx == limitPx &&
            bodyW > 0 && bodyH > 0 &&
            deltaPx != 0 && Math.Abs(deltaPx) < bodyH &&
            CanvasTool == "pan" && prompt == null && !returnFailed &&
            !focusSliding && !tabSliding &&
            (editor.W == 0 || editor.Pinned);

        nint dc;
        nint tempBitmap = 0, tempOriginal = 0;
        bool useCache = forWindow;
        if (useCache)
        {
            if (cacheW != width || cacheH != height) scrollFastPathValid = false;
            if (!EnsureSurface(target, ref cacheDc, ref cacheBmp, ref cacheOldBmp, ref cacheW, ref cacheH, width, height))
                throw new InvalidOperationException(UiText.Get("无法创建工具台画布"));
            dc = cacheDc;
        }
        else
        {
            dc = CreateCompatibleDC(target);
            tempBitmap = CreateCompatibleBitmap(target, width, height);
            if (dc == 0 || tempBitmap == 0)
            {
                if (dc != 0) DeleteDC(dc);
                if (tempBitmap != 0) DeleteObject(tempBitmap);
                throw new InvalidOperationException(UiText.Get("无法创建工具台画布"));
            }
            tempOriginal = SelectObject(dc, tempBitmap);
        }
        int drawOffsetY = 0;
        int Sy(int logicalY) => S(logicalY) + drawOffsetY;
        var oldFont = SelectObject(dc, GetStockObject(17));
        SelectObject(dc, GetStockObject(8));
        SelectObject(dc, GetStockObject(18));
        SetBkMode(dc, 1);

        void FillRectPx(int x, int y, int w, int h, uint rgb)
        {
            if (w <= 0 || h <= 0) return;
            SetDCBrushColor(dc, Color(rgb));
            Rectangle(dc, x, y, x + w + 1, y + h + 1);
        }

        void RectLogical(Slot r, uint rgb) =>
            FillRectPx(S(r.X), Sy(r.Y), Math.Max(1, S(r.End) - S(r.X)), Math.Max(1, S(r.Bottom) - S(r.Y)), rgb);

        void Box(Slot r, uint fillRgb, int radius = 4, uint? borderRgb = null, float borderW = 1f)
        {
            int x = S(r.X), y = Sy(r.Y), end = S(r.End), bottom = Sy(r.Bottom);
            if (end <= x || bottom <= y) return;
            int rad = Math.Clamp(S(radius), 0, Math.Min(end - x, bottom - y) / 2);
            if (!DrawSmoothRoundBox(dc, x, y, end - x, bottom - y, rad, fillRgb, borderRgb, borderW))
            {
                if (!reportedShapeFailure) core.ReportGamepadDiagnostic("game-tools-smoothing-unavailable");
                reportedShapeFailure = true;
                SetDCBrushColor(dc, Color(fillRgb));
                RoundRect(dc, x, y, end + 1, bottom + 1, rad * 2, rad * 2);
            }
        }

        void Text(string value, Slot area, int size, uint rgb, bool center = false, bool bold = false, bool wrap = false, bool rightAlign = false)
        {
            if (value.Length == 0 || area.W <= 0) return;
            var r = new Rect(S(area.X), Sy(area.Y), S(area.End), Sy(area.Bottom));
            nint font = GetOrCreateFont(dc, size, bold);
            if (font != 0) SelectObject(dc, font);
            SetTextColor(dc, Color(rgb));
            uint align = center ? 1u : rightAlign ? 2u : 0u;
            DrawTextW(dc, value, -1, ref r, (wrap ? 0x8810u : 0x8824u) | align);
        }

        // 用真实 GDI 字体度量文字物理像素宽，为内嵌手柄键帽精确守住呼吸留白，杜绝跨 DPI 贴字。
        int MeasureTextPx(string value, int size, bool bold)
        {
            if (value.Length == 0) return 0;
            nint font = GetOrCreateFont(dc, size, bold);
            if (font != 0) SelectObject(dc, font);
            return GetTextExtentPoint32W(dc, value, value.Length, out var sz)
                ? sz.X
                : S(bold ? UnitsBold(value, size) : Units(value, size));
        }

        void Keycap(string button, int x, int y, int size = 20, bool inverted = false, double ringProgress = -1, bool disabled = false, bool pressedVisual = false)
        {
            string glyph = ButtonsForDevice(button);
            uint bg = disabled ? KeycapDisabledFill : pressedVisual ? Gold : inverted ? KeycapInk : KeycapFill;
            uint fg = disabled ? DisabledInk : pressedVisual ? KeycapInk : inverted ? IvoryPlate : KeycapInk;
            int cx = S(x) + S(size) / 2;
            int cy = Sy(y) + S(size) / 2;
            int rad = Math.Max(4, S(size) / 2);
            if (ringProgress >= 0 && !disabled)
            {
                // 长按 X 清空外圈轨道 + 香槟金进度弧
                DrawRingArc(dc, cx, cy, rad + Math.Max(2, S(3)), 0, 360, HairlineStrong, Math.Max(1.5f, (float)(1.8 * scale)));
                if (ringProgress > 0.01)
                    DrawRingArc(dc, cx, cy, rad + Math.Max(2, S(3)), -90, (float)(360.0 * ringProgress), Gold, Math.Max(2f, (float)(2.2 * scale)));
            }
            DrawFilledCircle(dc, cx, cy, rad, bg);
            int fontSize = glyph is "□" or "△" ? Math.Max(11, size - 6) : Math.Max(10, size - 8);
            Text(glyph, new(x, y, size, size), fontSize, fg, true, true);
        }

        void Shoulder(Slot r, string button)
        {
            string label = ButtonsForDevice(button);
            bool padDown = usingPad && ((button == "LB" && padPressedButton == GamepadButtons.LB) ||
                (button == "RB" && padPressedButton == GamepadButtons.RB));
            Box(r, padDown ? BgWarmHover : ShoulderFill, 3, padDown ? Gold : ShoulderBorder, 1f);
            Text(label, r, 11, padDown ? Gold : 0xC8CCD6u, true, true);
        }

        void EscCap(int x, int y)
        {
            var r = new Slot(x, y, 32, 20);
            Box(r, 0x1C1F27, 3, HairlineStrong, 1f);
            Text("Esc", r, 11, 0x9FA4B0, true, false);
        }

        void Checkbox(int x, int y, bool active, bool onIvory = false)
        {
            var r = new Slot(x, y, 16, 16);
            Box(r, active ? (onIvory ? IvoryPlate : BgWarmWash) : BgInput, 2, active ? Gold : ShoulderBorder, 1f);
            if (active) Box(new(x + 4, y + 4, 8, 8), Gold, 1);
        }

        void Diamond(int x, int y, int half, uint rgb) => DrawDiamondShape(dc, S(x), Sy(y), Math.Max(2, S(half)), rgb);

        void Glyph(string key, int x, int y, int size, uint rgb)
        {
            if (!TryDrawGlyph(dc, key, S(x), Sy(y), size, rgb) && !reportedGlyphFailure)
            {
                core.ReportGamepadDiagnostic("game-tools-glyph-unavailable");
                reportedGlyphFailure = true;
            }
        }

        void PaintScrollbar()
        {
            if (maxScroll <= 0) return;
            int trackTop = S(clipTop + 6);
            int trackBottom = S(limit - 6);
            int trackPx = trackBottom - trackTop;
            // 极窄/极矮视口（如多合集折行压扁正文区）轨道无有效空间时跳过绘制，避免 Math.Clamp 参数越界。
            if (trackPx < 4) return;
            int maxPx = Math.Max(1, MaxScrollPx);
            int minThumbPx = Math.Min(trackPx, Math.Max(10, S(18)));
            int thumbPx = Math.Clamp((int)Math.Round((double)trackPx * trackPx / (trackPx + maxPx)), minThumbPx, trackPx);
            int thumbY = trackTop + (int)Math.Round((double)(trackPx - thumbPx) * scrollPx / maxPx);
            int thumbW = Math.Max(2, S(3));
            DrawSmoothRoundBox(dc, S(LogicalWidth - 8), thumbY, thumbW, thumbPx, Math.Max(1, Math.Min(thumbW / 2, S(2))), HairlineStrong, null, 0f);
        }

        void PaintCanvasStrip()
        {
            // 54px 超薄选点微条：左侧香槟金竖边 + 图标 + 工具名（L2 15px）+ 已选点数（L3 14px）+ 提示（L4 13px）+ 返回工作台
            Box(new(0, 0, LogicalWidth, LogicalHeight), BgMain, 4, BorderOuter, 1f);
            RectLogical(new(0, 0, 3, LogicalHeight), Gold);
            var (toolName, padGuide, mouseGuide) = GameToolPages.CanvasPrompt(CanvasTool);
            string glyphKey = "tool:" + CanvasTool;
            int cy = (LogicalHeight - 22) / 2;
            Glyph(glyphKey, 16, cy, 22, Gold);
            int titleW = Units(toolName, 15) + 8;
            Text(toolName, new(46, 0, titleW, LogicalHeight), 15, InkPrimary, false, true);
            int x = 46 + titleW + 10;
            RectLogical(new(x, 14, 1, LogicalHeight - 28), HairlineStrong);
            x += 14;
            string countText = UiText.Format($"已选 {state.SelectedCount} 点");
            int countW = Units(countText, 14) + 8;
            Text(countText, new(x, 0, countW, LogicalHeight), 14, Gold, false, true);
            x += countW + 14;

            var backSlot = slots.Length > 0 ? slots[0] : new Slot(LogicalWidth - 110, 11, 96, 32);
            int hintEnd = backSlot.X - 12;
            if (usingPad)
            {
                string verb = GameToolPages.CanvasPrimaryVerb(CanvasTool);
                int guideW = Units(padGuide, 13) + 8;
                int verbW = Units(verb, 13) + 28;
                if (x + guideW + verbW < hintEnd)
                {
                    Text(padGuide, new(x, 0, guideW, LogicalHeight), 13, InkSecondary);
                    x += guideW + 10;
                    Keycap("A", x, (LogicalHeight - 18) / 2, 18);
                    Text(verb, new(x + 24, 0, hintEnd - x - 24, LogicalHeight), 13, InkPrimary);
                }
                else if (x + 40 < hintEnd)
                {
                    Text(padGuide, new(x, 0, hintEnd - x, LogicalHeight), 13, InkSecondary);
                }
                bool hot = hover == 0;
                bool down = pressed != null && pressedIndex == 0;
                if (hot || down) Box(backSlot, down ? BgFooter : BgHover, 4, HairlineStrong, 1f);
                Keycap("B", backSlot.X + 4, backSlot.Y + (backSlot.H - 18) / 2, 18);
                Text(UiText.Get("返回工作台"), new(backSlot.X + 28, backSlot.Y, backSlot.W - 30, backSlot.H), 13, hot || down ? InkPrimary : InkSecondary);
            }
            else
            {
                if (x + 40 < hintEnd)
                    Text(mouseGuide, new(x, 0, hintEnd - x, LogicalHeight), 13, InkSecondary);
                bool hot = hover == 0;
                bool down = pressed != null && pressedIndex == 0;
                Box(backSlot, down ? BgFooter : hot ? BgHover : BgRaised, 4, hot ? Gold : HairlineStrong, 1f);
                Text(UiText.Get("Esc 返回"), backSlot, 13, hot || down ? InkPrimary : InkSecondary, true);
            }
        }

        void PaintHeader()
        {
            // 顶部 44px 标尺底部分隔线
            RectLogical(new(0, headerHeight, LogicalWidth, 1), Hairline);

            // 关闭按钮
            bool closeHot = hover == -2;
            if (closeHot) Box(close, BgHover, 4, HairlineStrong, 1f);
            Text("×", close, 17, closeHot ? InkPrimary : InkSecondary, true);

            // 弹窗或子页顶栏（L1 16px）
            if (prompt != null || returnFailed)
            {
                if (destructivePrompt)
                    Glyph("warn", 16, 13, 18, DangerInk);
                else
                    Diamond(24, 22, 4, Gold);
                Text(title, new(40, 0, LogicalWidth - 88, headerHeight), 16, InkPrimary, false, true);
                return;
            }

            if (back.W > 0)
            {
                bool backHot = hover == -3;
                if (backHot) Box(back, BgHover, 4, HairlineStrong, 1f);
                Text("‹", back, 19, backHot ? InkPrimary : InkSecondary, true);
                RectLogical(new(back.End + 6, 12, 1, 20), HairlineStrong);
                int hx = back.End + 16;
                if (Page == "hand")
                {
                    Glyph("pen", hx, 13, 18, Gold);
                    hx += 24;
                    string cat = state.HandCategory == "collectible" ? UiText.Get("收集物路线") : UiText.Get("每日刷新路线");
                    string stage = state.HandDrawnActive ? UiText.Get("正在绘制") : state.HandDrawnPending ? UiText.Get("草稿已保留") : UiText.Get("选择类型开始");
                    string handTitle = UiText.Get("手绘路线");
                    int handTitleW = Units(handTitle, 16) + 12;
                    Text(handTitle, new(hx, 0, handTitleW, headerHeight), 16, InkPrimary, false, true);
                    Text($"·  {cat}  ·  {stage}", new(hx + handTitleW + 2, 0, 320, headerHeight), 13, InkSecondary);
                    string pts = UiText.Format($"已绘制 {state.HandDrawnCount} 点");
                    Text(pts, new(LogicalWidth - 220, 0, 170, headerHeight), 14, Gold, false, true, false, true);
                }
                else
                {
                    Diamond(hx + 4, 22, 4, Gold);
                    Text(title, new(hx + 16, 0, 280, headerHeight), 16, InkPrimary, false, true);
                    if (EditingEnemy && enemyDraft != null)
                    {
                        int selCount = enemyDraft.Count;
                        string rightInfo = filters.L($"已选 {selCount} 项条件", $"{selCount} active");
                        Text(rightInfo, new(LogicalWidth - 240, 0, 190, headerHeight), 13, Gold, false, false, false, true);
                    }
                }
                return;
            }

            // 顶栏 4 签直达标尺（L1 16px，切签香槟金下划线 140ms 丝滑横移）
            if (leftShoulder.W > 0) Shoulder(leftShoulder, "LB");
            int activeTabIndex = -1;
            for (int t = 0; t < headerTabs.Count; t++)
            {
                var tab = headerTabs[t];
                if (tab.Active) activeTabIndex = t;
                bool hot = hover == -(10 + t);
                uint textCol = tab.Active ? InkPrimary : hot ? 0xD4D7DFu : InkSecondary;
                int padLeft = tab.Area.W < 84 ? 4 : 10;
                int x = tab.Area.X + padLeft;
                if (tab.PageKey == "nav" && tab.Area.W >= 68)
                {
                    // 菱形三态语义色：已完成青玉绿、已暂停暗灰、导航中香槟金，无需在页签内拼数字即可一眼识别状态。
                    uint navDotCol = state.NavigationStatus == "finished" ? SuccessInk
                        : state.NavigationStatus == "paused" ? InkMuted
                        : Gold;
                    Diamond(x + 4, headerHeight / 2, 3, navDotCol);
                    x += 12;
                }
                // 严格把页签文字绘制区裁剪在 tab.Area 内，防止 460×400 窄屏四页签文字外溢到相邻页签或 RB 徽章（P2-A）。
                int tabRight = tab.Area.End - 4;
                int maxLabelW = Math.Max(8, tabRight - x);
                int lw = Math.Min(Units(tab.Label, 16) + 8, maxLabelW);
                Text(tab.Label, new(x, 0, lw, headerHeight), 16, textCol, false, tab.Active);
            }
            if (activeTabIndex >= 0 && !(forWindow && suppressBakedUnderline))
            {
                if (forWindow && tabSliding)
                {
                    int ux = (int)Math.Round(tabCurX * scale);
                    int uw = Math.Max(4, (int)Math.Round(tabCurW * scale));
                    FillRectPx(ux, S(headerHeight - 2), uw, Math.Max(2, S(2)), Gold);
                }
                else
                {
                    var activeArea = headerTabs[activeTabIndex].Area;
                    RectLogical(new(activeArea.X + 4, headerHeight - 2, activeArea.W - 8, 2), Gold);
                }
            }
            if (rightShoulder.W > 0) Shoulder(rightShoulder, "RB");

            // 顶栏右侧遥测区（L3 14px）
            int autoIdx = IndexOf("autoReplan");
            bool autoInHdr = autoIdx >= 0 && slots[autoIdx].W > 0 && slots[autoIdx].Y < headerHeight;
            int teleRight = autoInHdr ? slots[autoIdx].X - 16 : close.X - 12;
            int tabsEnd = rightShoulder.W > 0 ? rightShoulder.End + 16 : (headerTabs.Count > 0 ? headerTabs[^1].Area.End + 16 : 20);
            if (teleRight > tabsEnd + 80)
            {
                if (autoInHdr)
                    RectLogical(new(slots[autoIdx].X - 9, 12, 1, 20), HairlineStrong);
                RectLogical(new(close.X - 6, 12, 1, 20), HairlineStrong);

                string tele = Page switch
                {
                    "route" => GameToolPages.RouteTelemetry(state),
                    "nav" when state.Active is { } a => GameToolPages.ActiveProgress(state) is { Length: > 0 } navProg
                        ? $"{(string.IsNullOrWhiteSpace(a.Name) ? a.Id : a.Name)}  {navProg}"
                        : (string.IsNullOrWhiteSpace(a.Name) ? a.Id : a.Name),
                    "routes" when state.Active is { } a => UiText.Format($"当前：{a.Name} {GameToolPages.ActiveProgress(state)}"),
                    "routes" => UiText.Format($"共 {state.SavedRoutes.Length} 条路线"),
                    "filter" when loaded is not null => filters.English
                        ? $"{cachedFilterEnabledCount} / {cachedFilterTotalCount} enabled · {visibleIds.Count} shown"
                        : $"已选 {cachedFilterEnabledCount} / {cachedFilterTotalCount} 类 · 当前 {visibleIds.Count} 类",
                    _ => ""
                };
                if (tele.Length > 0)
                {
                    uint col = Page == "nav" && state.NavigationStatus == "finished" ? SuccessInk
                        : Page is "filter" or "routes" or "nav" ? Gold
                        : (Page == "route" && state.Start.Valid ? Gold : InkSecondary);
                    Text(tele, new(tabsEnd, 0, teleRight - tabsEnd, headerHeight), 14, col, false, Page == "route", false, true);
                }
            }
        }

        void PaintFooterChrome()
        {
            if (footerHeight <= 0) return;
            RectLogical(new(0, limit, LogicalWidth, footerHeight), BgFooter);
            RectLogical(new(0, limit, LogicalWidth, 1), Hairline);

            // 独立模态弹窗底栏不再复读左下角「B 取消 / Esc 取消 / B 重试」：
            // 取消语义直接由右侧安全按钮承载（手柄移焦到其它按钮时在安全按钮内嵌 [B] 键帽），消除双取消/双重试噪音。
            if (prompt != null || returnFailed)
                return;
            if (EditingEnemy)
            {
                int applyIdx = entries.Count - 1;
                if (applyIdx >= 0 && slots[applyIdx].W > 0)
                {
                    int bx = slots[applyIdx].X - (usingPad ? 82 : 88);
                    if (bx > 200)
                    {
                        if (usingPad)
                        {
                            Keycap("B", bx, limit + (footerHeight - 18) / 2, 18);
                            Text(filters.L("取消", "Cancel"), new(bx + 24, limit, 54, footerHeight), 14, InkSecondary);
                        }
                        else
                        {
                            EscCap(bx, limit + (footerHeight - 20) / 2);
                            Text(filters.L("取消", "Cancel"), new(bx + 38, limit, 54, footerHeight), 14, InkSecondary);
                        }
                    }
                }
                return;
            }
            if (Page == "routes")
            {
                if (routeManageActive)
                {
                    // 管理锁定态：顶部细香槟金提示线 + 锁定目标名（临时提示优先）+ 右侧轻量退出位（手柄为 B 提示，键鼠为可点击 Esc 退出微钮）。
                    RectLogical(new(0, limit, LogicalWidth, 1), BorderWarmWash);
                    int firstBtnX = routesFooterStart < slots.Length && slots[routesFooterStart].W > 0
                        ? slots[routesFooterStart].X : (routeManageExit.W > 0 ? routeManageExit.X : LogicalWidth - 100);
                    string manageLeft = notice.Length > 0 ? notice : manageTargetCaption;
                    if (footerHeight <= 60)
                    {
                        int capW = Math.Max(0, firstBtnX - 28);
                        if (capW > 60 && manageLeft.Length > 0)
                        {
                            Diamond(22, limit + footerHeight / 2, 3, Gold);
                            Text(manageLeft, new(32, limit, capW - 12, footerHeight), 14, Gold, false, true);
                        }
                    }
                    else if (manageLeft.Length > 0)
                    {
                        int capEnd = routeManageExit.W > 0 ? routeManageExit.X - 10 : LogicalWidth - 16;
                        int capW = Math.Max(0, capEnd - 32);
                        if (capW > 40)
                        {
                            Diamond(22, limit + 20, 3, Gold);
                            Text(manageLeft, new(32, limit + 6, capW, 28), 14, Gold, false, true);
                        }
                    }
                    if (routeManageExit.W > 0)
                    {
                        string exitText = UiText.Get("退出");
                        if (usingPad)
                        {
                            bool bDown = padPressedButton == GamepadButtons.B;
                            Keycap("B", routeManageExit.X + 4, routeManageExit.Y + (routeManageExit.H - 18) / 2, 18, pressedVisual: bDown);
                            Text(exitText, new(routeManageExit.X + 28, routeManageExit.Y, Math.Max(8, routeManageExit.W - 28), routeManageExit.H), 13, bDown ? Gold : InkSecondary);
                        }
                        else
                        {
                            bool exitHot = hover == HitRouteManageExit;
                            bool exitDown = pressed != null && pressedIndex == HitRouteManageExit;
                            if (exitHot || exitDown)
                                Box(routeManageExit, exitDown ? BgFooter : BgHover, 4, HairlineStrong, 1f);
                            EscCap(routeManageExit.X + 6, routeManageExit.Y + (routeManageExit.H - 20) / 2);
                            Text(exitText, new(routeManageExit.X + 44, routeManageExit.Y, Math.Max(8, routeManageExit.W - 48), routeManageExit.H), 13, exitHot || exitDown ? InkPrimary : InkSecondary);
                        }
                    }
                    return;
                }
                if (usingPad && footerHeight <= 50)
                {
                    // 路线浏览态手柄底栏：临时提示就地占据左侧状态槽（3.2s 自动恢复），常态仅保留干净键位提示。
                    int rightBound = LogicalWidth - 16;
                    for (int fi = routesFooterStart; fi < slots.Length; fi++)
                        if (slots[fi].W > 0 && slots[fi].X < rightBound) rightBound = slots[fi].X;
                    if (notice.Length > 0 && rightBound - 32 > 60)
                    {
                        Diamond(22, limit + footerHeight / 2, 3, Gold);
                        Text(notice, new(32, limit, rightBound - 40, footerHeight), 13, Gold);
                        return;
                    }
                    var cur = entries.ElementAtOrDefault(selected);
                    int cy = limit + (footerHeight - 18) / 2;
                    if (cur is not null && cur.Key.StartsWith("switch:", StringComparison.Ordinal))
                    {
                        if (cur.Enabled)
                        {
                            Keycap("A", 16, cy, 18);
                            Text(UiText.Get("指引"), new(40, limit, 44, footerHeight), 14, InkPrimary);
                            Keycap("X", 92, cy, 18);
                            Text(UiText.Get("管理路线"), new(116, limit, 72, footerHeight), 14, Gold);
                        }
                        else
                        {
                            Keycap("X", 16, cy, 18);
                            Text(UiText.Get("管理 / 删除"), new(40, limit, 148, footerHeight), 14, Gold);
                        }
                    }
                    else
                    {
                        string verb = cur?.Key switch
                        {
                            string k when k.StartsWith("collection:", StringComparison.Ordinal) => UiText.Get("切换合集"),
                            "autoRotate" => UiText.Get("切换开关"),
                            "list" => UiText.Get("刷新列表"),
                            _ => UiText.Get("确认执行")
                        };
                        Keycap("A", 16, cy, 18);
                        Text(verb, new(40, limit, 148, footerHeight), 14, InkPrimary);
                    }
                }
                else if (usingPad && footerHeight > 50)
                {
                    // 极窄双行折行手柄底栏：优先显示临时提示，否则保留紧凑「X 管理路线」提示。
                    int handIdx = IndexOf("page:hand");
                    int handX = handIdx >= 0 && handIdx < slots.Length && slots[handIdx].W > 0 ? slots[handIdx].X : LogicalWidth;
                    if (handX > 16 + 88)
                    {
                        if (notice.Length > 0)
                        {
                            Diamond(22, limit + 46 + 15, 3, Gold);
                            Text(notice, new(32, limit + 46, handX - 40, 30), 13, Gold);
                        }
                        else
                        {
                            int r2Cy = limit + 46 + (30 - 18) / 2;
                            Keycap("X", 16, r2Cy, 18);
                            Text(UiText.Get("管理路线"), new(40, limit + 46, handX - 48, 30), 13, Gold);
                        }
                    }
                }
                else if (!usingPad)
                {
                    // 键鼠浏览底栏：无模糊的旧删除/修改按钮，左侧状态槽在有临时提示时显示 3.2 秒香槟金提示，常态显示简洁操作引导。
                    int handX = LogicalWidth - 16;
                    if (footerHeight <= 50)
                    {
                        int leftEnd = 16;
                        for (int fi = routesFooterStart; fi < slots.Length; fi++)
                        {
                            if (slots[fi].W <= 0) continue;
                            if (entries[fi].Key == "page:hand") handX = slots[fi].X;
                            else if (slots[fi].End > leftEnd) leftEnd = slots[fi].End;
                        }
                        int nx = leftEnd == 16 ? 16 : leftEnd + 16;
                        if (handX - nx >= 100)
                        {
                            if (notice.Length > 0)
                            {
                                Diamond(nx + 4, limit + footerHeight / 2, 3, Gold);
                                Text(notice, new(nx + 14, limit, handX - nx - 22, footerHeight), 13, Gold);
                            }
                            else
                            {
                                Text(UiText.Get("点击卡片开始指引 · 点「⋯」或右键管理路线"),
                                    new(nx, limit, handX - nx - 12, footerHeight), 13, InkMuted);
                            }
                        }
                    }
                    else if (notice.Length > 0)
                    {
                        int row2End = 16;
                        for (int fi = routesFooterStart; fi < slots.Length; fi++)
                        {
                            if (slots[fi].W <= 0) continue;
                            if (entries[fi].Key == "page:hand") handX = slots[fi].X;
                            else if (slots[fi].Y >= limit + 40 && slots[fi].End > row2End) row2End = slots[fi].End;
                        }
                        if (handX - row2End >= 88)
                        {
                            int nx = row2End == 16 ? 16 : row2End + 12;
                            Diamond(nx + 4, limit + 46 + 15, 3, Gold);
                            Text(notice, new(nx + 14, limit + 46, handX - nx - 20, 30), 13, Gold);
                        }
                    }
                }
                return;
            }
            bool inFilterMenu = Page == "filter" && groupPage.Length > 0;
            int hintRight = LogicalWidth - 16;
            if (usingPad)
            {
                bool bDown = padPressedButton == GamepadButtons.B;
                bool aDown = padPressedButton == GamepadButtons.A;
                bool yDown = padPressedButton == GamepadButtons.Y;
                string bText = inFilterMenu ? filters.L("收起菜单", "Close menu")
                    : Page == "hand" ? UiText.Get("返回路线列表")
                    : UiText.Get("返回地图");
                int bW = Units(bText, 13) + 28;
                Keycap("B", hintRight - bW, limit + (footerHeight - 18) / 2, 18, pressedVisual: bDown);
                Text(bText, new(hintRight - bW + 24, limit, bW - 24, footerHeight), 13, bDown ? Gold : InkSecondary);
                hintRight -= bW + 14;

                if (Page is "route" or "nav" or "filter")
                {
                    string curKey = entries.ElementAtOrDefault(selected)?.Key ?? "";
                    string aText = inFilterMenu ? filters.L("确认分类", "Select")
                        : Page == "filter" ? filters.L("切换显示", "Toggle")
                        : Page == "route" ? curKey switch
                        {
                            "tool:pan" => UiText.Get("拖动地图"),
                            "addVisible" => UiText.Get("加入视野"),
                            "generate" => UiText.Get("生成预览"),
                            "activate" => UiText.Get("开始指引"),
                            "undo" => UiText.Get("撤销"),
                            "clear" => UiText.Get("长按 X 清空"),
                            "end" => UiText.Get("退出选点"),
                            "autoReplan" => UiText.Get("切换开关"),
                            _ => UiText.Get("进入选点")
                        }
                        : UiText.Get("确认");
                    int aW = Units(aText, 13) + 28;
                    Keycap("A", hintRight - aW, limit + (footerHeight - 18) / 2, 18, pressedVisual: aDown);
                    Text(aText, new(hintRight - aW + 24, limit, aW - 24, footerHeight), 13, aDown ? Gold : InkSecondary);
                    hintRight -= aW + 14;
                }
                if (Page == "filter" && !inFilterMenu)
                {
                    string yText = entries.Any(e => e.Key == "enemy") ? filters.L("声骸筛选", "Echoes") : filters.L("切换分类", "Category");
                    int yW = Units(yText, 13) + 28;
                    if (hintRight - yW > 220)
                    {
                        Keycap("Y", hintRight - yW, limit + (footerHeight - 18) / 2, 18, pressedVisual: yDown);
                        Text(yText, new(hintRight - yW + 24, limit, yW - 24, footerHeight), 13, yDown ? Gold : InkSecondary);
                        hintRight -= yW + 14;
                    }
                }
            }
            else
            {
                string escText = inFilterMenu ? filters.L("收起菜单", "Close menu")
                    : Page == "hand" ? UiText.Get("返回列表")
                    : UiText.Get("返回地图");
                int ew = Units(escText, 13) + 40;
                EscCap(hintRight - ew, limit + (footerHeight - 20) / 2);
                Text(escText, new(hintRight - ew + 38, limit, ew - 38, footerHeight), 13, InkSecondary);
                hintRight -= ew + 14;
            }

            // 底栏左侧文案（错误提示优先以香槟金醒目提示，统一 L4 13px）
            int leftStart = 16;
            if (Page == "route")
            {
                int endIdx = IndexOf("end");
                if (endIdx >= 0 && slots[endIdx].W > 0) leftStart = slots[endIdx].End + 16;
            }
            else if (Page == "nav")
            {
                int farmIdx = IndexOf("farm");
                if (farmIdx >= 0 && slots[farmIdx].W > 0) leftStart = slots[farmIdx].End + 16;
            }
            else if (Page == "hand")
            {
                if (usingPad && state.HandCanUndo)
                {
                    Keycap("X", 16, limit + (footerHeight - 18) / 2, 18);
                    Text(UiText.Get("撤销最近编辑"), new(40, limit, 102, footerHeight), 14, InkPrimary);
                    RectLogical(new(146, limit + 13, 1, 16), HairlineStrong);
                    leftStart = 158;
                }
            }

            string gapFillFooter = "";
            if (Page == "filter" && state.GapFillModeEnabled)
            {
                string gfStatus = !state.GapFillCatalogAvailable
                    ? UiText.Get("查漏补缺名录不可用，普通点位已隐藏。关闭此模式可恢复显示。")
                    : state.GapFillVisibleCount == 0
                        ? UiText.Get("当前筛选下没有已收录的查漏补缺点位。")
                        : UiText.Format($"查漏补缺 {state.GapFillVisibleCount} 个。");
                gapFillFooter = gfStatus + UiText.Get("  查漏补缺点位取自 B 站 UP 主又肝又氪ya，欢迎大家关注催更。");
            }
            bool filterAlert = Page == "filter" && loaded is not null && (filters.HasSaveError || filters.IsSyncBlocked);
            bool filterLoanNotice = Page == "filter" && loan.Length > 0;
            bool footerAccent = notice.Length > 0 || filterAlert ||
                (Page == "filter" && state.GapFillModeEnabled && (!state.GapFillCatalogAvailable || state.GapFillVisibleCount == 0)) ||
                (filterLoanNotice && gapFillFooter.Length == 0);

            string msg = notice.Length > 0 ? notice
                : filterAlert ? filters.Message
                : gapFillFooter.Length > 0 ? gapFillFooter
                : filterLoanNotice ? loan
                : Page == "nav" && state.CurrentTarget is { } tgt ? UiText.Format($"当前目标：{tgt.DisplayName}")
                : Page == "filter" && groupPage.Length > 0 ? filters.L("选择分类后回车确认，B 收起菜单", "Select category")
                : Page == "filter" && usingPad ? FilterHint
                : Page == "route" && !GameToolPages.IsDefaultMessage(state.Message) ? state.Message
                : GameToolPages.Hint(Page);

            if (msg.Length > 0 && hintRight - leftStart > 80)
                Text(msg, new(leftStart, limit, hintRight - leftStart, footerHeight), 13, footerAccent ? Gold : InkMuted);
        }

        void PaintEditBox(Slot r, bool focus)
        {
            if (Page == "hand")
            {
                Box(r, BgInput, 3, focus || GetFocus() == edit ? Gold : Hairline, 1f);
                RectLogical(new(r.X + 1, r.Bottom - 2, r.W - 2, 2), focus || GetFocus() == edit ? Gold : HairlineStrong);
                if (!IsWindowVisible(edit))
                    Text(string.IsNullOrWhiteSpace(HandRouteName) ? UiText.Get("输入手绘路线名称…") : HandRouteName,
                        new(r.X + 10, r.Y, r.W - 20, r.H), 14, string.IsNullOrWhiteSpace(HandRouteName) ? InkMuted : InkPrimary);
            }
            else
            {
                Box(r, BgInput, 4, focus || GetFocus() == edit ? Gold : HairlineStrong, 1f);
                Glyph("search", r.X + 8, r.Y + (r.H - 14) / 2, 14, InkMuted);
                // 动画/快照期间隐藏子 EDIT 时直接绘制真实搜索词，绝不退回占位文案。
                if (!IsWindowVisible(edit))
                    Text(query.Length > 0 ? query : SearchHint, new(r.X + 30, r.Y, r.W - 38, r.H), 14,
                        query.Length > 0 ? InkPrimary : InkMuted);
            }
        }

        void PaintEnemyFooter(Slot r, ToolEntry e, bool focus, bool showOutline, bool hot, bool down)
        {
            bool reset = e.Key == "resetEnemy";
            bool holding = reset && enemyFeedback.Phase == EnemyPadPhase.HoldingReset;
            bool done = reset && enemyFeedback.Phase == EnemyPadPhase.ResetDone;
            bool applying = !reset && enemyFeedback.Phase == EnemyPadPhase.PressingApply;
            if (reset)
            {
                uint bg = done ? SuccessBg : down ? BgFooter : holding || hot ? BgHover : BgRaised;
                uint border = done ? SuccessInk : holding ? Gold : showOutline ? IvoryPlate : hot ? ShoulderBorder : HairlineStrong;
                Box(r, bg, 4, border, showOutline ? 2f : 1f);
                string label = done ? filters.L("✓ 已重置", "✓ Reset") : e.Label;
                if (usingPad && !done)
                {
                    int span = Units(label, 15) + 26;
                    int sx = r.X + Math.Max(10, (r.W - span) / 2);
                    Keycap("X", sx, r.Y + (r.H - 18) / 2, 18);
                    Text(label, new(sx + 24, r.Y, r.End - sx - 28, r.H), 15, InkPrimary, false, true);
                }
                else
                {
                    Text(label, r, 15, done ? SuccessInk : InkPrimary, true, true);
                }
                if (holding)
                {
                    var track = new Slot(r.X + 4, r.Bottom - 3, r.W - 8, 2);
                    RectLogical(track, HairlineStrong);
                    RectLogical(track with { W = Math.Max(2, (int)Math.Round(track.W * enemyFeedback.Progress)) }, Gold);
                }
                return;
            }

            // 应用筛选：香槟金唯一主推按钮（L2 15px）
            uint fill = down ? GoldPress : applying || hot ? GoldHighlight : Gold;
            Box(r, fill, 4, showOutline ? IvoryPlate : Gold, showOutline ? 2f : 1f);
            RectLogical(new(r.X + 2, r.Y + 1, r.W - 4, 1), GoldHighlight);
            if (usingPad)
            {
                int span = Units(e.Label, 15) + 26;
                int sx = r.X + Math.Max(10, (r.W - span) / 2);
                Keycap("Y", sx, r.Y + (r.H - 18) / 2, 18, inverted: true);
                Text(e.Label, new(sx + 24, r.Y, r.End - sx - 28, r.H), 15, IvoryInk, false, true);
            }
            else
            {
                Text(e.Label, r, 15, IvoryInk, true, true);
            }
        }

        void PaintMenuRowContent(int idx, Slot mr, bool inverted)
        {
            var me = entries[idx];
            uint ink = !me.Enabled ? DisabledInk : inverted ? IvoryInk : me.Active ? Gold : InkPrimary;
            int lx = mr.X + 10;
            if (me.Icon is { Length: > 0 } ip && Icon(dc, ip, S(mr.X + 8), Sy(mr.Y + (mr.H - 20) / 2), 20))
                lx += 24;
            // 统一分类/预设菜单行底图与象牙白裁剪层字重（Semibold 600 仅反色不变形）。
            Text(me.Label, new(lx, mr.Y, mr.End - lx - 8, mr.H), 14, ink, false, true);
        }

        void PaintButton(int i, Slot r)
        {
            var e = entries[i];
            // 仅在手柄或键盘显式聚焦模式显示焦点态，彻底根除鼠标悬停反转（hover < 0 伪激活）。
            bool padFocusMode = ShowFocusVisual;
            bool focus = padFocusMode && selected == i;
            bool hot = hover == i && e.Enabled;
            bool padDown = usingPad && e.Enabled && padPressedButton != GamepadButtons.None &&
                ((focus && padPressedButton == GamepadButtons.A) ||
                 (prompt != null && e.Key == "cancel" && padPressedButton == GamepadButtons.B) ||
                 (padPressedButton == GamepadButtons.X &&
                    ((Page == "route" && e.Key is "undo" or "clear") ||
                     (Page == "nav" && e.Key == "farm") ||
                     (Page == "hand" && e.Key == "handUndo") ||
                     (Filtering && !EditingEnemy && e.Key == "selected") ||
                     (EditingEnemy && e.Key == "resetEnemy"))) ||
                 (padPressedButton == GamepadButtons.Y &&
                    ((Page == "route" && ((state.Preview is not null && e.Key == "activate") || (state.Preview is null && e.Key == "generate"))) ||
                     (Page == "nav" && e.Key == "replan") ||
                     (Page == "routes" && !routeManageActive && e.Key == "page:hand") ||
                     (Page == "hand" && e.Key == "handCommit") ||
                     (EditingEnemy && e.Key == "applyEnemy"))));
            bool down = (pressed != null && pressedIndex == i && e.Enabled) || padDown;
            bool liveFocusAnim = padFocusMode && forWindow && focusSliding;
            bool showStaticOutline = focus && !(liveFocusAnim && focusAnimMode == FocusAnimMode.BorderSlide);
            double CrossT()
            {
                if (!e.Enabled && !IsFocusableRouteCard(i)) return 0;
                if (liveFocusAnim && focusAnimMode == FocusAnimMode.Crossfade)
                    return focus ? focusEase : i == focusPrevIndex ? 1.0 - focusEase : 0.0;
                return focus ? 1.0 : 0.0;
            }
            double ModalT()
            {
                if (!padFocusMode || !e.Enabled) return 0.0;
                int rel = i - modalFocusBase;
                if (liveFocusAnim && focusVisualKind == FocusVisualKind.ModalButton && rel >= 0 && rel < modalFocusCur.Length)
                    return modalFocusCur[rel];
                return focus ? 1.0 : 0.0;
            }

            if (e.Key is "resetEnemy" or "applyEnemy") { PaintEnemyFooter(r, e, focus, showStaticOutline, hot, down); return; }
            if (e.Key == "search") { PaintEditBox(r, focus); return; }
            if (e.Key == "clear-search")
            {
                if (showStaticOutline || hot || down)
                    Box(r, down ? BgFooter : BgHover, 4, showStaticOutline ? IvoryPlate : Gold, showStaticOutline ? 1.5f : 1f);
                Text("×", r, 16, focus || hot ? Gold : InkSecondary, true);
                return;
            }

            // 顶栏「实时规划」勾选开关（L3 14px）
            if (e.Key == "autoReplan")
            {
                if (showStaticOutline || hot || down)
                    Box(r, down ? BgFooter : BgHover, 4, showStaticOutline ? IvoryPlate : HairlineStrong, showStaticOutline ? 1.5f : 1f);
                Checkbox(r.X + 6, r.Y + (r.H - 16) / 2, e.Active);
                Text(e.Label, new(r.X + 28, r.Y, r.W - 30, r.H), 14, e.Active ? InkPrimary : InkSecondary);
                return;
            }

            // 选点工具大槽（6 工具轨）、当前导航 4 大槽、手绘中区大槽（L2 15px）
            void PaintRailTileContent(int idx, Slot tr, bool inverted, bool isDown)
            {
                var te = entries[idx];
                string glyphKey = te.Key switch
                {
                    "pause" => "nav:pause",
                    "resume" => "nav:play",
                    "guide" => "nav:guide",
                    "skip" => "nav:skip",
                    "undoSkip" => "nav:undoSkip",
                    "handUndo" => "cmd:undo",
                    "handStart:collectible" => "tool:point",
                    "handStart" or "handStart:daily" or "handFinish" => "pen",
                    _ => te.Key
                };
                uint iconCol = !te.Enabled ? DisabledInk
                    : inverted ? IvoryInk
                    : te.Key is "tool:pan" or "tool:start" or "guide" or "handStart" or "handFinish" ? Gold : 0xCFD3DCu;
                uint textCol = !te.Enabled ? DisabledInk : inverted ? IvoryInk : InkPrimary;
                int iconSize = tr.H >= 70 ? 22 : 18;
                int iconY = tr.Y + (te.Detail.Length > 0 ? 11 : (tr.H >= 70 ? 14 : 10)) + (isDown ? 1 : 0);
                Glyph(glyphKey, tr.X + (tr.W - iconSize) / 2, iconY, iconSize, iconCol);
                // 统一底图与裁剪象牙白层的字重（均为 Semibold 600），仅反色不变形，彻底消灭滑移期文字接缝。
                Text(te.Label, new(tr.X + 4, iconY + iconSize + 7, tr.W - 8, 24), tr.H >= 70 ? 15 : 14, textCol, true, true);
                if (te.Detail.Length > 0 && tr.H >= 70)
                    Text(te.Detail, new(tr.X + 4, iconY + iconSize + 30, tr.W - 8, 18), 13, inverted ? IvorySub : InkMuted, true);
            }

            if (IsRailTileKey(e))
            {
                bool liveSolidSlide = liveFocusAnim && focusAnimMode == FocusAnimMode.SolidSlide && focusVisualKind == FocusVisualKind.SolidRail;
                if (focus && e.Enabled && !liveSolidSlide)
                {
                    Box(r, IvoryPlate, 4);
                }
                else if (hot || down)
                {
                    Box(r, down ? BgFooter : BgHover, 4, HairlineStrong, 1f);
                }
                if (r.X > 24 && (!focus || liveSolidSlide) && !hot)
                    RectLogical(new(r.X - 4, r.Y + 18, 1, Math.Max(12, r.H - 36)), 0x262A34);

                PaintRailTileContent(i, r, inverted: focus && e.Enabled && !liveSolidSlide, isDown: down);
                return;
            }

            // 分类/预设下拉菜单行（排除声骸编辑二级页）：复用双层裁剪象牙白滑块 + 激活项悬停提亮。
            if (Filtering && !EditingEnemy && groupPage.Length > 0 && i >= gridStart)
            {
                bool liveMenuSlide = liveFocusAnim && focusAnimMode == FocusAnimMode.SolidSlide && focusVisualKind == FocusVisualKind.SolidMenuRow;
                bool staticSolid = focus && e.Enabled && !liveMenuSlide;
                uint bg = !e.Enabled ? BgInput
                    : staticSolid ? IvoryPlate
                    : down ? BgFooter
                    : e.Active ? (hot ? BgWarmHover : BgWarmWash)
                    : hot ? BgHover : BgRaised;
                uint border = !e.Enabled ? Hairline
                    : staticSolid ? IvoryPlate
                    : e.Active ? (hot ? Gold : BorderWarmWash)
                    : (hot ? ShoulderBorder : HairlineStrong);
                Box(r, bg, 4, border, 1f);
                PaintMenuRowContent(i, r, inverted: staticSolid);
                return;
            }

            // 统一模态按钮与路线管理锁定底栏按钮（140ms 双向对称过渡、警示绯红聚焦/悬停、手柄内嵌 A 键帽、零悬停反转）
            if (prompt != null || returnFailed || IsRouteManageButton(i))
            {
                bool isManageBar = prompt == null && !returnFailed;
                bool isDanger = (prompt != null && destructivePrompt && e.Key == "yes") ||
                    (isManageBar && e.Key == "deleteFocused");
                bool isGold = !isDanger && (e.Primary || (isManageBar && e.Key == "resetDaily"));
                double mt = ModalT();
                int fontSz = isManageBar ? 14 : 15;

                uint bg, border, ink;
                float bw = 1f;
                bool darkCap = false;
                if (!e.Enabled)
                {
                    bg = BgInput; border = Hairline; ink = DisabledInk;
                }
                else if (isDanger)
                {
                    uint restBg = down ? DangerPressFill : hot ? DangerHover : DangerBg;
                    uint restBorder = down ? DangerBorder : hot ? DangerHoverBorder : DangerBorder;
                    uint restInk = hot || down ? 0xFFF2F0u : DangerInk;
                    bg = down ? DangerPressFill : mt > 0.01 ? LerpRgb(restBg, DangerFocusFill, mt) : restBg;
                    border = mt > 0.01 ? LerpRgb(restBorder, DangerFocusBorder, mt) : restBorder;
                    ink = mt > 0.01 ? LerpRgb(restInk, 0xFFFFFFu, mt) : restInk;
                    bw = mt >= 0.45 ? 1.5f : 1f;
                    darkCap = false;
                }
                else if (isGold)
                {
                    uint restBg = down ? GoldPress : hot ? GoldHighlight : Gold;
                    uint restBorder = hot ? GoldHighlight : Gold;
                    bg = down ? GoldPress : mt > 0.01 ? LerpRgb(restBg, GoldHighlight, mt) : restBg;
                    border = mt > 0.01 ? LerpRgb(restBorder, IvoryPlate, mt) : restBorder;
                    ink = IvoryInk;
                    bw = mt >= 0.45 ? 2f : 1f;
                    darkCap = true;
                }
                else
                {
                    uint restBg = down ? BgFooter : hot ? 0x262B36u : BgRaised;
                    uint restBorder = down ? HairlineStrong : hot ? 0x6E7484u : HairlineStrong;
                    uint restInk = hot ? 0xFFFFFFu : InkPrimary;
                    bg = down ? BgFooter : mt > 0.01 ? LerpRgb(restBg, IvoryPlate, mt) : restBg;
                    border = mt > 0.01 ? LerpRgb(restBorder, IvoryPlate, mt) : restBorder;
                    if (down || mt <= 0.01)
                    {
                        ink = down ? InkPrimary : restInk;
                        darkCap = false;
                    }
                    else if (mt >= 0.99)
                    {
                        ink = IvoryInk;
                        darkCap = true;
                    }
                    else
                    {
                        // 140ms 过渡中段按 WCAG 相对亮度精确中点（L >= 0.1791）切分纯白/纯黑字色，
                        // 实际生产色板 #181B21/#262B36 → #EEECE4 全程对比度严格 >= 4.59:1（P2-C）。
                        bool highLum = RelativeLuminance(bg) >= 0.1791;
                        ink = highLum ? 0x000000u : 0xFFFFFFu;
                        darkCap = highLum;
                    }
                    bw = 1f;
                }

                Box(r, bg, 4, border, bw);
                if (isGold && e.Enabled) RectLogical(new(r.X + 2, r.Y + 1, r.W - 4, 1), GoldHighlight);

                // 内嵌键帽：
                // 1) 当前逻辑焦点按钮内嵌 [A]（32px 管理底栏 16px，38px 独立弹窗 18px）；
                // 2) 独立确认弹窗中焦点移离安全取消按钮时，在 cancel 按钮内嵌 [B] 提示“随时按 B 执行此安全取消”；
                // 两者共用同一 GDI 真实字宽守门逻辑（>= 7px 居中零横移，极端窄屏自动左对齐 + 8px）。
                bool showEmbeddedA = usingPad && e.Enabled && focus;
                bool showEmbeddedB = !showEmbeddedA && usingPad && !isManageBar && prompt != null && e.Enabled && e.Key == "cancel";
                if (showEmbeddedA || showEmbeddedB)
                {
                    int capSize = isManageBar ? 16 : 18;
                    int capX = r.X + 10;
                    int capY = r.Y + (r.H - capSize) / 2;
                    string capBtn = showEmbeddedA ? "A" : "B";
                    bool capDown = showEmbeddedA ? padDown : (padPressedButton == GamepadButtons.B);
                    Keycap(capBtn, capX, capY, capSize, inverted: showEmbeddedA && darkCap, pressedVisual: capDown);
                    int textWpx = MeasureTextPx(e.Label, fontSz, bold: true);
                    int centeredLeftPx = S(r.X) + (S(r.W) - textWpx) / 2;
                    int capRightPx = S(capX + capSize);
                    if (centeredLeftPx - capRightPx >= S(7))
                    {
                        Text(e.Label, r, fontSz, ink, true, true);
                    }
                    else
                    {
                        int fallbackX = capX + capSize + 8;
                        Text(e.Label, new(fallbackX, r.Y, Math.Max(8, r.End - fallbackX - 6), r.H), fontSz, ink, false, true);
                    }
                }
                else
                {
                    Text(e.Label, r, fontSz, ink, true, true);
                }
                return;
            }

            // 沉降底座轻量化指令（L3 14px，支持清晰按下态与禁用态沉暗键帽）
            if (IsFooterActionKey(e))
            {
                if (showStaticOutline || hot || down)
                    Box(r, down ? BgFooter : BgHover, 4, showStaticOutline ? IvoryPlate : HairlineStrong, showStaticOutline ? 1.5f : 1f);
                if (e.Key == "end" || e.Key == "editFocused")
                    RectLogical(new(r.X - 7, r.Y + 7, 1, 16), HairlineStrong);

                uint col = !e.Enabled ? DisabledInk
                    : e.Destructive ? (hot || focus ? 0xFFF2F0u : DangerInk)
                    : e.Active ? Gold
                    : focus || hot || down ? InkPrimary : InkSecondary;

                int x = r.X + 4;
                if (usingPad && e.Key is "undo" or "clear" or "farm")
                {
                    double ring = e.Key == "clear" && e.Enabled ? clearHoldProgress : -1;
                    Keycap("X", x, r.Y + (r.H - 18) / 2, 18, false, ring, disabled: !e.Enabled, pressedVisual: padDown);
                    x += 24;
                }
                else if (!usingPad && e.Key is "undo" or "clear" or "end")
                {
                    string gk = e.Key == "undo" ? "cmd:undo" : e.Key == "clear" ? "cmd:clear" : "cmd:exit";
                    Glyph(gk, x, r.Y + (r.H - 14) / 2, 14, col);
                    x += 19;
                }
                string label = e.Key == "clear" && !usingPad ? UiText.Get("清空") : e.Label;
                Text(label, new(x, r.Y, r.End - x - 2, r.H), 14, col, false, focus || e.Active);
                return;
            }

            // 路线列表右下角「新建手绘路线」暖金描边入口（L3 14px，柔和渐变无双框）
            if (Page == "routes" && e.Key == "page:hand")
            {
                double crossT = CrossT();
                bool darkInk = !down && crossT >= 0.48;
                uint baseBg = down ? BgFooter : hot ? BgWarmHover : BgWarmWash;
                uint bg = down ? BgFooter : crossT > 0.01 ? LerpRgb(baseBg, IvoryPlate, crossT) : baseBg;
                uint border = crossT > 0.01 ? LerpRgb(Gold, IvoryPlate, crossT) : Gold;
                uint ink = darkInk ? IvoryInk : Gold;
                Box(r, bg, 4, border, 1f);
                int x = r.X + 10;
                if (usingPad)
                {
                    Keycap("Y", x, r.Y + (r.H - 18) / 2, 18, inverted: darkInk);
                    x += 24;
                }
                else
                {
                    Glyph("pen", x, r.Y + (r.H - 14) / 2, 14, ink);
                    x += 20;
                }
                Text(e.Label, new(x, r.Y, r.End - x - 6, r.H), 14, ink, false, true);
                return;
            }

            // 右侧主/次 CTA（主推 L2 15px / 次推 L3 14px）
            if (IsRightCtaKey(e))
            {
                bool isGold = e.Enabled && e.Primary;
                bool isDanger = e.Enabled && e.Destructive;
                double crossT = (!isGold && !isDanger) ? CrossT() : 0;
                bool darkInk = isGold || (!down && crossT >= 0.48);
                uint baseBg = !e.Enabled ? BgRaised : down ? BgFooter : hot ? BgHover : BgRaised;
                uint bg = !e.Enabled ? BgRaised
                    : isGold ? (down ? GoldPress : hot ? GoldHighlight : Gold)
                    : isDanger ? (down ? DangerPressFill : focus ? DangerFocusFill : hot ? DangerHover : DangerBg)
                    : crossT > 0.01 ? LerpRgb(baseBg, IvoryPlate, crossT) : baseBg;
                uint border = !e.Enabled ? Hairline
                    : isGold ? (showStaticOutline ? IvoryPlate : Gold)
                    : isDanger ? (showStaticOutline ? DangerFocusBorder : hot ? DangerHoverBorder : DangerBorder)
                    : crossT > 0.01 ? LerpRgb(HairlineStrong, IvoryPlate, crossT) : HairlineStrong;
                uint ink = !e.Enabled ? DisabledInk
                    : isGold ? IvoryInk
                    : isDanger ? (focus || hot ? 0xFFFFFFu : DangerInk)
                    : darkInk ? IvoryInk : InkPrimary;
                float bw = (isGold || isDanger) && showStaticOutline ? 2f : 1f;

                Box(r, bg, 4, border, bw);
                if (isGold) RectLogical(new(r.X + 2, r.Y + 1, r.W - 4, 1), GoldHighlight);

                bool showY = usingPad && e.Enabled && ((isGold && e.Key != "saveCurrent") || e.Key == "replan");
                int fontSz = r.H >= 36 ? 15 : 14;
                if (showY)
                {
                    int span = Units(e.Label, fontSz) + 26;
                    int sx = r.X + Math.Max(10, (r.W - span) / 2);
                    Keycap("Y", sx, r.Y + (r.H - 18) / 2, 18, inverted: darkInk);
                    Text(e.Label, new(sx + 24, r.Y, r.End - sx - 26, r.H), fontSz, ink, false, true);
                }
                else
                {
                    Text(e.Label, r, fontSz, ink, true, true);
                }
                return;
            }

            // 声骸筛选完成后「✓ 已应用」临时反馈
            if (e.Key == "enemy" && enemyFeedback.Phase == EnemyPadPhase.Applied)
            {
                Box(r, SuccessBg, 4, showStaticOutline ? IvoryPlate : SuccessInk, showStaticOutline ? 2f : 1f);
                Text(filters.L("✓ 已应用", "✓ Applied"), r, 14, SuccessInk, true, true);
                return;
            }

            // 点位筛选卡片（L2 15px 名称 + L4 13px 状态 + 裸绘图标 + 清晰按下态 + 滑移象牙白聚焦外框）
            if (e.Key.StartsWith("item:", StringComparison.Ordinal))
            {
                uint bg = down ? BgFooter
                    : e.Active ? (hot ? BgWarmHover : BgWarmWash) : (hot ? BgHover : BgRaised);
                uint border = showStaticOutline ? IvoryPlate : e.Active ? BorderWarmWash : (hot ? ShoulderBorder : Hairline);
                Box(r, bg, 4, border, showStaticOutline ? 2f : 1f);
                if (e.Active && !showStaticOutline)
                    RectLogical(new(r.X + 1, r.Y + 8, 2, r.H - 16), Gold);
                Checkbox(r.X + 12, r.Y + (r.H - 16) / 2, e.Active);
                if (e.Icon is { Length: > 0 } iconPath)
                    Icon(dc, iconPath, S(r.X + 38), Sy(r.Y + (r.H - 34) / 2), 34);
                int textX = r.X + 82;
                int textW = r.End - textX - 10;
                Text(e.Label, new(textX, r.Y + 15, textW, 24), 15, e.Active || focus ? InkPrimary : InkSecondary, false, e.Active || focus);
                string sub = e.Active ? filters.L("地图已显示", "Visible on map") : filters.L("已隐藏", "Hidden");
                Text(sub, new(textX, r.Y + 43, textW, 20), 13, e.Active ? Gold : InkMuted);
                return;
            }

            // 声骸/敌人多维条件卡片（修复提前截断 bug 后正常启用；聚焦态仍清晰保留 ✓ 与左侧标条区分选中态）
            if (e.Key.StartsWith("facet:", StringComparison.Ordinal))
            {
                double crossT = CrossT();
                bool darkInk = !down && crossT >= 0.48;
                uint baseBg = down ? BgFooter : e.Active ? (hot ? BgWarmHover : BgWarmWash) : (hot ? BgHover : BgRaised);
                uint baseBorder = e.Active ? BorderWarmWash : (hot ? ShoulderBorder : Hairline);
                uint bg = down ? BgFooter : crossT > 0.01 ? LerpRgb(baseBg, IvoryPlate, crossT) : baseBg;
                uint border = crossT > 0.01 ? LerpRgb(baseBorder, IvoryPlate, crossT) : baseBorder;
                uint ink = darkInk ? IvoryInk : (e.Active ? Gold : 0xD0D4DCu);
                uint checkCol = darkInk ? IvoryInk : Gold;
                Box(r, bg, 4, border, 1f);
                if (e.Active)
                    RectLogical(new(r.X + 1, r.Y + 6, darkInk ? 3 : 2, r.H - 12), darkInk ? IvoryInk : Gold);
                int lx = r.X + 10;
                if (e.Icon is { Length: > 0 } path && Icon(dc, path, S(lx), Sy(r.Y + (r.H - 26) / 2), 26))
                    lx += 34;
                int checkSpace = e.Active ? 22 : 8;
                Text(e.Label, new(lx, r.Y, r.End - lx - checkSpace, r.H), filters.English ? 14 : 15, ink, false, true);
                if (e.Active)
                    Text("✓", new(r.End - 22, r.Y, 16, r.H), 14, checkCol, true, true);
                return;
            }

            // 路线列表双列卡片（支持香槟金管理锁定边框、损坏卡聚焦管理、精确暂停/完成态标签、右上角「⋯」鼠标管理微钮与按下态）
            if (e.Key.StartsWith("switch:", StringComparison.Ordinal))
            {
                savedRoutesBySwitchKey.TryGetValue(e.Key, out var saved);
                string routeId = saved?.Id ?? e.Key[7..];
                bool isLocked = routeManageActive && routeId == managedRouteId;
                bool manageHot = hover == RouteCardManageHitBase + i;
                bool manageDown = pressed != null && pressedIndex == RouteCardManageHitBase + i;
                double crossT = isLocked ? 0.0 : CrossT();
                bool darkInk = !down && crossT >= 0.48 && e.Enabled;
                bool corruptFocus = !e.Enabled && !isLocked && focus;

                uint baseBg = !e.Enabled ? BgInput : down ? BgFooter : isLocked ? BgWarmWash : hot ? BgHover : BgRaised;
                uint baseBorder = isLocked ? Gold : corruptFocus ? IvoryPlate : e.Active ? BorderWarmWash : (hot ? ShoulderBorder : Hairline);
                uint bg = !e.Enabled ? BgInput : (down ? BgFooter : crossT > 0.01 ? LerpRgb(baseBg, IvoryPlate, crossT) : baseBg);
                uint border = isLocked ? Gold : corruptFocus ? IvoryPlate : (crossT > 0.01 ? LerpRgb(baseBorder, IvoryPlate, crossT) : baseBorder);
                float borderW = isLocked || corruptFocus ? 2f : 1f;
                Box(r, bg, 4, border, borderW);
                if (isLocked)
                    RectLogical(new(r.X + 2, r.Y + 10, 3, r.H - 20), Gold);
                else if (darkInk)
                    RectLogical(new(r.X + 2, r.Y + 10, 3, r.H - 20), IvoryInk);
                else if (e.Active)
                    RectLogical(new(r.X + 1, r.Y + 10, 2, r.H - 20), Gold);

                uint titleInk = !e.Enabled ? (corruptFocus ? InkSecondary : DisabledInk) : darkInk ? IvoryInk : InkPrimary;
                uint detailInk = darkInk ? IvorySub : InkSecondary;
                uint mutedInk = darkInk ? IvorySub : InkMuted;
                uint tagInk = isLocked ? Gold : darkInk ? IvoryInk : (e.Active ? Gold : InkMuted);

                // 右上角独立「⋯」管理微钮：键鼠可直接管理/删除任意路线（含损坏路线）而无需启动导航。
                var mRect = CardManageRect(r);
                uint mBg = manageDown ? BgFooter
                    : isLocked ? BgWarmHover
                    : manageHot ? BgWarmHover
                    : darkInk ? 0xDCD8CCu : BgMain;
                uint mBorder = isLocked || manageHot ? Gold : darkInk ? 0xB8B4A6u : HairlineStrong;
                uint mInk = isLocked || manageHot ? Gold : darkInk ? IvoryInk : InkSecondary;
                Box(mRect, mBg, 3, mBorder, 1f);
                Text("···", mRect, 13, mInk, true, true);

                string activeStatusTag = state.NavigationStatus switch
                {
                    "paused" => UiText.Get("已暂停"),
                    "finished" => UiText.Get("已完成"),
                    _ => UiText.Get("导航中")
                };
                string tag = isLocked ? UiText.Get("管理中")
                    : !e.Enabled ? UiText.Get("损坏")
                    : e.Active && state.Active?.Id == routeId ? activeStatusTag
                    : e.Active && state.CurrentRouteIsPreview ? UiText.Get("预览")
                    : saved?.HandDrawn == true ? UiText.Get("手绘") : "";
                int tagW = tag.Length > 0 ? Units(tag, 13) + 10 : 0;
                int tagRight = mRect.X - 6;
                if (tag.Length > 0)
                    Text(tag, new(tagRight - tagW, r.Y + 9, tagW, 20), 13, tagInk, false, e.Active || isLocked, false, true);

                int titleW = Math.Max(40, tagRight - tagW - (r.X + 14) - 4);
                Text(e.Label, new(r.X + 14, r.Y + 8, titleW, 24), 15, titleInk, false, true);
                Text(e.Detail, new(r.X + 14, r.Y + 34, r.W - 28, 20), 13, detailInk);

                int ix = r.X + 14, iy = r.Y + 58;
                if (saved?.Kinds is { Length: > 0 } kinds)
                {
                    int maxIcons = Math.Max(1, (r.W - 28) / 26);
                    int shown = Math.Min(kinds.Length, maxIcons);
                    for (int k = 0; k < shown; k++)
                    {
                        var kind = kinds[k];
                        if (darkInk) Box(new(ix, iy, 22, 22), IconTrayDark, 3);
                        // 固定 18px 图标与固定偏移，避免切焦点时图标尺寸 20px↔18px 抖动。
                        if (kind.IconPath is { Length: > 0 } ip)
                            Icon(dc, ip, S(ix + 2), Sy(iy + 2), 18);
                        ix += 26;
                    }
                    if (kinds.Length > shown)
                        Text($"+{kinds.Length - shown}", new(ix, iy, 30, 22), 13, mutedInk);
                }
                else
                {
                    string freeDesc = saved?.HandDrawn == true
                        ? (saved.RouteCategory == "collectible" ? UiText.Get("自由点 · 收集物") : UiText.Get("自由点 · 每日刷新"))
                        : UiText.Get("无点位类型");
                    Text(freeDesc, new(ix, iy, r.W - 28, 22), 13, mutedInk);
                }
                return;
            }

            // 合集页签（接入 CrossT 平滑渐变 + 激活项悬停提亮 + 窄屏单合集 N/M 序号提示）
            if (e.Key.StartsWith("collection:", StringComparison.Ordinal))
            {
                double crossT = CrossT();
                bool darkInk = !down && crossT >= 0.48;
                uint baseBg = down ? BgFooter : e.Active ? (hot ? BgWarmHover : BgWarmWash) : hot ? BgHover : BgMain;
                uint? baseBorder = e.Active ? (hot ? Gold : BorderWarmWash) : hot ? HairlineStrong : null;
                uint bg = down ? BgFooter : crossT > 0.01 ? LerpRgb(baseBg, IvoryPlate, crossT) : baseBg;
                uint? border = crossT > 0.01 ? LerpRgb(baseBorder ?? Hairline, IvoryPlate, crossT) : baseBorder;
                uint ink = darkInk ? IvoryInk : e.Active ? Gold : InkSecondary;
                if (border.HasValue || e.Active || crossT > 0.01 || hot || down) Box(r, bg, 4, border, 1f);
                if (e.Active && singleCollectionOverflow && collectionCounterText.Length > 0)
                {
                    // 单合集极窄视图：右侧独立预留 N/M 序号槽位，仅对左侧长合集名执行省略，序号永不被截断（P2-D）。
                    int counterW = Math.Min(Math.Max(28, Units(collectionCounterText, 13) + 10), Math.Max(28, r.W / 2));
                    int nameW = Math.Max(8, r.W - counterW - 14);
                    Text(e.Label, new(r.X + 8, r.Y, nameW, r.H), 14, ink, false, true);
                    Text(collectionCounterText, new(r.End - counterW - 6, r.Y, counterW, r.H), 13, darkInk ? IvorySub : InkMuted, false, true, false, true);
                }
                else
                {
                    Text(e.Label, new(r.X + 6, r.Y, Math.Max(8, r.W - 12), r.H), 14, ink, true, e.Active || darkInk);
                }
                return;
            }
            if (e.Key is "autoRotate" or "selected" or "gapFill")
            {
                if (showStaticOutline || hot || down)
                    Box(r, down ? BgFooter : BgHover, 4, showStaticOutline ? IvoryPlate : HairlineStrong, showStaticOutline ? 1.5f : 1f);
                Checkbox(r.X + 4, r.Y + (r.H - 16) / 2, e.Active);
                string toggleLabel = e.Key == "autoRotate" && LogicalWidth < 580 ? UiText.Get("自动轮换") : e.Label;
                Text(toggleLabel, new(r.X + 26, r.Y, r.W - 28, r.H), 14, e.Active ? InkPrimary : InkSecondary);
                return;
            }
            if (e.Key == "list")
            {
                if (showStaticOutline || hot || down)
                    Box(r, down ? BgFooter : BgHover, 4, showStaticOutline ? IvoryPlate : HairlineStrong, showStaticOutline ? 1.5f : 1f);
                Glyph("refresh", r.X + 6, r.Y + (r.H - 14) / 2, 14, hot || focus || down ? InkPrimary : InkSecondary);
                Text(e.Label, new(r.X + 24, r.Y, r.W - 26, r.H), 14, hot || focus || down ? InkPrimary : InkSecondary);
                return;
            }

            // 下拉选择（分类/预设）+ 批量按钮 + 常规实心按钮（统一走 CrossT 渐变，按下态保持清晰可读）
            double defCrossT = CrossT();
            bool defDarkInk = !down && defCrossT >= 0.48 && e.Enabled;
            uint defBaseBg = !e.Enabled ? BgInput : down ? BgFooter : e.Active ? (hot ? BgWarmHover : BgWarmWash) : hot ? BgHover : BgRaised;
            uint defBaseBorder = !e.Enabled ? Hairline : e.Active ? (hot ? Gold : BorderWarmWash) : (hot ? ShoulderBorder : HairlineStrong);
            uint defBg = !e.Enabled ? BgInput : (down ? BgFooter : defCrossT > 0.01 ? LerpRgb(defBaseBg, IvoryPlate, defCrossT) : defBaseBg);
            uint defBorder = !e.Enabled ? Hairline : (defCrossT > 0.01 ? LerpRgb(defBaseBorder, IvoryPlate, defCrossT) : defBaseBorder);
            uint defInk = !e.Enabled ? DisabledInk : defDarkInk ? IvoryInk : e.Active ? Gold : InkPrimary;
            Box(r, defBg, 4, defBorder, 1f);
            if (e.Key is "categories" or "preset" || e.Key.StartsWith("group:", StringComparison.Ordinal))
            {
                int lx = r.X + 10;
                if (e.Icon is { Length: > 0 } ip && Icon(dc, ip, S(r.X + 8), Sy(r.Y + (r.H - 20) / 2), 20))
                    lx += 24;
                bool combo = e.Key is "categories" or "preset";
                Text(e.Label, new(lx, r.Y, r.End - lx - (combo ? 24 : 8), r.H), 14, defInk, false, true);
                if (combo) Text(groupPage == e.Key ? "⌃" : "⌄", new(r.End - 24, r.Y, 20, r.H), 14, defInk, true);
            }
            else
            {
                Text(e.Label, new(r.X + 6, r.Y, r.W - 12, r.H), 14, defInk, true, true);
            }
        }

        void BlitToTarget()
        {
            if (useCache)
            {
                FullPaintCount++;
                cacheDirty = false;
                cacheHeadPx = headerHeight > 0 ? Math.Min(S(headerHeight + 1), height) : 0;
                cacheFootPx = footerHeight > 0 ? Math.Min(S(footerHeight), Math.Max(0, height - cacheHeadPx)) : 0;
                cachedScrollPx = scrollPx;
                cachedBodyTopPx = clipTopPx;
                cachedBodyBottomPx = limitPx;
                scrollFastPathValid = !suppressBakedUnderline && !focusSliding && !tabSliding &&
                    (editor.W == 0 || editor.Pinned) && CanvasTool == "pan" && prompt == null && !returnFailed;
            }
            if (blitToTarget)
                BitBlt(target, 0, 0, width, height, dc, 0, 0, 0xcc0020);
        }

        try
        {
            // GDI+ 居中描边（最粗 2px*scale）配合 PixelOffsetModeHalf 会向槽位几何边界外溢约 scale + 1 像素；
            // 增量窄带与全量/增量候选筛选共用同一抗锯齿安全边距，杜绝任意 DPI 下 1px 回滚/进场漏绘描边。
            int strokePadPx = Math.Max(3, (int)Math.Ceiling(1.5 * scale) + 2);

            // 纯滚轮位移快速路径：在持久离屏画布内平移已有正文像素，仅重绘含抗锯齿安全边距的新露出窄带与滚动条。
            if (canRollingScroll)
            {
                int expTop, expBottom;
                bool shifted;
                if (deltaPx > 0)
                {
                    int overlapH = bodyH - deltaPx;
                    shifted = BitBlt(dc, bodyLeftPx, clipTopPx, bodyW, overlapH, dc, bodyLeftPx, clipTopPx + deltaPx, 0xcc0020);
                    expTop = clipTopPx + overlapH;
                    expBottom = limitPx;
                }
                else
                {
                    int shift = -deltaPx;
                    int overlapH = bodyH - shift;
                    shifted = BitBlt(dc, bodyLeftPx, clipTopPx + shift, bodyW, overlapH, dc, bodyLeftPx, clipTopPx, 0xcc0020);
                    expTop = clipTopPx;
                    expBottom = clipTopPx + shift;
                }

                int paintTop = Math.Max(clipTopPx, expTop - strokePadPx);
                int paintBottom = Math.Min(limitPx, expBottom + strokePadPx);
                if (shifted && IntersectClipRect(dc, bodyLeftPx, paintTop, bodyRightPx, paintBottom) != 0)
                {
                    FillRectPx(bodyLeftPx, paintTop, bodyW, paintBottom - paintTop, BgMain);
                    drawOffsetY = -scrollPx;
                    for (int i = 0; i < slots.Length; i++)
                    {
                        var r = slots[i];
                        if (r.W > 0 && !r.Pinned &&
                            S(r.Bottom) - scrollPx + strokePadPx > paintTop &&
                            S(r.Y) - scrollPx - strokePadPx < paintBottom)
                            PaintButton(i, r);
                    }
                    foreach (var c in captions)
                    {
                        var r = c.Area;
                        if (r.Pinned ||
                            S(r.Bottom) - scrollPx + strokePadPx <= paintTop ||
                            S(r.Y) - scrollPx - strokePadPx >= paintBottom) continue;
                        uint col = c.Accent ? Gold : c.Muted ? InkMuted : InkPrimary;
                        Text(c.Text, r, c.Size, col, false, c.Size >= 15 && !c.Muted, r.H > c.Size + 10);
                    }
                    drawOffsetY = 0;
                    SelectClipRgn(dc, 0);

                    // 单独刷新右侧滚动条滑道与滑块，不蹭伤最右 1px 外框。
                    FillRectPx(bodyRightPx, clipTopPx, Math.Max(0, scrollLaneRightPx - bodyRightPx), bodyH, BgMain);
                    PaintScrollbar();

                    cachedScrollPx = scrollPx;
                    cacheDirty = false;
                    RollingScrollPaintCount++;
                    BitBlt(target, bodyLeftPx, clipTopPx, Math.Max(0, scrollLaneRightPx - bodyLeftPx), bodyH, dc, bodyLeftPx, clipTopPx, 0xcc0020);
                    return;
                }
                // 内部平移或裁剪失败时立刻失效缓存并无缝降级为完整重绘，绝不继承损坏画布。
                SelectClipRgn(dc, 0);
                scrollFastPathValid = false;
                core.ReportGamepadDiagnostic("game-tools-scroll-blit-fallback");
            }

            // 持久化离屏画布全量重绘前先清空底色，避免 1px 外框与 4px 顶底圆角抗锯齿边缘跨帧反复叠加变粗发亮。
            FillRectPx(0, 0, width, height, 0x000000);

            if (CanvasTool != "pan" && prompt == null && !returnFailed)
            {
                PaintCanvasStrip();
                BlitToTarget();
                return;
            }

            // 主黑曜石画布 + 1px 细银外框
            Box(new(0, 0, LogicalWidth, LogicalHeight), BgMain, 4, BorderOuter, 1f);
            PaintHeader();
            PaintFooterChrome();

            // 选点/导航/手绘中区与右侧 CTA 之间的细竖分隔线
            if (bodyDividerX > 0)
                RectLogical(new(bodyDividerX, clipTop + 14, 1, Math.Max(10, limit - clipTop - 28)), HairlineStrong);
            // 固定顶部分隔线直接锚定正文物理上边界 clipTopPx 之上，确保 50%~99% 低缩放下绝不侵占正文第 0 行像素。
            if ((Page == "routes" || (Filtering && !EditingEnemy)) && clipTopPx > 0)
            {
                int dividerTopPx = Math.Max(0, Math.Min(S(clipTop - 1), clipTopPx - 1));
                FillRectPx(0, dividerTopPx, width, Math.Max(1, clipTopPx - dividerTopPx), Hairline);
            }

            void Layer(bool pinned)
            {
                drawOffsetY = pinned ? 0 : -scrollPx;
                if (!pinned) IntersectClipRect(dc, 0, clipTopPx, width, limitPx);
                for (int i = 0; i < slots.Length; i++)
                {
                    var r = slots[i];
                    if (r.W > 0 && r.Pinned == pinned &&
                        (pinned || S(r.Bottom) - scrollPx + strokePadPx > clipTopPx && S(r.Y) - scrollPx - strokePadPx < limitPx))
                        PaintButton(i, r);
                }
                // 工具轨与分类/预设下拉菜单共用双层裁剪象牙白滑块：仅在手柄/键盘焦点模式激活，滑块内反色深字重绘，零白底白字。
                bool allowFocusOverlay = ShowFocusVisual;
                if (allowFocusOverlay && forWindow && focusSliding && focusAnimMode == FocusAnimMode.SolidSlide && focusPinned == pinned && focusCurW > 1 && focusCurH > 1)
                {
                    int fx = (int)Math.Round(focusCurX * scale);
                    int fy = (int)Math.Round(focusCurY * scale);
                    int fw = Math.Max(2, (int)Math.Round(focusCurW * scale));
                    int fh = Math.Max(2, (int)Math.Round(focusCurH * scale));
                    DrawSmoothRoundBox(dc, fx, fy, fw, fh, Math.Clamp(S(4), 0, Math.Min(fw, fh) / 2), IvoryPlate, null, 0f);
                    IntersectClipRect(dc, fx, fy, fx + fw, fy + fh);
                    if (focusVisualKind == FocusVisualKind.SolidMenuRow && Filtering && !EditingEnemy && groupPage.Length > 0)
                    {
                        for (int i = gridStart; i < slots.Length; i++)
                        {
                            var mr = slots[i];
                            if (mr.W <= 0 || mr.Pinned != pinned) continue;
                            if (S(mr.End) <= fx || S(mr.X) >= fx + fw || Sy(mr.Bottom) <= fy || Sy(mr.Y) >= fy + fh) continue;
                            PaintMenuRowContent(i, mr, inverted: true);
                        }
                    }
                    else if (focusVisualKind == FocusVisualKind.SolidRail)
                    {
                        for (int i = 0; i < slots.Length; i++)
                        {
                            var tr = slots[i];
                            if (tr.W <= 0 || tr.Pinned != pinned || !IsRailTileKey(entries[i])) continue;
                            if (S(tr.End) <= fx || S(tr.X) >= fx + fw || Sy(tr.Bottom) <= fy || Sy(tr.Y) >= fy + fh) continue;
                            var te = entries[i];
                            string gk = te.Key switch
                            {
                                "pause" => "nav:pause",
                                "resume" => "nav:play",
                                "guide" => "nav:guide",
                                "skip" => "nav:skip",
                                "undoSkip" => "nav:undoSkip",
                                "handUndo" => "cmd:undo",
                                "handStart:collectible" => "tool:point",
                                "handStart" or "handStart:daily" or "handFinish" => "pen",
                                _ => te.Key
                            };
                            int isz = tr.H >= 70 ? 22 : 18;
                            int iy = tr.Y + (te.Detail.Length > 0 ? 11 : (tr.H >= 70 ? 14 : 10));
                            uint ic = te.Enabled ? IvoryInk : DisabledInk;
                            Glyph(gk, tr.X + (tr.W - isz) / 2, iy, isz, ic);
                            Text(te.Label, new(tr.X + 4, iy + isz + 7, tr.W - 8, 24), tr.H >= 70 ? 15 : 14, ic, true, true);
                            if (te.Detail.Length > 0 && tr.H >= 70)
                                Text(te.Detail, new(tr.X + 4, iy + isz + 30, tr.W - 8, 18), 13, IvorySub, true);
                        }
                    }
                    SelectClipRgn(dc, 0);
                    if (!pinned) IntersectClipRect(dc, 0, clipTopPx, width, limitPx);
                }
                foreach (var c in captions)
                {
                    var r = c.Area;
                    if (r.Pinned != pinned || !pinned && (Sy(r.Bottom) + strokePadPx <= clipTopPx || Sy(r.Y) - strokePadPx >= limitPx)) continue;
                    uint col = c.Accent ? Gold : c.Muted ? InkMuted : InkPrimary;
                    Text(c.Text, r, c.Size, col, false, c.Size >= 15 && !c.Muted, r.H > c.Size + 10);
                }
                if (editor.W > 0 && !Filtering && editor.Pinned == pinned)
                    PaintEditBox(editor, GetFocus() == edit);
                // 仅对暗底描边类控件（item:* 网格卡片及 OutlineChip）绘制空心象牙白 2px 聚焦框。
                if (allowFocusOverlay && forWindow && focusSliding && focusAnimMode == FocusAnimMode.BorderSlide && focusPinned == pinned && focusCurW > 1 && focusCurH > 1)
                {
                    int fx = (int)Math.Round(focusCurX * scale);
                    int fy = (int)Math.Round(focusCurY * scale);
                    int fw = Math.Max(2, (int)Math.Round(focusCurW * scale));
                    int fh = Math.Max(2, (int)Math.Round(focusCurH * scale));
                    DrawRoundBorderOnly(dc, fx, fy, fw, fh, Math.Clamp(S(4), 0, Math.Min(fw, fh) / 2), IvoryPlate, 2f);
                }
                if (!pinned) SelectClipRgn(dc, 0);
                drawOffsetY = 0;
            }

            Layer(false);
            Layer(true);

            // 路线列表单行合集条两侧 LT/RT 徽章（PS 自动显示 L2/R2）与键鼠 < > 翻页微钮。
            if (Page == "routes" && prompt == null && !returnFailed && leftSubTrigger.W > 0 && rightSubTrigger.W > 0)
            {
                bool subDisabled = routeManageActive;
                if (usingPad)
                {
                    if (!subDisabled)
                    {
                        Shoulder(leftSubTrigger, "LT");
                        Shoulder(rightSubTrigger, "RT");
                    }
                    else
                    {
                        Box(leftSubTrigger, BgMain, 3, Hairline, 1f);
                        Text(ButtonsForDevice("LT"), leftSubTrigger, 11, DisabledInk, true, true);
                        Box(rightSubTrigger, BgMain, 3, Hairline, 1f);
                        Text(ButtonsForDevice("RT"), rightSubTrigger, 11, DisabledInk, true, true);
                    }
                }
                else
                {
                    bool lHot = !subDisabled && hover == HitSubPrev;
                    bool lDown = !subDisabled && pressed != null && pressedIndex == HitSubPrev;
                    bool rHot = !subDisabled && hover == HitSubNext;
                    bool rDown = !subDisabled && pressed != null && pressedIndex == HitSubNext;
                    Box(leftSubTrigger, subDisabled ? BgMain : lDown ? BgFooter : lHot ? BgHover : BgRaised, 3,
                        subDisabled ? Hairline : lHot ? Gold : HairlineStrong, 1f);
                    Text("‹", leftSubTrigger, 15, subDisabled ? DisabledInk : lHot ? Gold : InkSecondary, true, true);
                    Box(rightSubTrigger, subDisabled ? BgMain : rDown ? BgFooter : rHot ? BgHover : BgRaised, 3,
                        subDisabled ? Hairline : rHot ? Gold : HairlineStrong, 1f);
                    Text("›", rightSubTrigger, 15, subDisabled ? DisabledInk : rHot ? Gold : InkSecondary, true, true);
                }
            }

            // 极简滚动条（按物理像素精确定位）
            PaintScrollbar();

            BlitToTarget();
        }
        finally
        {
            SelectObject(dc, oldFont);
            if (!useCache)
            {
                SelectObject(dc, tempOriginal);
                DeleteObject(tempBitmap);
                DeleteDC(dc);
            }
        }
    }

    private bool ImagingReady()
    {
        if (imaging != 0) return true;
        Startup input = new() { Version = 1 };
        return GdiplusStartup(out imaging, ref input, 0) == 0;
    }

    private static bool Clip(nint dc, nint g) => GetClipBox(dc, out Rect r) != 0 &&
        GdipSetClipRectI(g, r.X, r.Y, r.Right - r.X, r.Bottom - r.Y, 0) == 0;

    private bool TryDrawGlyph(nint dc, string key, int xPx, int yPx, int size, uint rgb)
    {
        if (!GameToolPages.Glyphs.TryGetValue(key, out var strokes) ||
            !ImagingReady() || GdipCreateFromHDC(dc, out var g) != 0) return false;
        nint pen = 0;
        try
        {
            float unit = (float)(size * scale / 24.0);
            if (!Clip(dc, g) || GdipSetSmoothingMode(g, 4) != 0 ||
                GdipCreatePen1(0xff000000u | rgb, Math.Max(1.4f, unit * 1.65f), 2, out pen) != 0) return false;
            foreach (var s in strokes)
                for (int j = 2; j < s.Length; j += 2)
                    if (GdipDrawLine(g, pen, xPx + unit * s[j - 2], yPx + unit * s[j - 1],
                        xPx + unit * s[j], yPx + unit * s[j + 1]) != 0) return false;
            return true;
        }
        finally
        {
            if (pen != 0) GdipDeletePen(pen);
            GdipDeleteGraphics(g);
        }
    }

    private bool DrawSmoothRoundBox(nint dc, int x, int y, int w, int h, int radius, uint fillRgb, uint? borderRgb, float borderW)
    {
        if (!ImagingReady() || GdipCreateFromHDC(dc, out var g) != 0) return false;
        nint path = 0, brush = 0, pen = 0;
        try
        {
            if (!Clip(dc, g) || GdipSetSmoothingMode(g, 4) != 0 || GdipSetPixelOffsetMode(g, 4) != 0) return false;
            if (GdipCreatePath(0, out path) != 0) return false;
            if (radius > 0)
            {
                int d = radius * 2;
                int bw = Math.Max(d, w - 1);
                int bh = Math.Max(d, h - 1);
                if (GdipAddPathArcI(path, x, y, d, d, 180, 90) != 0 ||
                    GdipAddPathArcI(path, x + bw - d, y, d, d, 270, 90) != 0 ||
                    GdipAddPathArcI(path, x + bw - d, y + bh - d, d, d, 0, 90) != 0 ||
                    GdipAddPathArcI(path, x, y + bh - d, d, d, 90, 90) != 0 ||
                    GdipClosePathFigure(path) != 0) return false;
            }
            else
            {
                if (GdipAddPathRectangleI(path, x, y, Math.Max(1, w - 1), Math.Max(1, h - 1)) != 0) return false;
            }
            if (GdipCreateSolidFill(0xff000000u | fillRgb, out brush) != 0 || GdipFillPath(g, brush, path) != 0) return false;
            if (borderRgb is { } b)
            {
                float pw = Math.Max(1f, (float)(borderW * scale));
                if (GdipCreatePen1(0xff000000u | b, pw, 2, out pen) != 0 || GdipDrawPath(g, pen, path) != 0) return false;
            }
            return true;
        }
        finally
        {
            if (pen != 0) GdipDeletePen(pen);
            if (brush != 0) GdipDeleteBrush(brush);
            if (path != 0) GdipDeletePath(path);
            GdipDeleteGraphics(g);
        }
    }

    // 仅描圆角边框不填充底色，供卡片网格象牙白聚焦框滑移覆盖绘制。
    private void DrawRoundBorderOnly(nint dc, int x, int y, int w, int h, int radius, uint borderRgb, float borderW)
    {
        if (!ImagingReady() || GdipCreateFromHDC(dc, out var g) != 0) return;
        nint path = 0, pen = 0;
        try
        {
            if (!Clip(dc, g) || GdipSetSmoothingMode(g, 4) != 0 || GdipSetPixelOffsetMode(g, 4) != 0) return;
            if (GdipCreatePath(0, out path) != 0) return;
            if (radius > 0)
            {
                int d = radius * 2;
                int bw = Math.Max(d, w - 1);
                int bh = Math.Max(d, h - 1);
                if (GdipAddPathArcI(path, x, y, d, d, 180, 90) != 0 ||
                    GdipAddPathArcI(path, x + bw - d, y, d, d, 270, 90) != 0 ||
                    GdipAddPathArcI(path, x + bw - d, y + bh - d, d, d, 0, 90) != 0 ||
                    GdipAddPathArcI(path, x, y + bh - d, d, d, 90, 90) != 0 ||
                    GdipClosePathFigure(path) != 0) return;
            }
            else if (GdipAddPathRectangleI(path, x, y, Math.Max(1, w - 1), Math.Max(1, h - 1)) != 0) return;
            float pw = Math.Max(1f, (float)(borderW * scale));
            if (GdipCreatePen1(0xff000000u | borderRgb, pw, 2, out pen) == 0)
                GdipDrawPath(g, pen, path);
        }
        finally
        {
            if (pen != 0) GdipDeletePen(pen);
            if (path != 0) GdipDeletePath(path);
            GdipDeleteGraphics(g);
        }
    }

    private void DrawFilledCircle(nint dc, int cx, int cy, int r, uint rgb)
    {
        if (!ImagingReady() || GdipCreateFromHDC(dc, out var g) != 0) return;
        nint brush = 0;
        try
        {
            if (!Clip(dc, g) || GdipSetSmoothingMode(g, 4) != 0 || GdipCreateSolidFill(0xff000000u | rgb, out brush) != 0) return;
            GdipFillEllipseI(g, brush, cx - r, cy - r, r * 2, r * 2);
        }
        finally
        {
            if (brush != 0) GdipDeleteBrush(brush);
            GdipDeleteGraphics(g);
        }
    }

    private void DrawRingArc(nint dc, int cx, int cy, int r, float startDeg, float sweepDeg, uint rgb, float strokeW)
    {
        if (!ImagingReady() || GdipCreateFromHDC(dc, out var g) != 0) return;
        nint pen = 0;
        try
        {
            if (!Clip(dc, g) || GdipSetSmoothingMode(g, 4) != 0 || GdipCreatePen1(0xff000000u | rgb, strokeW, 2, out pen) != 0) return;
            GdipDrawArc(g, pen, cx - r, cy - r, r * 2, r * 2, startDeg, sweepDeg);
        }
        finally
        {
            if (pen != 0) GdipDeletePen(pen);
            GdipDeleteGraphics(g);
        }
    }

    private void DrawDiamondShape(nint dc, int cx, int cy, int half, uint rgb)
    {
        if (!ImagingReady() || GdipCreateFromHDC(dc, out var g) != 0) return;
        nint path = 0, brush = 0;
        try
        {
            if (!Clip(dc, g) || GdipSetSmoothingMode(g, 4) != 0 || GdipCreatePath(0, out path) != 0 ||
                GdipCreateSolidFill(0xff000000u | rgb, out brush) != 0) return;
            GdipAddPathLineI(path, cx, cy - half, cx + half, cy);
            GdipAddPathLineI(path, cx + half, cy, cx, cy + half);
            GdipAddPathLineI(path, cx, cy + half, cx - half, cy);
            GdipClosePathFigure(path);
            GdipFillPath(g, brush, path);
        }
        finally
        {
            if (brush != 0) GdipDeleteBrush(brush);
            if (path != 0) GdipDeletePath(path);
            GdipDeleteGraphics(g);
        }
    }

    private static readonly BlendFunction PremultAlphaBlend = new() { Op = 0, Flags = 0, Alpha = 255, Format = 1 };

    // 仅在首次未命中时解码缩放为预乘 Alpha 的 32 位 DIBSection（HBITMAP），立即释放原图与 GDI+ 位图，
    // 后续渲染直接走原生 GDI AlphaBlend（原生服从裁剪区、零 GdipCreateFromHDC 开销）。
    private static nint ThumbnailBitmap(string path, int size)
    {
        if (GdipLoadImageFromFile(path, out var source) != 0) return 0;
        nint hBitmap = 0, image = 0, g = 0;
        bool ok = false;
        try
        {
            var bmi = new BitmapInfoHeader
            {
                Size = (uint)Marshal.SizeOf<BitmapInfoHeader>(),
                Width = size,
                Height = -size, // 自顶向下，与 PARGB32 扫描行顺序一致
                Planes = 1,
                BitCount = 32,
                Compression = 0
            };
            hBitmap = CreateDIBSection(0, ref bmi, 0, out nint dibBits, 0, 0);
            if (hBitmap == 0 || dibBits == 0) return 0;

            const int pargb32 = 0xe200b;
            ok = GdipCreateBitmapFromScan0(size, size, size * 4, pargb32, dibBits, out image) == 0 &&
                GdipGetImageGraphicsContext(image, out g) == 0 &&
                GdipSetInterpolationMode(g, 7) == 0 &&
                GdipSetPixelOffsetMode(g, 4) == 0 &&
                GdipDrawImageRectI(g, source, 0, 0, size, size) == 0;
            return ok ? hBitmap : 0;
        }
        finally
        {
            if (g != 0) GdipDeleteGraphics(g);
            if (image != 0) GdipDisposeImage(image);
            GdipDisposeImage(source);
            if (!ok && hBitmap != 0) DeleteObject(hBitmap);
        }
    }

    private bool Icon(nint dc, string path, int x, int y, int size)
    {
        if (!ImagingReady()) return false;
        int pixels = Math.Max(8, S(size));
        var cacheKey = (path, pixels);
        nint bitmap;
        if (iconCache.TryGetValue(cacheKey, out var node))
        {
            if (node != iconLru.First)
            {
                iconLru.Remove(node);
                iconLru.AddFirst(node);
            }
            bitmap = node.Value.Bitmap;
        }
        else
        {
            // LRU 单条淘汰最久未使用图标，彻底避免满 120 项整表清空导致的滚动途中集中重解码。
            while (iconCache.Count >= MaxCachedIcons && iconLru.Last is { } tail)
            {
                iconCache.Remove(tail.Value.Key);
                if (tail.Value.Bitmap != 0) DeleteObject(tail.Value.Bitmap);
                iconLru.RemoveLast();
            }
            bitmap = ThumbnailBitmap(path, pixels);
            IconDecodeCount++;
            if (bitmap == 0) core.ReportGamepadDiagnostic("game-tools-icon-unavailable");
            var created = new LinkedListNode<IconCacheEntry>(new IconCacheEntry { Key = cacheKey, Bitmap = bitmap });
            iconLru.AddFirst(created);
            iconCache[cacheKey] = created;
        }
        if (bitmap == 0) return false;
        if (iconSrcDc == 0)
        {
            iconSrcDc = CreateCompatibleDC(dc);
            if (iconSrcDc == 0) return false;
        }
        nint oldBmp = SelectObject(iconSrcDc, bitmap);
        try
        {
            return AlphaBlend(dc, x, y, pixels, pixels, iconSrcDc, 0, 0, pixels, pixels, PremultAlphaBlend);
        }
        finally
        {
            SelectObject(iconSrcDc, oldBmp);
        }
    }

    [StructLayout(LayoutKind.Sequential)] private struct BlendFunction { public byte Op, Flags, Alpha, Format; }
    [StructLayout(LayoutKind.Sequential)]
    private struct BitmapInfoHeader
    {
        public uint Size;
        public int Width, Height;
        public ushort Planes, BitCount;
        public uint Compression, SizeImage;
        public int XPelsPerMeter, YPelsPerMeter;
        public uint ClrUsed, ClrImportant;
    }

    [StructLayout(LayoutKind.Sequential)] private readonly record struct Rect(int X, int Y, int Right, int Bottom);
    [StructLayout(LayoutKind.Sequential)] private struct Point { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)] private struct PaintInfo { public nint DC; public int Erase; public Rect Bounds; public int Restore, Update; public long Reserved1, Reserved2, Reserved3, Reserved4; }
    [StructLayout(LayoutKind.Sequential)] private struct Startup { public uint Version; public nint Callback; public int Thread, Codecs; }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct Class
    {
        public uint Style; public nint Proc; public int ClassExtra, WindowExtra; public nint Instance, Icon, Cursor, Brush, Menu;
        public string Name;
    }

    private delegate nint WindowProcedure(nint h, uint msg, nint w, nint l);
    private delegate nint SubclassProcedure(nint h, uint msg, nint w, nint l, nuint id, nuint refData);

    [DllImport("comctl32.dll", ExactSpelling = true)] private static extern bool SetWindowSubclass(nint h, nint proc, nuint id, nuint refData);
    [DllImport("comctl32.dll", ExactSpelling = true)] private static extern bool RemoveWindowSubclass(nint h, nint proc, nuint id);
    [DllImport("comctl32.dll", ExactSpelling = true)] private static extern nint DefSubclassProc(nint h, uint msg, nint w, nint l);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool SystemParametersInfoW(uint action, uint param, out int result, uint flags);
    [DllImport("user32.dll")] private static extern nint GetFocus();
    [DllImport("gdi32.dll")] private static extern int SelectClipRgn(nint dc, nint region);
    [DllImport("gdi32.dll")] private static extern int IntersectClipRect(nint dc, int x, int y, int end, int bottom);
    [DllImport("gdi32.dll")] private static extern int GetClipBox(nint dc, out Rect area);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern bool Rectangle(nint dc, int left, int top, int right, int bottom);
    [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)] private static extern nint GetModuleHandleW(string? name);
    [DllImport("user32.dll", ExactSpelling = true, CharSet = CharSet.Unicode, SetLastError = true)] private static extern ushort RegisterClassW(ref Class cls);
    [DllImport("user32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)] private static extern nint CreateWindowExW(uint ex, string cls, string name, uint style, int x, int y, int width, int height, nint parent, nint menu, nint instance, nint param);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern nint DefWindowProcW(nint h, uint msg, nint w, nint l);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool DestroyWindow(nint h);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool IsWindowVisible(nint h);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern nint LoadCursorW(nint instance, nint cursor);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern nint GetForegroundWindow();
    [DllImport("user32.dll", ExactSpelling = true)] private static extern nint SetFocus(nint h);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern nint SetCapture(nint h);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern nint GetCapture();
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool ReleaseCapture();
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool ShowWindow(nint h, int command);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern uint GetDpiForWindow(nint h);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool GetClientRect(nint h, out Rect rect);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool GetWindowRect(nint h, out Rect rect);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool ClientToScreen(nint h, ref Point point);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool SetWindowPos(nint h, nint after, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern nint BeginPaint(nint h, out PaintInfo ps);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool EndPaint(nint h, ref PaintInfo ps);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool InvalidateRect(nint h, nint rect, bool erase);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool RedrawWindow(nint h, nint rect, nint rgn, uint flags);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool SetLayeredWindowAttributes(nint h, uint crKey, byte bAlpha, uint dwFlags);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool GetCursorPos(out Point pt);
    [DllImport("user32.dll", ExactSpelling = true, EntryPoint = "GetDC")] private static extern nint AcquireWindowDC(nint h);
    [DllImport("user32.dll", ExactSpelling = true, EntryPoint = "ReleaseDC")] private static extern int FreeWindowDC(nint h, nint dc);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern nuint SetTimer(nint h, nuint id, uint elapse, nint proc);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern bool KillTimer(nint h, nuint id);
    [DllImport("winmm.dll", ExactSpelling = true)] private static extern uint timeBeginPeriod(uint ms);
    [DllImport("winmm.dll", ExactSpelling = true)] private static extern uint timeEndPeriod(uint ms);
    [DllImport("user32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)] private static extern int DrawTextW(nint dc, string text, int count, ref Rect bounds, uint format);
    [DllImport("user32.dll", ExactSpelling = true)] private static extern nint SendMessageW(nint h, uint msg, nint w, nint l);
    [DllImport("user32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)] private static extern bool SetWindowTextW(nint h, string text);
    [DllImport("user32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)] private static extern int GetWindowTextW(nint h, StringBuilder value, int length);
    [DllImport("dwmapi.dll", ExactSpelling = true)] private static extern int DwmSetWindowAttribute(nint h, int attribute, ref int value, int size);
    [DllImport("dwmapi.dll", ExactSpelling = true)] private static extern int DwmFlush();
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern nint CreateCompatibleDC(nint dc);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern nint CreateCompatibleBitmap(nint dc, int w, int h);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern nint CreateDIBSection(nint hdc, ref BitmapInfoHeader pbmi, uint usage, out nint bits, nint section, uint offset);
    [DllImport("msimg32.dll", ExactSpelling = true)] private static extern bool AlphaBlend(nint hdcDest, int xoriginDest, int yoriginDest, int wDest, int hDest, nint hdcSrc, int xoriginSrc, int yoriginSrc, int wSrc, int hSrc, BlendFunction ftn);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern bool DeleteDC(nint dc);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern bool DeleteObject(nint obj);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern nint SelectObject(nint dc, nint obj);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern nint GetStockObject(int id);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern nint CreateSolidBrush(uint color);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern uint SetDCBrushColor(nint dc, uint color);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern uint SetTextColor(nint dc, uint color);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern uint SetBkColor(nint dc, uint color);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern int SetBkMode(nint dc, int mode);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern bool RoundRect(nint dc, int x, int y, int right, int bottom, int w, int h);
    [DllImport("gdi32.dll", ExactSpelling = true)] private static extern bool BitBlt(nint dc, int x, int y, int width, int height, nint src, int sx, int sy, uint operation);
    [DllImport("gdi32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)] private static extern nint CreateFontW(int height, int width, int direction, int orientation, int weight, uint italic, uint underline, uint strike, uint charset, uint precision, uint clip, uint quality, uint family, string face);
    [DllImport("gdi32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)] private static extern bool GetTextExtentPoint32W(nint dc, string text, int count, out Point size);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdiplusStartup(out nint token, ref Startup input, nint output);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern void GdiplusShutdown(nint token);
    [DllImport("gdiplus.dll", ExactSpelling = true, CharSet = CharSet.Unicode)] private static extern int GdipLoadImageFromFile(string path, out nint image);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipCreateFromHDC(nint dc, out nint graphics);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipDrawImageRectI(nint graphics, nint image, int x, int y, int width, int height);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipDeleteGraphics(nint graphics);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipDisposeImage(nint image);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipSetClipRectI(nint g, int x, int y, int w, int h, int mode);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipSetSmoothingMode(nint g, int mode);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipSetPixelOffsetMode(nint g, int mode);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipCreatePath(int mode, out nint path);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipAddPathArcI(nint path, int x, int y, int w, int h, float start, float sweep);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipAddPathRectangleI(nint path, int x, int y, int w, int h);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipAddPathLineI(nint path, int x1, int y1, int x2, int y2);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipClosePathFigure(nint path);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipCreateSolidFill(uint argb, out nint brush);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipFillPath(nint g, nint brush, nint path);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipDrawPath(nint g, nint pen, nint path);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipFillEllipseI(nint g, nint brush, int x, int y, int w, int h);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipDrawArc(nint g, nint pen, float x, float y, float w, float h, float start, float sweep);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipDeletePath(nint path);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipDeleteBrush(nint brush);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipCreatePen1(uint color, float width, int unit, out nint pen);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipDrawLine(nint graphics, nint pen, float x, float y, float x2, float y2);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipDeletePen(nint pen);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipCreateBitmapFromScan0(int w, int h, int stride, int format, nint data, out nint image);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipGetImageGraphicsContext(nint image, out nint g);
    [DllImport("gdiplus.dll", ExactSpelling = true)] private static extern int GdipSetInterpolationMode(nint g, int mode);
}
