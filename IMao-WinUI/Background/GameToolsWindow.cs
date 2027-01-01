using IMao_WinUI.Core.Helpers;
#nullable enable
using IMao_WinUI.Models;
namespace IMao_WinUI.Services;

// 由工具台所在线程独占。按钮只表达用户意图，所有路线变更、画布围栏、
// 手柄采样与借用筛选恢复仍统一由 MapToolsController 执行。
internal sealed partial class GameToolsWindow : IMapToolsSurface
{
    private readonly SynchronizationContext? owner = SynchronizationContext.Current;
    private readonly Func<string, string>? formatButtons;

    internal void RefreshPadHints() { if (!IsClosed) Render(); }

    private string ButtonsForDevice(string text)
    {
        if (formatButtons is not null) return formatButtons(text);
        var layout = core.Configuration.GamepadButtonLayout;
#if GAME_SERVICES
        if (layout == GamepadButtonLayout.Auto && owner is GameServicePump pump) layout = pump.DetectedLayout;
#endif
        return GamepadLabels.Format(text, layout);
    }

    private readonly Func<FilterSelectionService> loadFilters;
    private FilterSelectionService? loaded;
    private FilterSelectionService filters => loaded ?? throw new InvalidOperationException(UiText.Get("筛选目录尚未初始化"));
    private readonly CoreHostService core;
    private readonly Func<string, Task> command;
    private Dictionary<string, FilterSelectionRow> byId = [];
    private Dictionary<string, SavedAutomaticRoute> savedRoutesBySwitchKey = new(StringComparer.Ordinal);
    private SavedAutomaticRoute[]? indexedSavedRoutes;
    private int cachedFilterEnabledCount, cachedFilterTotalCount;
    private RoutePlanningState state;
    private List<ToolEntry> entries = [];
    private List<string> visibleIds = [];
    private MapFilterGroup? category;
    private EnemyFilter enemyFilter = new();
    private EnemyFilter? enemyDraft;
    public bool EditingEnemy => Filtering && groupPage == "enemy";
    private EnemyPadFeedback enemyFeedback;
    private double clearHoldProgress;
    private GamepadButtons padPressedButton;

    public bool CanHoldClear => Page == "route" && CanvasTool == "pan" && prompt == null && !returnFailed &&
        state.SelectedCount > 0;
    public bool CanSwitchSubPage => Page == "routes" && CanvasTool == "pan" && prompt == null && !returnFailed &&
        !routeManageActive && state.Collections.Length > 1;
    public bool UsingGamepadInput => usingPad;

    // 分级触发规则：纯窗内无冲突/不交还游戏焦点的操作允许按下上升沿直接触发；
    // 跨窗交还焦点（顶层 B、选点「移动地图」、导航「当前目标攻略」）、高危破坏性按钮、模态弹窗与复用长按 X 保持弹起/长按消歧。
    public GamepadButtons ImmediatePadButtons
    {
        get
        {
            if (IsClosed || returnFailed || prompt != null || CanvasTool != "pan")
                return GamepadButtons.None;
            if (EditingEnemy)
                return GamepadButtons.A | GamepadButtons.Y | GamepadButtons.B;

            GamepadButtons mask = GamepadButtons.LB | GamepadButtons.RB | GamepadButtons.Y;
            if (!CanHoldClear)
                mask |= GamepadButtons.X;
            var cur = entries.ElementAtOrDefault(selected);
            if (cur is not null && cur.Enabled && !cur.Destructive && cur.Key is not ("tool:pan" or "guide"))
                mask |= GamepadButtons.A;
            if (GetFocus() == edit || groupPage.Length > 0 || routeManageActive || Page == "hand")
                mask |= GamepadButtons.B;
            return mask;
        }
    }

    public void SetEnemyPadFeedback(EnemyPadFeedback feedback)
    {
        enemyFeedback = feedback;
        if (!IsClosed && Filtering) Draw();
    }

    public void SetClearHoldProgress(double progress)
    {
        double clamped = Math.Clamp(progress, 0, 1);
        if (Math.Abs(clearHoldProgress - clamped) < 0.005) return;
        clearHoldProgress = clamped;
        if (!IsClosed && Page == "route") Draw();
    }

    public void SetPadPressedButton(GamepadButtons button)
    {
        if (padPressedButton == button) return;
        padPressedButton = button;
        if (!IsClosed && usingPad) Draw();
    }

    private string mode = "", groupPage = "", query = "", name = "", title = "", subtitle = "", notice = "", loan = "";
    private string focusedRouteId = "";
    // 路线管理锁定态：按稳定路线 ID + 档案 + 合集锁定目标，禁止焦点移动或列表刷新暗中替换删除对象。
    private bool routeManageActive;
    private string managedRouteId = "", managedProfileId = "", managedCollectionId = "";
    private int managedReturnIndex = -1, managedReturnColumn = -1, managedReturnScroll;
    private readonly Dictionary<string, string> lastFocusedRouteByCollection = new(StringComparer.Ordinal);
    private string lastRoutesCollection = "";
    private bool selectedOnly, busy, returnFailed;
    private int selected, columns = 1, gridStart;
    private int routesGridStart, routesFooterStart, routesColumns = 2, lastRoutesGridCount;
    private string gridReturn = "categories";
    private bool usingPad = true;
    private bool keyboardFocus;
    private bool ShowFocusVisual => usingPad || keyboardFocus;
    private double? preferredX;
    private int preferredColumn = -1, enemyReturn, prePickerScroll;
    private readonly record struct FocusAnchor(string? Key, int Index, int Scroll);
    private readonly Dictionary<string, FocusAnchor> lastAction = new();
    private string FilterHint => filters.GamepadHint(groupPage.Length == 0 && selected >= gridStart ? selected - gridStart : -1, visibleIds.Count);
    private string SearchHint => mode is "characters" or "weapons" ? filters.PresetSearch : filters.ItemSearch;
    private bool Filtering => Page == "filter" && !returnFailed && prompt == null && CanvasTool == "pan";
    private TaskCompletionSource<bool?>? prompt;
    private bool farmQuestion, destructivePrompt;
    private string confirmationLabel = "", cancelLabel = "";
    // 删除确认弹窗锁定的完整目标快照（含修订号/点数/类型/名称/合集），防覆盖导入同 ID 替换或跨合集切换导致误删（P0-A / P1-E）。
    private string promptTargetRouteId = "", promptTargetCollection = "", promptTargetProfile = "", promptTargetName = "";
    private bool promptTargetHandDrawn;
    private int promptTargetStopCount = -1;
    private ulong promptTargetRevision;
    // 同页同尺寸异步刷新时若焦点逻辑目标与几何未变，允许保留运行中的 140ms 焦点过渡动画（P2-B）。
    private bool preserveFocusMotionOnLayoutPass;
    private Slot preRenderFocusSlot;
    private FocusAnchor promptOrigin;
    private FocusAnchor canvasOrigin;
    private FocusAnchor Origin => new(entries.ElementAtOrDefault(selected)?.Key, selected, scroll);
    private nint game;
    public nint Handle { get; private set; }
    public string Page { get; private set; }
    public string CanvasTool { get; private set; } = "pan";
    public string HandRouteName => state.HandEditingRouteId.Length > 0 ? state.HandEditingRouteName : name;
    public bool HandFarmDialogOpen => prompt != null;
    public bool IsAnimating { get; private set; }
    public bool IsClosed => Handle == 0;
    public bool CanInteract => !IsClosed && !IsAnimating && (!busy || returnFailed);
    public event Action? GeometryChanged;
    public event Action? Closed;
    public long SelectionVersion { get; private set; }

    internal GameToolsWindow(FilterSelectionService filters, CoreHostService core, Func<string, Task> command, string page,
        Func<string, string>? formatButtons = null)
        : this(() => filters, core, command, page, formatButtons) { }

    internal GameToolsWindow(Func<FilterSelectionService> loadFilters, CoreHostService core, Func<string, Task> command, string page,
        Func<string, string>? formatButtons = null)
    {
        this.loadFilters = loadFilters;
        this.core = core;
        this.command = command;
        this.formatButtons = formatButtons;
        state = core.RoutePlanning;
        SyncSavedRouteIndex();
        Page = NormalizePage(page);
        CreatePanel();
    }

    // 按 "switch:<id>" 缓存已保存路线索引，消除路线卡片每帧 FirstOrDefault 线性扫描与子串分配。
    private void SyncSavedRouteIndex()
    {
        if (ReferenceEquals(indexedSavedRoutes, state.SavedRoutes)) return;
        indexedSavedRoutes = state.SavedRoutes;
        savedRoutesBySwitchKey.Clear();
        foreach (var route in state.SavedRoutes)
            savedRoutesBySwitchKey["switch:" + route.Id] = route;
    }

    private string NormalizePage(string page)
    {
        if (page == "nav" && state.Active is null) return "route";
        return page is "route" or "nav" or "routes" or "filter" or "hand" ? page : "route";
    }

    private void FilterChanged(object? sender, EventArgs e)
    {
        void Update() { if (Filtering && !IsClosed) Render(); }
        if (owner != null && owner != SynchronizationContext.Current) owner.Post(_ => Update(), null);
        else Update();
    }

    public void Prepare(nint gameWindow, bool viaPointer = false)
    {
        game = gameWindow;
        usingPad = !viaPointer;
        keyboardFocus = false;
        if (usingPad) AnchorCursorForGamepad();
        Render(true);
    }

    public Task<GamepadWindowActivationResult> ActivateAsync(nint source, CancellationToken token) =>
        GamepadWindowActivation.TryActivateAsync(Handle, source, ShowPanel, token);

    public void SetBusy(bool value) => busy = value;
    public void SetNotice(string message)
    {
        notice = message;
        // 路线页提示复用沉降底栏状态槽，绝不改动 clipTop 导致列表跳变；常规提示 3.2 秒后自动恢复。
        if (!IsClosed) ResetNoticeAutoClear();
        Draw();
    }
    public void SetReturnFailed(string message)
    {
        groupPage = "";
        enemyDraft = null;
        ClearRouteManage();
        StopNoticeTimer();
        returnFailed = true;
        notice = message;
        Render(true);
    }

    public void ShowPage(string page)
    {
        string normalized = NormalizePage(page);
        // 记录切签前的香槟金下划线起点，驱动 140ms 丝滑横移。
        CaptureTabSlideFrom(normalized);
        if (CanvasTool == "pan" && groupPage.Length == 0 && prompt == null)
        {
            if (Page == "routes" && routeManageActive && managedRouteId.Length > 0)
                lastAction[Page] = new FocusAnchor("switch:" + managedRouteId, managedReturnIndex, managedReturnScroll);
            else if (entries.ElementAtOrDefault(selected) is { Destructive: false })
                lastAction[Page] = Origin;
        }
        ClearRouteManage();
        Page = normalized;
        CanvasTool = "pan";
        groupPage = notice = "";
        StopNoticeTimer();
        enemyDraft = null;
        clearHoldProgress = 0;
        padPressedButton = GamepadButtons.None;
        focusSliding = false;
        if (lastAction.TryGetValue(normalized, out var saved)) Render(restore: saved);
        else Render(true);
    }

    public void SetCanvas(string tool)
    {
        bool leaving = CanvasTool != "pan" && tool == "pan";
        if (CanvasTool == "pan" && tool != "pan") canvasOrigin = Origin;
        CanvasTool = tool;
        clearHoldProgress = 0;
        if (leaving) Render(restore: canvasOrigin);
        else Render(tool != "pan");
    }

    public void FocusCurrent() { if (!IsClosed && GetForegroundWindow() == Handle) SetFocus(Handle); }

    public void RenderRoute(RoutePlanningState next)
    {
        if (state == next) return;
        state = next;
        SyncSavedRouteIndex();
        // 删除确认弹窗打开期间，若目标路线失联、跨合集、切档案或被同 ID 覆盖替换，立即走安全取消并丢弃破坏性锚点。
        if (prompt != null && (IsDeletePromptTargetInvalidated() || (routeManageActive && FindManagedRoute() is null)))
        {
            CancelPromptSafely(UiText.Get("当前管理路线已变化，已取消确认。"));
            return;
        }
        // 若当前停留在「当前导航」页但导航已结束，自动回到「选点规划」避免空页。
        if (Page == "nav" && state.Active is null)
            Page = "route";
        if (Page != "routes" || prompt != null) Render();
    }

    public void RenderRoutes(RoutePlanningState next, bool active, string routeName, int count)
    {
        state = next;
        SyncSavedRouteIndex();
        // 仅当导航实际按路线收窄了点位类型（count > 0 且路线名非空）时才记录借用说明，
        // 彻底杜绝纯自由点路线或恢复快照期间出现「」与「0 种点位」的空文案。
        string nextLoan = active && count > 0 && !string.IsNullOrWhiteSpace(routeName)
            ? UiText.Format($"导航中只显示「{routeName}」用到的 {count} 种点位，退出导航后会恢复原来的筛选。")
            : "";
        bool loanChanged = loan != nextLoan;
        loan = nextLoan;
        if (prompt != null && (IsDeletePromptTargetInvalidated() || (routeManageActive && FindManagedRoute() is null)))
        {
            CancelPromptSafely(UiText.Get("当前管理路线已变化，已取消确认。"));
            return;
        }
        if (Page is "routes" or "hand") Render();
        else if (loanChanged && Page == "filter" && !IsClosed) Draw();
    }

    private void ClearPromptTargetSnapshot()
    {
        promptTargetRouteId = promptTargetCollection = promptTargetProfile = promptTargetName = "";
        promptTargetHandDrawn = false;
        promptTargetStopCount = -1;
        promptTargetRevision = 0;
    }

    private bool IsDeletePromptTargetInvalidated()
    {
        if (promptTargetRouteId.Length == 0) return false;
        if (state.ProfileId != promptTargetProfile || state.CurrentCollection != promptTargetCollection ||
            state.Revision != promptTargetRevision)
            return true;
        SavedAutomaticRoute? matched = null;
        int matchCount = 0;
        foreach (var row in state.SavedRoutes)
        {
            if (string.Equals(row.Id, promptTargetRouteId, StringComparison.OrdinalIgnoreCase))
            {
                matched = row;
                matchCount++;
            }
        }
        if (matchCount != 1 || matched is null) return true;
        return matched.Collection != promptTargetCollection || matched.Name != promptTargetName ||
            matched.HandDrawn != promptTargetHandDrawn || matched.StopCount != promptTargetStopCount;
    }

    // 目标失联、跨合集或覆写替换时安全取消确认弹窗：显式解除管理锁并丢弃 promptOrigin，杜绝焦点继承到新合集删除按钮（P1-E）。
    private void CancelPromptSafely(string reason)
    {
        var pending = prompt;
        prompt = null;
        destructivePrompt = false;
        ClearPromptTargetSnapshot();
        ClearRouteManage();
        if (!IsClosed)
        {
            Render(reset: true, restore: null);
            SetNotice(reason);
        }
        pending?.TrySetResult(null);
    }

    private Task<bool?> Ask(bool farm, bool destructive, string label, string description, string confirm, string cancel)
    {
        if (prompt != null || IsClosed) return Task.FromResult<bool?>(null);
        var pending = prompt = new(TaskCreationOptions.RunContinuationsAsynchronously);
        promptOrigin = Origin;
        confirmationLabel = confirm;
        cancelLabel = cancel;
        farmQuestion = farm;
        destructivePrompt = destructive;
        title = label;
        subtitle = description;
        Render(true);
        return pending.Task;
    }

    public Task<bool?> ChooseFarmAsync() => Ask(true, false,
        UiText.Get("为此路线开启刷怪采集模式？"), GameToolPages.FarmDescription,
        UiText.Get("开启并绘制"), UiText.Get("取消"));

    public async Task<bool> ConfirmDailyAsync(AutomaticRoute route) =>
        await Ask(false, false, UiText.Get("重置点位完成状态"), GameToolPages.ResetDescription(route),
            UiText.Get("确认重置"), UiText.Get("取消")) == true;

    public async Task<bool> ConfirmDeleteAsync(AutomaticRoute route)
    {
        var saved = state.SavedRoutes.FirstOrDefault(r => string.Equals(r.Id, route.Id, StringComparison.OrdinalIgnoreCase));
        if (saved is not null)
        {
            promptTargetRouteId = saved.Id;
            promptTargetCollection = saved.Collection;
            promptTargetProfile = state.ProfileId;
            promptTargetName = saved.Name;
            promptTargetHandDrawn = saved.HandDrawn;
            promptTargetStopCount = saved.StopCount;
            promptTargetRevision = state.Revision;
        }
        return await Ask(false, true, UiText.Get("删除路线"), GameToolPages.DeleteDescription(route),
            UiText.Get("确认删除"), UiText.Get("保留路线")) == true;
    }

    public async Task<bool> ConfirmDeleteSavedAsync(SavedAutomaticRoute route)
    {
        promptTargetRouteId = route.Id;
        promptTargetCollection = route.Collection;
        promptTargetProfile = state.ProfileId;
        promptTargetName = route.Name;
        promptTargetHandDrawn = route.HandDrawn;
        promptTargetStopCount = route.StopCount;
        promptTargetRevision = state.Revision;
        return await Ask(false, true, UiText.Get("删除路线"), GameToolPages.DeleteDescription(route),
            UiText.Get("确认删除"), UiText.Get("保留路线")) == true;
    }

    public async Task<bool> ConfirmHandDiscardAsync(bool editingExisting, int pointCount) =>
        await Ask(false, true,
            editingExisting ? UiText.Get("放弃未保存修改") : UiText.Get("放弃手绘草稿"),
            GameToolPages.HandDiscardDescription(editingExisting, pointCount),
            editingExisting ? UiText.Get("确认放弃修改") : UiText.Get("确认放弃草稿"),
            UiText.Get("继续编辑")) == true;

    private void Answer(bool? value)
    {
        var pending = prompt;
        prompt = null;
        destructivePrompt = false;
        ClearPromptTargetSnapshot();
        if (!IsClosed) Render(restore: promptOrigin);
        pending?.TrySetResult(value);
    }

    public void HandleHandFarmGamepad(GamepadAction action) => _ = HandleGamepadAsync(action);

    private void ClearRouteManage()
    {
        routeManageActive = false;
        managedRouteId = managedProfileId = managedCollectionId = "";
        managedReturnIndex = managedReturnColumn = -1;
        managedReturnScroll = 0;
    }

    private SavedAutomaticRoute? FindManagedRoute()
    {
        if (!routeManageActive || managedRouteId.Length == 0 ||
            state.ProfileId != managedProfileId || state.CurrentCollection != managedCollectionId)
            return null;
        return state.SavedRoutes.FirstOrDefault(r => r.Id == managedRouteId && r.Collection == state.CurrentCollection);
    }

    private bool CanResetRouteForManage(SavedAutomaticRoute target) =>
        state.CurrentRoute is { } current && current.Id == target.Id &&
        !state.CurrentRouteIsPreview && !state.HandDrawnActive && !state.HandDrawnPending &&
        current.RefreshableCount > 0 && !state.Computing;

    // 浏览态解析当前聚焦（或激活）路线；进入 X/⋯ 管理锁定态后严格只认锁定目标，绝不回退替换其他路线。
    private SavedAutomaticRoute? ResolveFocusedRoute()
    {
        if (routeManageActive) return FindManagedRoute();
        var inCollection = state.SavedRoutes.Where(r => r.Collection == state.CurrentCollection).ToArray();
        if (inCollection.Length == 0) return null;
        if (focusedRouteId.Length > 0 && inCollection.FirstOrDefault(r => r.Id == focusedRouteId) is { } focused)
            return focused;
        if (state.CurrentRoute is { } current && inCollection.FirstOrDefault(r => r.Id == current.Id) is { } active)
            return active;
        return inCollection[0];
    }

    private bool CanEditFocusedRoute(out string routeId)
    {
        routeId = "";
        if (state.HandDrawnActive || state.HandDrawnPending) return false;
        if (ResolveFocusedRoute() is { HandDrawn: true, Corrupt: false } row)
        {
            routeId = row.Id;
            return true;
        }
        return false;
    }

    private bool CanDeleteFocusedRoute(out string routeId)
    {
        routeId = "";
        if (ResolveFocusedRoute() is { } row)
        {
            routeId = row.Id;
            return true;
        }
        return false;
    }

    private bool IsFocusableRouteCard(int index) =>
        Page == "routes" && index >= routesGridStart && index < routesFooterStart &&
        entries[index].Key.StartsWith("switch:", StringComparison.Ordinal);

    // 管理态默认落焦顺位：修改路线（手绘可用）→ 重置状态（当前可重置路线）→ 删除路线（点击仅弹二次确认且默认聚焦安全项）。
    private int SelectDefaultRouteManageFocus()
    {
        int editIdx = entries.FindIndex(routesFooterStart, e => e.Key == "editFocused" && e.Enabled);
        if (editIdx >= 0) return editIdx;
        int resetIdx = entries.FindIndex(routesFooterStart, e => e.Key == "resetDaily" && e.Enabled);
        if (resetIdx >= 0) return resetIdx;
        int delIdx = entries.FindIndex(routesFooterStart, e => e.Key == "deleteFocused" && e.Enabled);
        if (delIdx >= 0) return delIdx;
        return Math.Max(0, routesFooterStart);
    }

    private void EnterRouteManage(string routeId, int cardIndex, bool jumpFocusToFooter)
    {
        if (Page != "routes" || prompt != null || returnFailed || CanvasTool != "pan") return;
        var target = state.SavedRoutes.FirstOrDefault(r => r.Id == routeId && r.Collection == state.CurrentCollection);
        if (target is null) return;
        // 进入管理锁定态时立即停稳滚轮惯性并钉住当前视口，绝不自动滚回顶部。
        SetScrollImmediate(scroll);
        int resolvedCardIdx = cardIndex >= routesGridStart && cardIndex < routesFooterStart
            ? cardIndex
            : entries.FindIndex(routesGridStart, Math.Max(0, routesFooterStart - routesGridStart),
                e => e.Key == "switch:" + routeId);
        routeManageActive = true;
        managedRouteId = routeId;
        managedProfileId = state.ProfileId;
        managedCollectionId = state.CurrentCollection;
        managedReturnIndex = resolvedCardIdx;
        managedReturnColumn = resolvedCardIdx >= routesGridStart
            ? (resolvedCardIdx - routesGridStart) % Math.Max(1, routesColumns)
            : 0;
        managedReturnScroll = scroll;
        focusedRouteId = routeId;
        lastFocusedRouteByCollection[state.CurrentCollection] = routeId;
        ClearFocusMotion();
        Render(restore: new FocusAnchor(null, -1, managedReturnScroll));
        // 窄屏管理底栏折行增高后（如 86px→122px），再次核验被锁定的目标卡片；仅当确实被底栏遮挡时做最小必要滚动以保持锁定框可见（P1-2）。
        int lockedIdx = entries.FindIndex(routesGridStart, Math.Max(0, routesFooterStart - routesGridStart),
            e => e.Key == "switch:" + routeId);
        int finalScroll = Math.Clamp(managedReturnScroll, 0, maxScroll);
        if (lockedIdx >= 0 && lockedIdx < slots.Length && !IsSlotVisiblyInViewport(lockedIdx))
        {
            var ls = slots[lockedIdx];
            if (ls.Bottom - finalScroll > limit - 4) finalScroll = ls.Bottom - (limit - 4);
            if (ls.Y - finalScroll < clipTop + 4) finalScroll = ls.Y - (clipTop + 4);
            finalScroll = Math.Clamp(finalScroll, 0, maxScroll);
            managedReturnScroll = finalScroll;
        }
        SetScrollImmediate(finalScroll);
        if (jumpFocusToFooter)
        {
            selected = SelectDefaultRouteManageFocus();
        }
        Draw();
    }

    // 判断滚动区卡片是否有足够面积落在实际可视视口内（至少露出 24px 或半张卡片），避免锁屏外/残边卡片。
    private bool IsSlotVisiblyInViewport(int index)
    {
        if (index < 0 || index >= slots.Length) return false;
        var s = slots[index];
        if (s.W <= 0) return false;
        if (s.Pinned) return true;
        var vis = Visible(s);
        int overlap = Math.Min(vis.Bottom, limit) - Math.Max(vis.Y, clipTop);
        return overlap >= Math.Min(24, Math.Max(1, s.H / 2));
    }

    // 布局重算后兜底校验：绝不允许逻辑焦点停留在因单行溢出被隐藏（W==0）的槽位上。
    private void EnsureSelectedHasVisibleSlot()
    {
        if (entries.Count == 0 || slots.Length != entries.Count) return;
        if (selected >= 0 && selected < slots.Length && slots[selected].W > 0) return;
        if (Page == "routes" && !routeManageActive)
        {
            for (int i = 0; i < routesGridStart; i++)
                if (entries[i].Active && entries[i].Enabled && slots[i].W > 0) { selected = i; return; }
        }
        for (int i = 0; i < entries.Count; i++)
            if (slots[i].W > 0 && (entries[i].Enabled || IsFocusableRouteCard(i))) { selected = i; return; }
    }

    private void ExitRouteManage(bool restoreCard)
    {
        if (!routeManageActive) return;
        string restoreId = managedRouteId;
        int retIdx = managedReturnIndex;
        int retCol = managedReturnColumn;
        int retScroll = managedReturnScroll;
        ClearRouteManage();
        ClearFocusMotion();
        if (!restoreCard) return;
        Render(restore: new FocusAnchor("switch:" + restoreId, retIdx, retScroll));
        int gridCount = routesFooterStart - routesGridStart;
        int cardIdx = gridCount > 0
            ? entries.FindIndex(routesGridStart, gridCount, e => e.Key == "switch:" + restoreId)
            : -1;
        if (cardIdx >= 0)
        {
            selected = cardIdx;
            preferredColumn = retCol;
            SetScrollImmediate(Math.Clamp(retScroll, 0, maxScroll));
        }
        else if (gridCount > 0)
        {
            selected = Math.Clamp(retIdx, routesGridStart, routesFooterStart - 1);
            SetScrollImmediate(Math.Clamp(retScroll, 0, maxScroll));
        }
        // 退出管理态返回卡片时，确保该卡片在当前视口内完整可见，彻底阻断 X→B→A 启动屏外路线。
        if (selected >= 0 && selected < slots.Length && !slots[selected].Pinned && !IsSlotVisiblyInViewport(selected))
        {
            var s = slots[selected];
            int nextScroll = scroll;
            if (s.Y + s.H - nextScroll > limit) nextScroll = s.Y + s.H - limit;
            if (s.Y - nextScroll < clipTop) nextScroll = s.Y - clipTop;
            SetScrollImmediate(nextScroll);
        }
        SyncFocusedRouteActions();
        Draw();
    }

    private void SyncFocusedRouteActions()
    {
        if (Page != "routes" || prompt != null || returnFailed || CanvasTool != "pan") return;
        if (!routeManageActive && entries.ElementAtOrDefault(selected)?.Key is string k && k.StartsWith("switch:", StringComparison.Ordinal))
        {
            focusedRouteId = k[7..];
            lastFocusedRouteByCollection[state.CurrentCollection] = focusedRouteId;
        }
    }

    private void Render(bool reset = false, FocusAnchor? restore = null)
    {
        if (IsClosed) return;
        string? preRenderKey = entries.ElementAtOrDefault(selected)?.Key;
        Slot preSlotSnapshot = selected >= 0 && selected < slots.Length ? Visible(slots[selected]) : default;
        string preRenderSurface = MorphSurfaceId();
        int preModalBase = prompt != null || returnFailed ? 0 : routesFooterStart;
        string preModalKeys = preModalBase >= 0 && preModalBase <= entries.Count
            ? string.Join("|", entries.Skip(preModalBase).Select(e => e.Key)) : "";
        ClearHover();
        var anchor = restore ?? Origin;
        var before = anchor.Key;
        int prevGridStart = gridStart;
        if (reset || restore.HasValue) { preferredX = null; preferredColumn = -1; pressed = null; }
        if (restore is { } origin) SetScrollRaw(origin.Scroll);
        entries = [];
        routesGridStart = routesFooterStart = 0;

        bool managedVanished = false;
        int vanishedRetIdx = -1, vanishedRetScroll = 0;
        bool collectionSwitched = false;

        if (prompt != null)
        {
            if (farmQuestion)
            {
                entries.Add(new("yes", confirmationLabel, Primary: true));
                entries.Add(new("no", UiText.Get("不开启并绘制")));
                entries.Add(new("cancel", cancelLabel));
            }
            else
            {
                // 确认弹窗默认将安全按钮放左侧并优先聚焦，防误触删除/重置/放弃草稿。
                entries.Add(new("cancel", cancelLabel));
                entries.Add(new("yes", confirmationLabel, Primary: !destructivePrompt));
            }
        }
        else if (returnFailed)
        {
            title = UiText.Get("返回游戏");
            subtitle = notice;
            entries.Add(new("back", UiText.Get("重试"), Primary: true));
        }
        else
        {
            title = GameToolPages.Title(Page);
            if (CanvasTool != "pan")
                entries.Add(new("back", UiText.Get("返回工作台")));
            else if (Page == "route")
                entries = GameToolPages.Route(state);
            else if (Page == "nav")
                entries = GameToolPages.Nav(state);
            else if (Page == "routes")
            {
                if (lastRoutesCollection.Length > 0 && lastRoutesCollection != state.CurrentCollection)
                {
                    collectionSwitched = true;
                    if (focusedRouteId.Length > 0) lastFocusedRouteByCollection[lastRoutesCollection] = focusedRouteId;
                    if (routeManageActive) ClearRouteManage();
                }
                lastRoutesCollection = state.CurrentCollection;

                if (routeManageActive && FindManagedRoute() is null)
                {
                    managedVanished = true;
                    vanishedRetIdx = managedReturnIndex;
                    vanishedRetScroll = managedReturnScroll;
                    ClearRouteManage();
                }

                entries = GameToolPages.Routes(state);
                int firstSwitch = entries.FindIndex(e => e.Key.StartsWith("switch:", StringComparison.Ordinal));
                int firstFooter = entries.FindIndex(e => e.Key is "saveCurrent" or "page:hand");
                routesFooterStart = firstFooter >= 0 ? firstFooter : entries.Count;
                routesGridStart = firstSwitch >= 0 ? firstSwitch : routesFooterStart;

                if (routeManageActive && FindManagedRoute() is { } lockedRoute)
                {
                    // 管理锁定态专属底栏：仅保留真实操作，退出统一由右侧 B / 可点击 Esc 退出微钮承载，消除冗余「返回路线」主按钮。
                    entries.RemoveRange(routesFooterStart, entries.Count - routesFooterStart);
                    if (CanResetRouteForManage(lockedRoute))
                        entries.Add(new("resetDaily", UiText.Get("重置状态"), "", true));
                    bool canEditLocked = lockedRoute.HandDrawn && !lockedRoute.Corrupt &&
                        !state.HandDrawnActive && !state.HandDrawnPending;
                    entries.Add(new("editFocused", UiText.Get("修改路线"), "", canEditLocked));
                    entries.Add(new("deleteFocused", UiText.Get("删除路线"), "", true));
                }
            }
            else if (Page == "hand")
                entries = GameToolPages.Hand(state);
            else if (Page == "filter")
                RenderFilter();
            else
            {
                Page = "route";
                entries = GameToolPages.Route(state);
            }
        }

        // 两个相邻按钮可能对应同一命令，优先保留原槽位下标避免焦点跳走。
        // 路线页损坏卡片虽不可直接启动（Enabled=false），仍允许保留聚焦以便按 X 管理/删除。
        bool Matches(ToolEntry e) => e.Key == before &&
            (e.Enabled || e.Key == "generate" && state.Computing ||
             Page == "routes" && e.Key.StartsWith("switch:", StringComparison.Ordinal));
        var retained = entries.ElementAtOrDefault(anchor.Index) is { } item && Matches(item)
            ? anchor.Index : entries.FindIndex(Matches);
        if (retained < 0 && before is "pause" or "resume")
            retained = entries.FindIndex(e => e.Enabled && e.Key == (before == "pause" ? "resume" : "pause"));

        // 仅当路线列表从真正的 0 条变为有路线时，才自动把焦点落到当前激活路线或第一条可用路线；
        // 避免已有路线时按刷新把焦点硬拽离「刷新 / 新建手绘路线」。
        int curRoutesGridCount = Page == "routes" ? Math.Max(0, routesFooterStart - routesGridStart) : 0;
        bool routesJustPopulated = Page == "routes" && lastRoutesGridCount == 0 && curRoutesGridCount > 0 &&
            (before is null or "list" or "page:hand") && !restore.HasValue;
        lastRoutesGridCount = curRoutesGridCount;

        if (managedVanished && Page == "routes")
        {
            // 被锁定的路线删除或消失后退出管理态：优先落回相邻卡片，空合集落回当前合集或新建手绘。
            ++SelectionVersion;
            if (curRoutesGridCount > 0)
            {
                selected = Math.Clamp(vanishedRetIdx, routesGridStart, routesFooterStart - 1);
                SetScrollRaw(Math.Max(0, vanishedRetScroll));
            }
            else
            {
                int colIdx = entries.FindIndex(0, routesGridStart, e => e.Active && e.Enabled);
                int handIdx = entries.FindIndex(routesFooterStart, e => e.Key == "page:hand" && e.Enabled);
                selected = colIdx >= 0 ? colIdx : handIdx >= 0 ? handIdx : 0;
                SetScrollImmediate(0);
            }
        }
        else if (collectionSwitched && Page == "routes" && !restore.HasValue && prompt == null && !returnFailed)
        {
            // 切换合集时：优先恢复目标合集上次浏览的路线卡，其次当前激活路线/首张卡；空合集落到当前合集或新建入口。
            ++SelectionVersion;
            SetScrollImmediate(0);
            int targetIdx = -1;
            if (curRoutesGridCount > 0)
            {
                if (lastFocusedRouteByCollection.TryGetValue(state.CurrentCollection, out var lastId))
                    targetIdx = entries.FindIndex(routesGridStart, curRoutesGridCount, e => e.Key == "switch:" + lastId);
                if (targetIdx < 0)
                    targetIdx = entries.FindIndex(routesGridStart, curRoutesGridCount, e => e.Active && e.Enabled);
                if (targetIdx < 0)
                    targetIdx = routesGridStart;
            }
            if (targetIdx < 0)
            {
                int colIdx = entries.FindIndex(0, routesGridStart, e => e.Active && e.Enabled);
                int handIdx = entries.FindIndex(routesFooterStart, e => e.Key == "page:hand" && e.Enabled);
                targetIdx = colIdx >= 0 ? colIdx : handIdx >= 0 ? handIdx : 0;
            }
            selected = targetIdx;
        }
        else if (Filtering && !EditingEnemy && groupPage.Length == 0 &&
            before is not null && before.StartsWith("item:", StringComparison.Ordinal) &&
            retained < 0 && !reset && !restore.HasValue)
        {
            // 仅看已选状态下取消勾选后，按相对网格偏移恢复原地附近卡片（不受工具栏动态插入重试按钮影响）；列表清空时回到「仅看已选」。
            ++SelectionVersion;
            if (entries.Count > gridStart)
            {
                int relOffset = Math.Max(0, anchor.Index - prevGridStart);
                selected = Math.Clamp(gridStart + relOffset, gridStart, entries.Count - 1);
            }
            else
            {
                int selBtn = entries.FindIndex(0, gridStart, e => e.Key == "selected" && e.Enabled);
                selected = selBtn >= 0 ? selBtn : 0;
                SetScrollImmediate(0);
            }
        }
        else if (reset || retained < 0 || routesJustPopulated)
        {
            // 同页刷新时，若仅因刚点击的按钮变为禁用/移除（如全选/取消/重置状态/保存预览）导致 retained < 0，
            // 在键鼠模式或该类动作下保留当前滚动位置，绝不把长列表突然弹回顶部。
            bool preserveScrollOnDisabledAction = !reset && !restore.HasValue && !routesJustPopulated &&
                retained < 0 && before is not null &&
                (!ShowFocusVisual || before is "enable" or "disable" or "resetDaily" or "saveCurrent");
            ++SelectionVersion;
            selected = 0;
            if (!preserveScrollOnDisabledAction)
                SetScrollImmediate(0);
            if (prompt != null && !farmQuestion)
                selected = Math.Max(0, entries.FindIndex(e => e.Key == "cancel"));
            else if (Filtering && !EditingEnemy && groupPage.Length > 0 && entries.Count > gridStart)
                selected = Math.Max(gridStart, entries.FindIndex(gridStart, e => e.Active));
            else if (Page == "routes" && routeManageActive)
            {
                selected = SelectDefaultRouteManageFocus();
                SetScrollRaw(Math.Max(0, managedReturnScroll));
            }
            else if (Page == "routes" && routesGridStart < routesFooterStart)
            {
                // 路线列表优先聚焦当前导航路线，其次第一条可用路线，再其次第一条损坏路线。
                int activeIdx = entries.FindIndex(routesGridStart, routesFooterStart - routesGridStart, e => e.Active && e.Enabled);
                int firstEnabled = entries.FindIndex(routesGridStart, routesFooterStart - routesGridStart, e => e.Enabled);
                selected = activeIdx >= 0 ? activeIdx : firstEnabled >= 0 ? firstEnabled : routesGridStart;
            }
            else if (Page == "routes")
            {
                // 空合集首次进入或聚焦重置：优先落到当前激活合集（保证可见），绝不盲落到溢出隐藏的第 0 项。
                int activeCol = entries.FindIndex(0, routesGridStart, e => e.Active && e.Enabled);
                int handIdx = entries.FindIndex(routesFooterStart, e => e.Key == "page:hand" && e.Enabled);
                selected = activeCol >= 0 ? activeCol : handIdx >= 0 ? handIdx : Math.Max(0, entries.FindIndex(e => e.Enabled));
            }
            else
                selected = Math.Max(0, entries.FindIndex(e => e.Enabled));
        }
        else selected = retained;

        SyncFocusedRouteActions();
        // 特殊命中编号（如卡片「⋯」100000+i）不直接索引 entries，防止按住刷新时越界崩溃。
        if (pressed is { } key && (At(pressedIndex) != key ||
            (pressedIndex >= 0 && pressedIndex < entries.Count && !entries[pressedIndex].Enabled)))
            pressed = null;
        int postModalBase = prompt != null || returnFailed ? 0 : routesFooterStart;
        string postModalKeys = postModalBase >= 0 && postModalBase <= entries.Count
            ? string.Join("|", entries.Skip(postModalBase).Select(e => e.Key)) : "";
        // 同步校验底栏起始索引与按钮键序列一致，防止异步增删卡片导致 modalFocusCur 索引错位（P2-B）。
        preserveFocusMotionOnLayoutPass = !reset && !restore.HasValue && focusSliding && ShowFocusVisual &&
            preRenderSurface == MorphSurfaceId() && preRenderKey == entries.ElementAtOrDefault(selected)?.Key &&
            preModalBase == postModalBase && preModalKeys == postModalKeys &&
            preSlotSnapshot.W > 0;
        preRenderFocusSlot = preSlotSnapshot;
        layoutDirty = true;
        try { LayoutForGame(); }
        finally { preserveFocusMotionOnLayoutPass = false; }
    }

    private IEnumerable<MapFilterGroup> Groups(string group) => group switch
    {
        "characters" => filters.Catalog.CharacterGroups,
        "weapons" => filters.Catalog.WeaponGroups,
        _ => filters.Catalog.Categories
    };

    private void RenderFilter()
    {
        if (loaded is null)
        {
            var selection = loadFilters();
            byId = selection.Rows.ToDictionary(r => r.Id, StringComparer.Ordinal);
            category = selection.Catalog.Categories.FirstOrDefault(g => g.Name == "收集物");
            loaded = selection;
            selection.Changed += FilterChanged;
        }
        // 在目录或勾选变更时预先统计一次已选数，避免顶栏每帧重复遍历全量 602 项。
        int enabledCount = 0;
        foreach (var row in filters.Rows)
            if (row.IsEnabled) enabledCount++;
        cachedFilterEnabledCount = enabledCount;
        cachedFilterTotalCount = filters.Rows.Count;
        title = filters.L(GameToolPages.Title("filter"), "Point filter");
        var isPreset = mode is "characters" or "weapons";
        var text = query.Trim();
        var groups = isPreset ? Groups(mode).Where(g => g.Matches(text)).ToArray() : [];
        if (isPreset && (category == null || !groups.Contains(category))) category = groups.FirstOrDefault();
        var items = category?.Items ?? (isPreset ? [] : filters.Catalog.Items);
        bool preset = isPreset && category != null && text.Length > 0 &&
            (category.Name.Contains(text, StringComparison.OrdinalIgnoreCase) ||
             GameText.InEnglish(category.Name).Contains(text, StringComparison.OrdinalIgnoreCase) ||
             category.Acronym.Contains(text, StringComparison.OrdinalIgnoreCase));
        bool enemy = category?.Key == EnemyFilter.CategoryKey && filters.Catalog.EnemyOptions.Count > 0;
        var candidates = items.Where(i => (preset || i.Matches(text)) && (!selectedOnly || byId[i.Id].IsEnabled));
        string enemyTitle = filters.L("声骸与敌人筛选", "Echo & enemy filters");
        if (EditingEnemy && enemyDraft != null)
        {
            title = enemyTitle;
            gridStart = 0;
            foreach (var option in filters.Catalog.EnemyOptions)
                entries.Add(new("facet:" + option.Key, option.Label(filters.English), Active: enemyDraft.Contains(option), Icon: option.Icon));
            int count = candidates.Count(enemyDraft.Matches);
            entries.Add(new("resetEnemy", filters.L("长按重置条件", "Hold to reset")));
            entries.Add(new("applyEnemy", filters.L($"应用筛选（{count} 种）", $"Apply ({count})"), Active: true, Primary: true));
            return;
        }
        if (enemy) candidates = candidates.Where(enemyFilter.Matches);
        visibleIds = candidates.Select(i => i.Id).ToList();
        subtitle = filters.Summary(visibleIds.Count);
        string label = mode switch
        {
            "characters" => filters.Characters,
            "weapons" => filters.Weapons,
            _ => category == null ? filters.AllCategories : filters.CategoryLabel(category.Name)
        };
        entries.Add(new("categories", label));
        if (enemy)
            entries.Add(new("enemy", filters.L("声骸筛选", "Echo filter") + (enemyFilter.Count > 0 ? $" · {enemyFilter.Count}" : ""), Active: enemyFilter.Count > 0));
        if (isPreset) entries.Add(new("preset", category?.DisplayName ?? UiText.Get("无匹配预设"), "", groups.Length > 0, false, category?.IconPath));
        entries.Add(new("selected", filters.SelectedOnly, "", true, selectedOnly));
        entries.Add(new("gapFill", filters.L("查漏补缺", "Gap-fill"), "", true, state.GapFillModeEnabled));
        if (enemy && enemyFilter.Count > 0)
        {
            foreach (var option in filters.Catalog.EnemyOptions.Where(enemyFilter.Contains))
                entries.Add(new("remove:" + option.Key, option.Label(filters.English) + " ×"));
            if (enemyFilter.Count > 1) entries.Add(new("clearEnemy", filters.L("清空条件", "Clear filters")));
        }
        entries.Add(new("enable", filters.EnableResults, "", visibleIds.Any(id => !byId[id].IsEnabled)));
        entries.Add(new("disable", filters.DisableResults, "", visibleIds.Any(id => byId[id].IsEnabled)));
        if (filters.CatalogWarning.Length > 0) entries.Add(new("warning", UiText.Get("目录提示")));
        if (filters.CanRetrySync) entries.Add(new("retry", filters.L("重试同步", "Retry sync")));
        entries.Add(new("search", SearchHint));
        if (query.Length > 0) entries.Add(new("clear-search", "×"));
        gridStart = entries.Count;
        if (groupPage == "categories")
        {
            entries.Add(new("all", filters.AllCategories, "", true, category == null && !isPreset));
            foreach (var group in Groups("categories"))
                entries.Add(new("group:" + group.Key, filters.CategoryLabel(group.Name), "", true, category == group));
            if (filters.Catalog.CharacterGroups.Count > 0) entries.Add(new("characters", filters.Characters, "", true, mode == "characters"));
            if (filters.Catalog.WeaponGroups.Count > 0) entries.Add(new("weapons", filters.Weapons, "", true, mode == "weapons"));
        }
        else if (groupPage == "preset")
        {
            foreach (var group in groups)
                entries.Add(new("group:" + group.Key, group.DisplayName, "", true, category == group, group.IconPath));
        }
        else foreach (var id in visibleIds)
        {
            var row = byId[id];
            entries.Add(new("item:" + id, row.Name, "", true, row.IsEnabled, row.Item.IconPath));
        }
    }

    private void Select(int index)
    {
        if (!inLayoutPass && heightMorphing) CancelHeightMorph(true);
        int prevSelected = selected;
        int prevScroll = scroll;
        Slot prevSlot = prevSelected >= 0 && prevSelected < slots.Length ? Visible(slots[prevSelected]) : default;
        selected = Math.Clamp(index, 0, Math.Max(0, entries.Count - 1));
        SyncFocusedRouteActions();
        if (selected < slots.Length)
        {
            var slot = slots[selected];
            if (!ShowFocusVisual)
            {
                // 纯键鼠指针模式下（点击边缘半露卡片、点击置顶工具栏按钮或同页异步刷新）均保持当前视口位置并仅钳位边界，
                // 彻底杜绝点击半露卡片时卡片从鼠标下方跳走，或点击筛选工具按钮时列表弹回顶部。
                ClampScrollToRange();
            }
            else if (slot.Pinned)
            {
                // 弹窗按钮虽为置顶，但弹窗正文允许独立上下滚动，切焦点绝不清空弹窗正文滚动位置。
                if (!EditingEnemy && Page != "routes" && prompt == null && !returnFailed)
                    SetScrollImmediate(0);
            }
            else
            {
                int nextScroll = scroll;
                if (slot.Y + slot.H - nextScroll > limit) nextScroll = slot.Y + slot.H - limit;
                if (slot.Y - nextScroll < clipTop) nextScroll = slot.Y - clipTop;
                SetScrollImmediate(nextScroll);
            }
            var nextSlot = Visible(slots[selected]);
            // 仅在手柄/键盘可见焦点模式下、同屏未发生翻行滚屏且同页同层切换时触发焦框滑移/过渡；
            // 交互期边界重复按方向键，或同页同尺寸同几何异步刷新时保留正在运行的平滑过渡（P2-B）；其余情况清零动画。
            if ((!inLayoutPass || preserveFocusMotionOnLayoutPass) && ShowFocusVisual && prevSelected == selected && prevScroll == scroll && focusSliding)
            {
                // 保持当前动画连续运行至结束
            }
            else if (ShowFocusVisual && prevScroll == scroll &&
                prevSelected != selected && prevSlot.W > 0 && nextSlot.W > 0 &&
                prevSlot.Pinned == nextSlot.Pinned && !layoutDirty &&
                IsWindowVisible(Handle) && !IsAnimating && AnimationsEnabled())
            {
                StartFocusSlide(prevSelected, prevSlot, nextSlot);
            }
            else
            {
                ClearFocusMotion();
            }
            PlaceEditor();
        }
        Draw();
    }

    private int FirstEnabled(Func<ToolEntry, bool> match)
    {
        for (int i = 0; i < entries.Count; i++)
            if (entries[i].Enabled && slots[i].W > 0 && match(entries[i])) return i;
        return -1;
    }

    private int LastEnabled(Func<ToolEntry, bool> match)
    {
        for (int i = entries.Count - 1; i >= 0; i--)
            if (entries[i].Enabled && slots[i].W > 0 && match(entries[i])) return i;
        return -1;
    }

    private int Neighbor(GamepadAction action)
    {
        if (selected >= slots.Length || entries.Count == 0) return selected;
        int delta = action is GamepadAction.Left or GamepadAction.Up ? -1 : 1;
        bool horizontal = action is GamepadAction.Left or GamepadAction.Right;

        // 确认弹窗与返回失败模态：左右切换按钮，上下仅在长文本可滚时滚动说明正文，绝不误切到破坏性按钮。
        if (prompt != null || returnFailed)
        {
            if (!horizontal)
            {
                if (maxScroll > 0)
                {
                    SetScrollImmediate(scroll + delta * 36);
                    Draw();
                }
                return selected;
            }
            for (int i = selected + delta; i >= 0 && i < entries.Count; i += delta)
                if (entries[i].Enabled && slots[i].W > 0) return i;
            return selected;
        }

        int Step(int start, int count)
        {
            var centers = new (double, double)[entries.Count];
            for (int i = 0; i < entries.Count; i++)
            {
                bool ok = i >= start && i < start + count &&
                    (i == selected || slots[i].W > 0 && entries[i].Enabled);
                centers[i] = ok ? (slots[i].X + slots[i].W / 2.0, slots[i].Y + slots[i].H / 2.0) : (double.NaN, double.NaN);
            }
            return GamepadDirectionSelection.InRows(centers, action, selected, ref preferredX);
        }

        // 选点规划 / 当前导航 / 手绘工作台：按实际几何方向处理中间主轨与 CTA 区衔接，避免宽窄屏方向倒置及误落破坏性按钮。
        if (Page is "route" or "nav" or "hand" && CanvasTool == "pan" && !returnFailed)
        {
            static bool IsCta(string k) => k is "activate" or "generate" or "replan" or "stop" or "handCommit" or "handDiscard";
            static bool IsFooter(string k) => k is "undo" or "clear" or "end" or "farm";
            static bool IsHeader(string k) => k == "autoReplan";

            var allCtas = Enumerable.Range(0, entries.Count).Where(i => IsCta(entries[i].Key) && slots[i].W > 0).ToArray();
            var enabledCtas = allCtas.Where(i => entries[i].Enabled).ToArray();
            bool ctaHorizontal = allCtas.Length >= 2 && Math.Abs(slots[allCtas[0]].Y - slots[allCtas[1]].Y) <= 4;

            string curKey = entries[selected].Key;
            bool inCta = IsCta(curKey);
            bool inFooter = IsFooter(curKey);
            bool inHeader = IsHeader(curKey);
            bool inMain = !inCta && !inFooter && !inHeader;

            if (horizontal)
            {
                if (inMain)
                {
                    int next = Step(0, entries.Count);
                    if (next != selected && !IsCta(entries[next].Key) && !IsFooter(entries[next].Key) && !IsHeader(entries[next].Key))
                        return next;
                    if (action == GamepadAction.Right && !ctaHorizontal)
                    {
                        // 右移跨区只自动落到非破坏性主 CTA；handCommit/replan 禁用时绝不自动跳进 handDiscard/stop。
                        int safeCta = FirstEnabled(e => IsCta(e.Key) && !e.Destructive);
                        if (safeCta >= 0) return safeCta;
                    }
                    return selected;
                }
                if (inCta)
                {
                    if (ctaHorizontal)
                    {
                        int pos = Array.IndexOf(enabledCtas, selected);
                        if (pos >= 0 && pos + delta >= 0 && pos + delta < enabledCtas.Length)
                            return enabledCtas[pos + delta];
                        return selected;
                    }
                    if (action == GamepadAction.Left)
                    {
                        int railEnd = LastEnabled(e => !IsCta(e.Key) && !IsFooter(e.Key) && !IsHeader(e.Key));
                        if (railEnd >= 0) return railEnd;
                    }
                    return selected;
                }
                if (inFooter)
                {
                    int best = selected;
                    for (int i = selected + delta; i >= 0 && i < entries.Count; i += delta)
                        if (IsFooter(entries[i].Key) && entries[i].Enabled && slots[i].W > 0) { best = i; break; }
                    // 导航页宽屏当重新规划禁用时，从底栏最右按右可有意到达退出导航，保证可达且不误触。
                    if (best == selected && action == GamepadAction.Right && !ctaHorizontal && Page == "nav")
                    {
                        int stopIdx = FirstEnabled(e => e.Key == "stop");
                        if (stopIdx >= 0) return stopIdx;
                    }
                    return best;
                }
                return selected;
            }

            // 垂直方向：顶栏实时规划 ↔ 中区（主轨/CTA） ↔ 沉降底座
            if (inCta)
            {
                if (ctaHorizontal)
                {
                    if (action == GamepadAction.Down)
                    {
                        int foot = FirstEnabled(e => IsFooter(e.Key));
                        return foot >= 0 ? foot : selected;
                    }
                    int rail = LastEnabled(e => !IsCta(e.Key) && !IsFooter(e.Key) && !IsHeader(e.Key));
                    if (rail >= 0) return rail;
                    // 窄屏导航页全部主轨禁用（如导航已完成）时，向上回退至顶栏实时规划开关，防止不可达。
                    int hdrFallback = FirstEnabled(e => IsHeader(e.Key));
                    return hdrFallback >= 0 ? hdrFallback : selected;
                }
                int pos = Array.IndexOf(enabledCtas, selected);
                if (action == GamepadAction.Down)
                {
                    if (pos >= 0 && pos + 1 < enabledCtas.Length) return enabledCtas[pos + 1];
                    int foot = LastEnabled(e => IsFooter(e.Key));
                    return foot >= 0 ? foot : selected;
                }
                if (pos > 0) return enabledCtas[pos - 1];
                int hdr = FirstEnabled(e => IsHeader(e.Key));
                return hdr >= 0 ? hdr : selected;
            }
            if (inHeader)
            {
                if (action == GamepadAction.Down)
                {
                    int cta = FirstEnabled(e => IsCta(e.Key) && !e.Destructive);
                    if (cta >= 0) return cta;
                    int main = LastEnabled(e => !IsCta(e.Key) && !IsFooter(e.Key) && !IsHeader(e.Key));
                    if (main >= 0) return main;
                }
                return selected;
            }
            if (inFooter)
            {
                if (action == GamepadAction.Up)
                {
                    if (ctaHorizontal && enabledCtas.Length > 0)
                    {
                        int safeCta = FirstEnabled(e => IsCta(e.Key) && !e.Destructive);
                        return safeCta >= 0 ? safeCta : enabledCtas[0];
                    }
                    // 返回水平距离最近的主区按钮
                    double cx = slots[selected].X + slots[selected].W / 2.0;
                    int best = selected; double dist = double.PositiveInfinity;
                    for (int i = 0; i < entries.Count; i++)
                    {
                        if (IsFooter(entries[i].Key) || IsHeader(entries[i].Key) || !entries[i].Enabled || slots[i].W <= 0) continue;
                        double d = Math.Abs(slots[i].X + slots[i].W / 2.0 - cx);
                        if (d < dist) { dist = d; best = i; }
                    }
                    return best;
                }
                return selected;
            }
            // 中间主轨垂直移动
            int inRail = Step(0, entries.Count);
            if (inRail != selected && !IsCta(entries[inRail].Key) && !IsFooter(entries[inRail].Key) && !IsHeader(entries[inRail].Key))
                return inRail;
            if (action == GamepadAction.Down)
            {
                if (ctaHorizontal && enabledCtas.Length > 0)
                {
                    int safeCta = FirstEnabled(e => IsCta(e.Key) && !e.Destructive);
                    return safeCta >= 0 ? safeCta : enabledCtas[0];
                }
                int foot = FirstEnabled(e => IsFooter(e.Key));
                if (foot >= 0) return foot;
                // 手绘工作台宽屏当保存禁用时，按「下」可有意进入底层的「放弃这次手绘」（并受二次确认保护）。
                if (Page == "hand")
                {
                    int discard = FirstEnabled(e => e.Key == "handDiscard");
                    if (discard >= 0) return discard;
                }
                return selected;
            }
            int topHdr = FirstEnabled(e => IsHeader(e.Key));
            return topHdr >= 0 ? topHdr : selected;
        }

        // 路线列表页：管理锁定态固定在底栏操作区；浏览态支持单行合集条 ↔ 双列卡片（含损坏卡聚焦）↔ 底栏。
        if (Page == "routes" && CanvasTool == "pan" && !returnFailed)
        {
            if (routeManageActive)
            {
                if (!horizontal) return selected;
                // 若鼠标操作导致逻辑焦点短暂落出管理底栏，左右键自动拉回管理底栏默认焦点。
                if (selected < routesFooterStart)
                    return SelectDefaultRouteManageFocus();
                for (int i = selected + delta; i >= routesFooterStart && i < entries.Count; i += delta)
                    if (entries[i].Enabled && slots[i].W > 0) return i;
                return selected;
            }
            int gridCount = routesFooterStart - routesGridStart;
            if (selected < routesGridStart)
            {
                if (horizontal) return Step(0, routesGridStart);
                if (action == GamepadAction.Down)
                {
                    if (gridCount > 0)
                    {
                        preferredColumn = 0;
                        return routesGridStart;
                    }
                    for (int i = routesFooterStart; i < entries.Count; i++)
                        if (entries[i].Enabled && slots[i].W > 0) return i;
                    return selected;
                }
                return selected;
            }
            if (selected < routesFooterStart)
            {
                int rel = selected - routesGridStart;
                int next = GamepadDirectionSelection.InGrid(rel, gridCount, routesColumns, action, ref preferredColumn);
                if (next < 0)
                {
                    for (int i = 0; i < routesGridStart; i++)
                        if (entries[i].Active && entries[i].Enabled && slots[i].W > 0) return i;
                    for (int i = 0; i < routesGridStart; i++)
                        if (entries[i].Enabled && slots[i].W > 0) return i;
                    return 0;
                }
                if (action == GamepadAction.Down && next == rel)
                {
                    for (int i = routesFooterStart; i < entries.Count; i++)
                        if (entries[i].Enabled && slots[i].W > 0) return i;
                    return selected;
                }
                // 允许损坏路线卡接收聚焦以便按 X 进入管理删除，不因损坏卡卡死方向导航。
                return routesGridStart + next;
            }
            // 底栏操作区
            if (horizontal)
            {
                for (int i = selected + delta; i >= routesFooterStart && i < entries.Count; i += delta)
                    if (entries[i].Enabled && slots[i].W > 0) return i;
                return selected;
            }
            if (action == GamepadAction.Up)
            {
                if (gridCount > 0)
                {
                    int focused = entries.FindIndex(routesGridStart, gridCount, e => e.Key == "switch:" + focusedRouteId);
                    if (focused >= 0) return focused;
                    return routesFooterStart - 1;
                }
                for (int i = 0; i < routesGridStart; i++)
                    if (entries[i].Enabled && slots[i].W > 0) return i;
                return selected;
            }
            return selected;
        }

        if (!Filtering) return Step(0, entries.Count);

        if (EditingEnemy)
        {
            int footer = entries.Count - 2;
            if (selected >= footer)
            {
                if (horizontal) return Math.Clamp(selected + delta, footer, footer + 1);
                return delta < 0 && footer > 0 ? Math.Clamp(enemyReturn, 0, footer - 1) : selected;
            }
            int next = Step(0, footer);
            if (action != GamepadAction.Down || next != selected) return next;
            enemyReturn = selected;
            return footer + 1;
        }
        if (groupPage.Length > 0)
            return horizontal ? selected : Math.Clamp(selected + delta, Math.Min(gridStart, entries.Count - 1), entries.Count - 1);
        if (selected >= gridStart)
        {
            int next = GamepadDirectionSelection.InGrid(selected - gridStart, entries.Count - gridStart,
                columns, action, ref preferredColumn);
            return next < 0 ? Math.Max(0, entries.FindIndex(e => e.Key == gridReturn && e.Enabled)) : gridStart + next;
        }
        int toolbar = Step(0, gridStart);
        if (action != GamepadAction.Down || entries.Count <= gridStart) return toolbar;
        // 只要工具栏下一行还有可聚焦控件（含换行后的全部禁用、清空条件等），先沿工具栏下移，绝不跳过造成不可达。
        if (toolbar != selected) return toolbar;
        gridReturn = entries[selected].Key;
        preferredColumn = -1;
        preferredX = null;
        return gridStart;
    }

    private Task CycleTabAsync(int step)
    {
        if (prompt != null || returnFailed || CanvasTool != "pan" || EditingEnemy || groupPage.Length > 0 || Page == "hand")
            return Task.CompletedTask;
        var tabs = GameToolPages.VisibleTabs(state);
        if (tabs.Length <= 1) return Task.CompletedTask;
        int current = Array.IndexOf(tabs, Page);
        if (current < 0) current = 0;
        int next = (current + step + tabs.Length) % tabs.Length;
        return InvokeAsync("page:" + tabs[next]);
    }

    private Task CycleCollectionAsync(int step)
    {
        if (prompt != null || returnFailed || CanvasTool != "pan" || Page != "routes" ||
            routeManageActive || state.Collections.Length <= 1)
            return Task.CompletedTask;
        int current = Array.FindIndex(state.Collections, c => c.Id == state.CurrentCollection);
        if (current < 0) current = 0;
        int next = (current + step + state.Collections.Length) % state.Collections.Length;
        return InvokeAsync("collection:" + state.Collections[next].Id);
    }

    // 当鼠标接管隐藏焦点或滚动惯性使当前焦点卡片离开可视视口时，A / Enter 提交前统一做安全校验（P1-A）：
    // 1) 任何非置顶条目若已滚出视口（即使 wasFocusVisible 为真），立刻停稳滚轮惯性、拉回视口内可见项并阻止提交；
    // 2) 隐藏焦点下绝不静默提交任何非刷怪确认动作（删除、重置状态、放弃手绘）或破坏性按钮。
    private bool AbsorbBlindAcceptIfUnsafe(bool wasFocusVisible, int priorHover)
    {
        if (prompt == null && !returnFailed && selected >= 0 && selected < slots.Length &&
            !slots[selected].Pinned && !IsSlotVisiblyInViewport(selected))
        {
            SetScrollImmediate(scroll);
            int start = Page == "routes" ? routesGridStart : Filtering ? gridStart : 0;
            int end = Page == "routes" ? routesFooterStart : entries.Count;
            for (int i = start; i < end && i < slots.Length; i++)
            {
                if (IsSlotVisiblyInViewport(i) && (entries[i].Enabled || IsFocusableRouteCard(i)))
                {
                    selected = i;
                    SyncFocusedRouteActions();
                    break;
                }
            }
            ClearFocusMotion();
            Draw();
            return true;
        }
        if (wasFocusVisible) return false;
        if (prompt != null)
        {
            bool hiddenConfirm = !farmQuestion && entries.ElementAtOrDefault(selected)?.Key == "yes";
            bool hoverDisagrees = priorHover >= 0 && priorHover < entries.Count && priorHover != selected;
            if (hiddenConfirm || hoverDisagrees)
            {
                int safeIdx = !farmQuestion ? Math.Max(0, entries.FindIndex(e => e.Key == "cancel")) : 0;
                selected = safeIdx;
                ClearFocusMotion();
                Draw();
                return true;
            }
            return false;
        }
        if (entries.ElementAtOrDefault(selected) is { Destructive: true })
        {
            ClearFocusMotion();
            Draw();
            return true;
        }
        return false;
    }

    public Task HandleGamepadAsync(GamepadAction action)
    {
        if (IsClosed || !CanInteract && prompt == null) return Task.CompletedTask;
        // 文本框内按 B 先退出文本编辑，不直接关闭整个工具台。
        if (action == GamepadAction.Back && GetFocus() == edit)
        {
            SetFocus(Handle);
            Draw();
            return Task.CompletedTask;
        }
        bool wasFocusVisible = ShowFocusVisual;
        int priorHover = hover;
        bool switchedToPad = !usingPad;
        usingPad = true;
        keyboardFocus = false;
        AnchorCursorForGamepad();
        ClearHover();
        if (GetFocus() == edit) SetFocus(Handle);
        if (switchedToPad)
        {
            SyncInputModeLayout();
            Draw();
        }
        else if (!wasFocusVisible)
        {
            Draw();
        }
        switch (action)
        {
            case GamepadAction.ResetEnemyFilters when EditingEnemy: return InvokeAsync("resetEnemy");
            case GamepadAction.ApplyEnemyFilters when EditingEnemy: return InvokeAsync("applyEnemy");
            case GamepadAction.PreviousPage: return CycleTabAsync(-1);
            case GamepadAction.NextPage: return CycleTabAsync(1);
            case GamepadAction.PreviousSubPage: return CycleCollectionAsync(-1);
            case GamepadAction.NextSubPage: return CycleCollectionAsync(1);
            case GamepadAction.ToolsPrimary: return HandleToolsPrimaryAsync();
            case GamepadAction.ToolsSecondary: return HandleToolsSecondaryAsync();
            case GamepadAction.ToolsSecondaryHold:
                return CanHoldClear ? InvokeAsync("clear") : Task.CompletedTask;
            case GamepadAction.Back: return InvokeAsync("back");
            case GamepadAction.Accept:
                if (AbsorbBlindAcceptIfUnsafe(wasFocusVisible, priorHover)) return Task.CompletedTask;
                // 选点页「长按清空」在手柄态必须走 X 600ms 长按保护，禁止短按 A 绕过防误触。
                if (prompt == null && entries.ElementAtOrDefault(selected)?.Key == "clear")
                {
                    SetNotice(UiText.Get("请长按 X 清空全部已选点位"));
                    return Task.CompletedTask;
                }
                if (prompt == null && IsFocusableRouteCard(selected) && !entries[selected].Enabled)
                {
                    SetNotice(UiText.Get("该路线文件已损坏，请按 X 管理或删除"));
                    return Task.CompletedTask;
                }
                return InvokeAsync(entries.ElementAtOrDefault(selected)?.Key ?? "");
            case GamepadAction.Up when Page == "routes" && routeManageActive && prompt == null && !returnFailed:
                ExitRouteManage(restoreCard: true);
                return Task.CompletedTask;
            case GamepadAction.Down:
            case GamepadAction.Up:
            case GamepadAction.Left:
            case GamepadAction.Right:
                Select(Neighbor(action));
                break;
        }
        return Task.CompletedTask;
    }

    // 键盘方向键 / Enter / Esc 独立入口：显示可见焦点但保持键鼠态提示，绝不切出 Xbox/PS 手柄键帽。
    private Task HandleKeyboardActionAsync(GamepadAction action)
    {
        if (IsClosed || !CanInteract && prompt == null) return Task.CompletedTask;
        if (action == GamepadAction.Back && GetFocus() == edit)
        {
            SetFocus(Handle);
            Draw();
            return Task.CompletedTask;
        }
        bool wasFocusVisible = ShowFocusVisual;
        int priorHover = hover;
        bool switchedFromPad = usingPad;
        usingPad = false;
        keyboardFocus = true;
        ClearHover();
        if (GetFocus() == edit) SetFocus(Handle);
        if (switchedFromPad)
            SyncInputModeLayout();
        if (switchedFromPad || !wasFocusVisible)
            Draw();

        switch (action)
        {
            case GamepadAction.Back:
                return InvokeAsync("back");
            case GamepadAction.Accept:
                if (AbsorbBlindAcceptIfUnsafe(wasFocusVisible, priorHover)) return Task.CompletedTask;
                if (prompt == null && IsFocusableRouteCard(selected) && !entries[selected].Enabled)
                {
                    SetNotice(UiText.Get("该路线文件已损坏，请点卡片右上角「⋯」管理或删除"));
                    return Task.CompletedTask;
                }
                return InvokeAsync(entries.ElementAtOrDefault(selected)?.Key ?? "");
            case GamepadAction.Up when Page == "routes" && routeManageActive && prompt == null && !returnFailed:
                ExitRouteManage(restoreCard: true);
                return Task.CompletedTask;
            case GamepadAction.Down:
            case GamepadAction.Up:
            case GamepadAction.Left:
            case GamepadAction.Right:
                Select(Neighbor(action));
                break;
        }
        return Task.CompletedTask;
    }

    private Task HandleToolsPrimaryAsync()
    {
        if (prompt != null || returnFailed || CanvasTool != "pan") return Task.CompletedTask;
        if (Page == "route")
        {
            if (state.Preview is not null && !state.Computing) return InvokeAsync("activate");
            if (!state.Computing && state.Start.Valid && state.SelectedCount > 0) return InvokeAsync("generate");
            return Task.CompletedTask;
        }
        if (Page == "nav") return InvokeAsync("replan");
        if (Page == "routes" && !routeManageActive) return InvokeAsync("page:hand");
        if (Page == "hand") return InvokeAsync("handCommit");
        if (Filtering && !EditingEnemy && groupPage.Length == 0)
            return InvokeAsync(entries.Any(e => e.Key == "enemy") ? "enemy" : "categories");
        return Task.CompletedTask;
    }

    private Task HandleToolsSecondaryAsync()
    {
        if (prompt != null || returnFailed || CanvasTool != "pan") return Task.CompletedTask;
        if (Page == "route") return InvokeAsync("undo");
        if (Page == "nav") return InvokeAsync("farm");
        if (Page == "routes")
        {
            // 路线列表页 X：锁定当前可视聚焦路线并跳转到底栏管理区（再次按 X 退出回原卡）。
            if (routeManageActive)
            {
                ExitRouteManage(restoreCard: true);
                return Task.CompletedTask;
            }
            if (IsFocusableRouteCard(selected))
            {
                // 若原焦点卡已被滚轮滚出当前视口，先停稳惯性并落到视口内第一张可见卡片，禁止盲锁屏外路线。
                if (!IsSlotVisiblyInViewport(selected))
                {
                    SetScrollImmediate(scroll);
                    for (int i = routesGridStart; i < routesFooterStart; i++)
                    {
                        if (IsSlotVisiblyInViewport(i))
                        {
                            Select(i);
                            return Task.CompletedTask;
                        }
                    }
                    return Task.CompletedTask;
                }
                EnterRouteManage(entries[selected].Key[7..], selected, jumpFocusToFooter: true);
                return Task.CompletedTask;
            }
            if (ResolveFocusedRoute() is { } resolved)
            {
                int cardIdx = entries.FindIndex(routesGridStart, Math.Max(0, routesFooterStart - routesGridStart),
                    e => e.Key == "switch:" + resolved.Id);
                if (cardIdx >= 0 && !IsSlotVisiblyInViewport(cardIdx))
                {
                    // 非网格焦点（合集栏/底栏）触发 X 时若解析目标已滚出视口，与网格分支一致：先停稳并聚焦视口内首卡，不盲锁。
                    SetScrollImmediate(scroll);
                    for (int i = routesGridStart; i < routesFooterStart; i++)
                    {
                        if (IsSlotVisiblyInViewport(i))
                        {
                            Select(i);
                            return Task.CompletedTask;
                        }
                    }
                    return Task.CompletedTask;
                }
                EnterRouteManage(resolved.Id, cardIdx, jumpFocusToFooter: true);
                return Task.CompletedTask;
            }
            return Task.CompletedTask;
        }
        if (Page == "hand") return InvokeAsync("handUndo");
        if (Filtering && !EditingEnemy && groupPage.Length == 0) return InvokeAsync("selected");
        return Task.CompletedTask;
    }

    private async Task InvokeAsync(string key)
    {
        if (IsClosed || GetForegroundWindow() != Handle) return;
        if (prompt != null)
        {
            if (key is "yes" or "no" or "cancel" or "back" or "close")
                Answer(key == "yes" ? true : key == "no" ? false : null);
            return;
        }
        if (!CanInteract || key.Length == 0) return;

        bool isTabJump = key.StartsWith("page:", StringComparison.Ordinal);
        bool isManageEnter = key.StartsWith("manage:", StringComparison.Ordinal);
        bool isSubCycle = key is "sub:prev" or "sub:next";
        if (key is not ("close" or "back") && !isTabJump && !isManageEnter && !isSubCycle &&
            !(Filtering && (key is "characters" or "weapons" or "clear-search")) &&
            !entries.Any(e => e.Key == key && e.Enabled)) return;

        try
        {
            // 非切签/非返回操作在高度过渡尚未结束时先收口舞台；
            // 若动画期异步回刷改变了可见焦点或列表，则本次仅呈现最新内容，等待下一次明确确认，防误触未见目标。
            if (heightMorphing && !isTabJump && key is not ("close" or "back"))
            {
                bool targetChanged = heightMorphTargetChanged;
                CancelHeightMorph(true);
                if (targetChanged) return;
            }
            if (notice.Length > 0) SetNotice("");
            var picker = groupPage;
            if (EditingEnemy && enemyDraft != null)
            {
                switch (key)
                {
                    case "resetEnemy": enemyDraft.Clear(); Render(); return;
                    case "applyEnemy": enemyFilter = enemyDraft; break;
                    case "back": case "close": break;
                    default:
                        if (key.StartsWith("facet:", StringComparison.Ordinal))
                            enemyDraft.Toggle(filters.Catalog.EnemyOptions.First(o => o.Key == key[6..]));
                        Render();
                        return;
                }
                groupPage = "";
                enemyDraft = null;
                // 通过 restore 锚点在同一次 Render 内落焦到“声骸筛选”，避免额外 Select() 掐断 436→476 高度过渡。
                Render(restore: new FocusAnchor("enemy", -1, 0));
                return;
            }
            if (isManageEnter)
            {
                string manageId = key[7..];
                if (routeManageActive && managedRouteId == manageId) ExitRouteManage(restoreCard: true);
                else EnterRouteManage(manageId, -1, jumpFocusToFooter: ShowFocusVisual);
                return;
            }
            if (key == "sub:prev") { await CycleCollectionAsync(-1); return; }
            if (key == "sub:next") { await CycleCollectionAsync(1); return; }
            switch (key)
            {
                case "back" when Page == "routes" && routeManageActive:
                    ExitRouteManage(restoreCard: true);
                    return;
                case "editFocused":
                    // 保持管理锁至 handEdit 成功切入手绘页（ShowPage("hand") 统一清锁），避免命令失败留下无锁管理底栏。
                    if (CanEditFocusedRoute(out var editId))
                        await command("edit:" + editId);
                    return;
                case "deleteFocused":
                    if (CanDeleteFocusedRoute(out var delId)) await command("delete:" + delId);
                    return;
                case "resetDaily" when Page == "routes" && routeManageActive:
                    if (FindManagedRoute() is { } locked && CanResetRouteForManage(locked))
                        await command("resetDaily");
                    return;
                case "enemy": enemyDraft = enemyFilter.Copy(); groupPage = "enemy"; break;
                case "clearEnemy": enemyFilter.Clear(); groupPage = ""; break;
                case "back" when groupPage.Length > 0: groupPage = ""; break;
                case "categories":
                case "preset":
                    if (groupPage == key)
                    {
                        groupPage = "";
                        Render(restore: new FocusAnchor(key, -1, prePickerScroll));
                        return;
                    }
                    if (groupPage.Length == 0) prePickerScroll = scroll;
                    groupPage = key;
                    break;
                case "characters": case "weapons": mode = key; category = null; groupPage = ""; break;
                case "all": category = null; groupPage = mode = ""; break;
                case "search": ActivateEditor(); return;
                case "retry": filters.RetrySynchronization(); return;
                case "warning": SetNotice(filters.CatalogWarning); return;
                case "clear-search": query = ""; break;
                case "selected": groupPage = ""; selectedOnly = !selectedOnly; break;
                case "enable":
                case "disable":
                    if (!filters.SetEnabled(visibleIds, key == "enable")) SetNotice(filters.Message);
                    return;
                default:
                    if (key.StartsWith("remove:", StringComparison.Ordinal))
                    {
                        enemyFilter.Toggle(filters.Catalog.EnemyOptions.First(o => o.Key == key[7..]));
                        groupPage = "";
                        break;
                    }
                    if (key.StartsWith("item:", StringComparison.Ordinal))
                    {
                        var row = byId[key[5..]];
                        if (!filters.SetEnabled([row.Id], !row.IsEnabled)) SetNotice(filters.Message);
                        return;
                    }
                    if (key.StartsWith("group:", StringComparison.Ordinal))
                    {
                        if (groupPage == "categories") mode = "";
                        category = Groups(mode).First(g => g.Key == key[6..]);
                        groupPage = "";
                        break;
                    }
                    if (Page == "routes" && routeManageActive &&
                        (key.StartsWith("switch:", StringComparison.Ordinal) || key.StartsWith("collection:", StringComparison.Ordinal)))
                    {
                        // 解锁管理态与重建浏览态底栏原子同步，即使后续核心命令超时或失败也绝不残留无锁管理底栏（P1-D）。
                        ClearRouteManage();
                        Render();
                    }
                    await command(key);
                    return;
            }
            if (Filtering && picker.Length > 0 && groupPage.Length == 0 &&
                (key == "back" || key.StartsWith("group:") || key is "characters" or "weapons" or "all"))
                Render(restore: new FocusAnchor(picker, -1, key == "back" ? prePickerScroll : 0));
            else
                Render(key != "selected");
        }
        catch (Exception error)
        {
            SetNotice(UiText.Get("操作未完成，") + error.Message);
            core.ReportGamepadDiagnostic("game-tools-ui", error.GetType().Name);
        }
    }
}
