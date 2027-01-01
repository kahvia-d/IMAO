using IMao_WinUI.Core.Helpers;
using IMao_WinUI.Models;
#if !GAME_SERVICES
using Microsoft.UI.Dispatching;
#endif
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text.Json;

namespace IMao_WinUI.Services;

// Lifetime belongs to the visible tools window, never to an XInput device.
public sealed class MapToolsController : IMapToolsController, IDisposable
{
    private readonly CoreHostService core;
#if !GAME_SERVICES
    private readonly MarkerGuideCoordinator guides;
    private readonly FilterSelectionService filters;
#else
    // A toolbar or route event alone does not need the item catalog.
    private readonly Func<FilterSelectionService> loadFilters;
    private FilterSelectionService? loaded;
    private FilterSelectionService filters
    {
        get
        {
            if (loaded is null)
            {
                loaded=loadFilters();
                loaded.SelectionChanged+=OnFilterChanged;
            }
            return loaded;
        }
    }
    internal string LastPage => lastPage;
    internal void RefreshPadHints() => (window as GameToolsWindow)?.RefreshPadHints();
    internal bool CanRetire => !NeedsShell && !RouteFilterActive && !querying && !sending && !commandBusy &&
        !core.RoutePlanning.HandDrawnActive && !core.RoutePlanning.HandDrawnPending &&
        (core.RoutePlanning.Active is null || core.RoutePlanning.NavigationStatus=="finished");
#endif
#if !GAME_SERVICES
    private readonly DispatcherQueueTimer? timer;
#endif
    private readonly GamepadInputInterpreter navigation = new();
    private EnemyPadFeedback enemyFeedback;
    private long feedbackUntil;
    private readonly LinkedList<(GamepadSample Sample, long At)> samples = new();
    private readonly SemaphoreSlim transport = new(1, 1);
    private IMapToolsSurface? window;
    private CancellationTokenSource? sessionCancellation;
    private GamepadWindowIdentity gameIdentity;
    private JsonElement runtime;
    private ulong sessionId, resultRevision, sequence, layoutRevision;
    private long generation, lastUpdate, lastSampleAt, handoffAt;
    private bool opening, closing, returnFailed, handoff, querying, sending, commandBusy, disposed;
    private bool geometryDirty;
    private bool controllerConnected, canvasControllerOwned;
    private GamepadSample previous;
    private string profile = "";
    /// <summary>
    /// The filter the player had before a route narrowed it, kept in memory only: applying a route
    /// is allowed to change what is drawn, but it must be possible to put it back.
    /// </summary>
    /// <summary>The route whose navigation is currently borrowing the map filter. Empty means none.</summary>
    private string loanedRouteId = "";
    /// <summary>What the map is currently narrowed to, for the list to show. Empty means "not narrowed".</summary>
    private string FilteredRouteName = "";
    private int FilteredKindCount;
    /// <summary>True while a navigation is borrowing the filter, so the list can say so.</summary>
    public bool RouteFilterActive => loanedRouteId.Length > 0;
    /// <summary>
    /// The page the tool window was last showing. Collapsing the window to its ball and opening it
    /// again should land where the player left off — walking back through the outer menu every time
    /// is exactly the annoyance this avoids. The canvas tool is deliberately not remembered.
    /// </summary>
    private string lastPage = "route";
    internal bool NeedsShell => opening || closing || window is not null || handoff;
    public bool IsOpen => window is not null;
    public bool IsReturning => closing;
    public bool ReturnFailed => returnFailed;
    public bool BlocksGuideInput => window is not null && !handoff;
    public event Action<string>? StatusChanged;
    public event Action? Ended;

#if GAME_SERVICES
    internal MapToolsController(CoreHostService core, FilterSelectionService filters)
        : this(core, () => filters, "route") { _ = this.filters; }
    internal MapToolsController(CoreHostService core, Func<FilterSelectionService> loadFilters, string page)
    {
        this.core=core; this.loadFilters=loadFilters; lastPage=NormalizePage(page);
#else
    public MapToolsController(CoreHostService core, MarkerGuideCoordinator guides, FilterSelectionService filters)
    {
        this.core = core; this.guides = guides; this.filters = filters;
#endif
        // A loan can outlive the process that took it: the narrowed filter was saved. Re-adopting it
        // means the route restored from disk gives its map back when that navigation ends, instead of
        // leaving the player with a filtered map they never chose.
        if (RouteFilterSnapshot.Load() is { } outstanding)
        {
            loanedRouteId = outstanding.RouteId;
            FilteredRouteName = "";
            FilteredKindCount = 0;
        }
        core.MarkerEvent += OnMarkerEvent;
        core.RoutePlanningChanged += OnRouteChanged;
        core.PropertyChanged += OnCoreChanged;
#if GAME_SERVICES
    }
    private IMapToolsSurface CreateSurface() => new GameToolsWindow(()=>filters, core, CommandAsync, NormalizePage(lastPage));
#else
        filters.SelectionChanged += OnFilterChanged;
        timer = DispatcherQueue.GetForCurrentThread().CreateTimer();
        timer.Interval = TimeSpan.FromMilliseconds(50);
        timer.Tick += OnTimer;
        timer.Start();
    }

    private IMapToolsSurface CreateSurface()
    {
        // 桌面模式与轻量后台统一使用原生轻量黑曜石 GameToolsWindow，彻底消除 WinUI 局内双端漂移
        var view = new GameToolsWindow(() => filters, core, CommandAsync, NormalizePage(lastPage), guides.FormatGamepadButtons);
        view.Closed += () => { if (ReferenceEquals(window, view)) _ = RetireAsync(); };
        return view;
    }

#endif
    private static string NormalizePage(string page) =>
        page is "route" or "nav" or "routes" or "filter" or "hand" ? page : "route";
    private void Report(string message)
    { StatusChanged?.Invoke(message); window?.SetNotice(message); }

    private async void OnMarkerEvent(object? sender, JsonElement value)
    {
        try
        {
            switch (Text(value, "type"))
            {
                case "markerMapToolsRequested": await OpenAsync(value); break;
                case "markerMapToolsCanvasChanged":
                    ApplyNativeState(value.TryGetProperty("data", out var data) ? data : value); break;
                case "markerMapToolsDismissRequested":
                    if (Text(value, "profileId") == profile && Number(value, "sessionId") == sessionId)
                        await CloseAsync(UiText.Get("已返回路线规划"), true);
                    break;
            }
        }
        catch (Exception e) { core.ReportGamepadDiagnostic("map-tools-event-failed", e.Message); }
    }

    private void OnRouteChanged(object? sender, RoutePlanningState value)
    {
        SynchronizeRouteFilter(value);
        window?.RenderRoute(value);
        window?.RenderRoutes(value, RouteFilterActive, FilteredRouteName, FilteredKindCount);
    }
    private string filterProfile = "";
    private string appliedFilterSignature = "";
    private void SynchronizeRouteFilter(RoutePlanningState value)
    {
        if (filterProfile.Length > 0 && filterProfile != value.ProfileId)
        {
            if (!EndRouteFilterLoan(UiText.Get("档案已变化，恢复点位筛选"))) return;
            appliedFilterSignature = "";
        }
        filterProfile = value.ProfileId;
        var active = value.Active;
        if (active is null || value.NavigationStatus == "finished")
        {
            EndRouteFilterLoan(UiText.Get("路线导航已结束，恢复了导航前的点位筛选"));
            appliedFilterSignature = "";
            return;
        }
        if (value.NavigationStatus == "paused") return;
        var kinds = active.FilterByRoute ? active.Stops
            .Where(p => p.StopKind != "free" && !string.IsNullOrWhiteSpace(p.NameId))
            .Select(p => p.NameId).Distinct().ToArray() : [];
        var signature = active.Id + "|" + string.Join("|", kinds);
        if (signature == appliedFilterSignature) return;
        if (kinds.Length == 0)
        {
            // A free-only route keeps the first loan but shows the original map.
            if (RouteFilterSnapshot.Load() is { } loan)
            {
                if (!RestoreFilter(loan.Enabled) || !BorrowFilter(active.Id, loan.Enabled)) return;
                FilteredRouteName = "";
                FilteredKindCount = 0;
            }
        }
        else if (!ApplyRouteFilter(active.Id, active.Name, kinds)) return;
        appliedFilterSignature = signature;
    }
    private void OnCoreChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (window is null) return;
        if (e.PropertyName == nameof(CoreHostService.Configuration))
        {
            window.LayoutForGame();
            window.RenderRoute(core.RoutePlanning);
            window.RenderRoutes(core.RoutePlanning, RouteFilterActive, FilteredRouteName, FilteredKindCount);
        }
        if (e.PropertyName == nameof(CoreHostService.IsConnected) && !core.IsConnected)
            _ = CloseAsync(UiText.Get("核心连接已断开"), true);
    }
    private void OnFilterChanged(object? sender, FilterSelectionChange args)
    {
        if (window?.CanvasTool != "pan" && window is not null) _ = CancelCanvasAsync(UiText.Get("筛选已变化，本次未提交选区已取消"));
        geometryDirty = true;
    }

    public async Task OpenAsync(JsonElement context)
    {
        // Both entry points converge here - the in-game tool button and the gamepad's LB - and every early
        // return below used to be silent. On 2026-10-12 a machine where the launcher icon was drawn and both
        // inputs did nothing left no trace anywhere in the log; each reason now names itself.
        if (disposed || window is not null || opening || !core.IsConnected)
        {
            core.ReportGamepadDiagnostic("map-tools-open-skipped",
                $"disposed={disposed} window={(window is null ? "none" : "present")} opening={opening} coreConnected={core.IsConnected}");
            return;
        }
        var game = unchecked((nint)(long)Number(context, "gameHwnd"));
        if (game == 0 || GetForegroundWindow() != game)
        {
            core.ReportGamepadDiagnostic("map-tools-open-skipped",
                $"foreground=0x{unchecked((long)GetForegroundWindow()):X} game=0x{unchecked((long)game):X}");
            return;
        }
        var identity = GamepadWindowIdentity.Capture(game);
        if (!identity.IsCurrent)
        {
            core.ReportGamepadDiagnostic("map-tools-open-skipped", $"game-window-changed handle=0x{unchecked((long)game):X}");
            return;
        }
        long operation = ++generation;
        opening = true; closing = returnFailed = handoff = querying = sending = commandBusy = false;
        controllerConnected = canvasControllerOwned = false;
        gameIdentity = identity; runtime = context.Clone(); profile = Text(context, "profileId");
        sequence = sessionId = resultRevision = 0; layoutRevision = 1;
        previous = default; lastSampleAt = 0; samples.Clear(); navigation.Reset();
        var cancellation = new CancellationTokenSource(); sessionCancellation = cancellation;
        try
        {
            var created = window = CreateSurface();
            created.GeometryChanged += () => { ++layoutRevision; geometryDirty = true; };
            created.Prepare(game, context.TryGetProperty("screenX", out _));
            var prepared = await core.ExecuteConnectedMarkerAsync("markerMapToolsRegister", new
            {
                hostHwnd = unchecked((ulong)created.Handle.ToInt64()), gameHwnd = unchecked((ulong)game.ToInt64()),
                profileId = profile, contextGeneration = Number(context, "contextGeneration")
            }, cancellation.Token);
            ulong registered = Number(prepared, "sessionId");
            if (operation != generation || !ReferenceEquals(window, created))
            { await UnregisterAsync(registered); return; }
            sessionId = registered;
            if (!identity.IsCurrent || GetForegroundWindow() != game)
            { await CloseAsync(UiText.Get("打开期间焦点已变化"), false); return; }
            if (sessionId == 0) throw new InvalidOperationException(UiText.Get("工具台窗口登记失败"));
            // Register the real occlusion rectangle before any activation/animation.
            await UpdateAsync(interactive: false);
            var activated = await created.ActivateAsync(game, cancellation.Token);
            core.ReportGamepadDiagnostic("map-tools-open", activated.ToString());
            if (!activated.Success) throw new InvalidOperationException(UiText.Get("工具台未取得焦点：") + activated.Reason);
            await created.AnimateAsync(true, cancellation.Token);
            created.RenderRoute(core.RoutePlanning);
            // Reopening on the route list needs its rows: the window restores the page, so the data
            // for that page has to be fetched too, exactly as pressing the button would.
            if (created.Page == "routes")
            {
                await core.ExecuteRoutePlanningAsync("list", new Dictionary<string, object?> { ["profileId"] = profile },
                    cancellation.Token);
                created.RenderRoutes(core.RoutePlanning, RouteFilterActive, FilteredRouteName, FilteredKindCount);
            }
            // 先聚焦并解除 opening 门禁，再向核心通告 interactive=true，
            // 杜绝核心刚放行交互后的毫秒级窗口内玩家按键/点击被 opening==true 静默吞掉。
            created.FocusCurrent();
            opening = false;
            await UpdateAsync(interactive: true);
            if (operation == generation && ReferenceEquals(window, created) && !closing)
                core.ReportGamepadDiagnostic("map-tools-opened", $"session={sessionId} game={identity} host={created.Handle}");
        }
        catch (Exception e)
        {
            if (operation == generation && !closing)
            {
                core.ReportGamepadDiagnostic("map-tools-open-failed", e.Message);
                Report(UiText.Get("地图工具未打开：") + e.Message);
                await CloseAsync(UiText.Get("打开工具台失败"), true);
            }
        }
        finally
        {
            if (operation == generation)
            {
                opening = false;
                if (window is not null && sessionId == 0) await RetireAsync();
            }
        }
    }

#if !GAME_SERVICES
    private void OnTimer(DispatcherQueueTimer sender, object args) => Tick();
#endif
    internal async void Tick()
    {
        if (enemyFeedback != default && Environment.TickCount64 >= feedbackUntil)
            SetEnemyFeedback(default, 0);
        if (disposed || window is null || opening || querying || closing) return;
        // The coordinator owns the lease and cancels its own request on timeout.
        // Do not retire the source while a delayed activation still depends on it.
        if (handoff) return;
        if (!gameIdentity.IsCurrent) { await CloseAsync(UiText.Get("游戏窗口已变化"), false); return; }
        if (!OwnsForeground()) { await CloseAsync(UiText.Get("工具台已失去焦点"), false); return; }
        if (!core.IsConnected || core.Status.CoreState is not ("running" or "recovering"))
        { await CloseAsync(UiText.Get("游戏叠加已停止"), true); return; }
        if (commandBusy) return;
        window.LayoutForGame();
        long now = Environment.TickCount64;
        if (!geometryDirty && now - lastUpdate < 200) return;
        querying = true;
        long operation = generation;
        try
        {
            await UpdateAsync(!commandBusy && !returnFailed);
            if (operation == generation && window is not null && canvasControllerOwned && now - lastSampleAt > 300 && window.CanvasTool != "pan" && lastSampleAt != 0)
                await CancelCanvasAsync(UiText.Get("手柄输入中断，未提交选区已取消"));
        }
        catch (Exception e)
        {
            core.ReportGamepadDiagnostic("map-tools-update-failed", e.Message);
            if (operation == generation && window is not null && !handoff) await CloseAsync(UiText.Get("工具台连接已中断"), true);
        }
        finally { if (operation == generation) querying = false; }
    }

    private bool OwnsForeground()
    {
        if (window is null) return false;
        nint foreground = GetForegroundWindow();
        for (int i = 0; foreground != 0 && i < 4; i++, foreground = GetWindow(foreground, 4))
            if (foreground == window.Handle) return true;
        return false;
    }

    private async Task UpdateAsync(bool interactive)
    {
        var current = window; var session = sessionId; long operation = generation;
        if (current is null || current.IsClosed || session == 0) return;
        await transport.WaitAsync();
        try
        {
            if (!ReferenceEquals(window, current) || session != sessionId) return;
            var revision = layoutRevision;
            var response = await core.ExecuteConnectedMarkerAsync("markerMapToolsUpdate", new
            {
                sessionId = session, page = current.Page, canvasTool = current.CanvasTool,
                layoutRevision = revision, bounds = current.PhysicalBounds(),
                expectedResultRevision = resultRevision,
                interactive = interactive && !current.IsAnimating && !commandBusy && !closing && !handoff && !returnFailed,
            }, sessionCancellation?.Token ?? default);
            if (operation == generation)
            {
                lastUpdate = Environment.TickCount64;
                if (revision == layoutRevision) geometryDirty = false;
                ApplyNativeState(response);
            }
        }
        finally { transport.Release(); }
    }

    private void ApplyNativeState(JsonElement data)
    {
        if (window is null || Number(data, "sessionId") != sessionId) return;
        if (Text(data, "phase") == "ended")
        {
            if (!closing && !opening) _ = CloseAsync(Text(data, "message"), true);
            return;
        }
        ulong revision = Number(data, "resultRevision");
        if (revision > resultRevision)
        {
            resultRevision = revision; samples.Clear(); navigation.Reset(); canvasControllerOwned = false; lastSampleAt = 0;
            window.SetCanvas("pan"); window.RenderRoute(core.RoutePlanning);
            if (!string.IsNullOrWhiteSpace(Text(data, "message"))) Report(Text(data, "message"));
            window.FocusCurrent();
        }
    }

    private void SetEnemyFeedback(EnemyPadFeedback next, long now)
    {
        // The ordinary tools tick also clears feedback if controller samples stop.
        feedbackUntil = now + (next.Confirmed ? 1000 : 250);
        if (enemyFeedback == next) return;
        enemyFeedback = next;
        window?.SetEnemyPadFeedback(next);
    }

    private void FeedMenu(IMapToolsSurface surface, GamepadSample sample, long now)
    {
        bool editing = surface.EditingEnemy;
        bool useToolsMode = !editing && !returnFailed && !surface.HandFarmDialogOpen;
        var mode = editing ? GamepadInputMode.EnemyFilter : useToolsMode ? GamepadInputMode.Tools : GamepadInputMode.Menu;
        bool canSwitchSub = useToolsMode && surface.CanSwitchSubPage;
        // 绑定完整有序合集 ID 序列：LT/RT 锁存期间即便合集数量不变但顺序/成员发生变化，也立即作废旧手势。
        string subToken = canSwitchSub
            ? $":{core.RoutePlanning.CurrentCollection}:{core.RoutePlanning.CollectionOrderRevision}:{string.Join(",", core.RoutePlanning.Collections.Select(c => c.Id))}"
            : "";
        var update = navigation.Update(sample, new(mode, $"tools:{generation}:{surface.Page}:{returnFailed}:{surface.SelectionVersion}{subToken}",
            CanCollectAll: useToolsMode && surface.CanHoldClear,
            CanSwitchSubPage: canSwitchSub,
            ImmediateButtons: surface.ImmediatePadButtons), now);
        surface.SetPadPressedButton(update.PressedButton);
        if (update.Action is { } action) _ = surface.HandleGamepadAsync(action);

        // 实时推送选点页「长按 X 清空」的香槟金外环充能进度
        surface.SetClearHoldProgress(update.HoldAction == GamepadAction.ToolsSecondaryHold ? update.HoldProgress : 0);

        if (!editing && enemyFeedback == default) return;
        if (update.Action == GamepadAction.ResetEnemyFilters)
            SetEnemyFeedback(new(EnemyPadPhase.ResetDone), now);
        else if (update.Action == GamepadAction.ApplyEnemyFilters)
            SetEnemyFeedback(new(EnemyPadPhase.Applied), now);
        else if (update.HoldAction == GamepadAction.ResetEnemyFilters)
            SetEnemyFeedback(new(EnemyPadPhase.HoldingReset, update.HoldProgress), now);
        else if (editing && !update.WaitingForRelease && sample.Buttons == GamepadButtons.Y && sample.AxesNeutral)
            SetEnemyFeedback(new(EnemyPadPhase.PressingApply), now);
        else if (!enemyFeedback.Confirmed || update.Action != null || now >= feedbackUntil ||
                 surface.EditingEnemy != (enemyFeedback.Phase == EnemyPadPhase.ResetDone))
            SetEnemyFeedback(default, now);
    }

    public void Feed(GamepadSample sample, long now)
    {
        if (window is null || opening || closing || handoff || !OwnsForeground())
        { navigation.Reset(); SetEnemyFeedback(default, now); window?.SetClearHoldProgress(0); window?.SetPadPressedButton(GamepadButtons.None); return; }
        if (!sample.Connected)
        {
            SetEnemyFeedback(default, now);
            window.SetClearHoldProgress(0);
            window.SetPadPressedButton(GamepadButtons.None);
            navigation.Reset(); samples.Clear();
            bool cancel = controllerConnected && canvasControllerOwned;
            controllerConnected = canvasControllerOwned = false; lastSampleAt = 0;
            if (cancel && window.CanvasTool != "pan") _ = CancelCanvasAsync(UiText.Get("手柄已断开，可继续使用鼠标操作工具台"));
            return;
        }
        controllerConnected = true;
        if(window.HandFarmDialogOpen) {
            window.SetClearHoldProgress(0);
            var update=navigation.Update(sample,new(GamepadInputMode.Menu,$"tools:{generation}:hand-farm"),now);
            window.SetPadPressedButton(update.PressedButton);
            if(update.Action is { } action)window.HandleHandFarmGamepad(action);
            return;
        }
        if (!window.CanInteract || commandBusy) { navigation.Reset(); SetEnemyFeedback(default, now); window.SetClearHoldProgress(0); window.SetPadPressedButton(GamepadButtons.None); return; }
        if (window.CanvasTool == "pan")
        {
            FeedMenu(window, sample, now);
            return;
        }
        if (canvasControllerOwned && lastSampleAt != 0 && now - lastSampleAt > 250)
        { _ = CancelCanvasAsync(UiText.Get("手柄输入中断，未提交选区已取消")); return; }
        if (sample.Buttons != GamepadButtons.None || !sample.AxesNeutral) canvasControllerOwned = true;
        bool edge = sample.Buttons != previous.Buttons || Other(sample) != Other(previous);
        if (!edge && now - lastSampleAt < 16) return;
        if (samples.Count >= 24 || samples.First is { } oldest && now - oldest.Value.At >= 180)
        { _ = CancelCanvasAsync(UiText.Get("手柄输入延迟，未提交选区已取消")); return; }
        if (!edge && samples.Last is { } last && last.Value.Sample.Buttons == sample.Buttons && Other(last.Value.Sample) == Other(sample))
            last.Value = (sample, now);
        else samples.AddLast((sample, now));
        previous = sample; lastSampleAt = now;
        if (!sending) _ = SendSamplesAsync(generation);
    }

    private static bool Other(GamepadSample sample) => sample.LeftTrigger > 30 || sample.RightTrigger > 30 ||
        Math.Abs((int)sample.RightX) >= GamepadSample.DeadZone || Math.Abs((int)sample.RightY) >= GamepadSample.DeadZone;

    private async Task SendSamplesAsync(long operation)
    {
        sending = true;
        try
        {
            while (operation == generation && samples.First is { } first && window?.CanvasTool != "pan")
            {
                var (sample, at) = first.Value; samples.RemoveFirst();
                if (!OwnsForeground() || Environment.TickCount64 - at >= 180) { await CancelCanvasAsync(UiText.Get("输入已过期，选区未提交")); break; }
                await transport.WaitAsync();
                try
                {
                    if (operation != generation || closing || window?.CanvasTool == "pan") break;
                    var data = await core.ExecuteConnectedMarkerAsync("markerMapToolsInput", new
                    {
                        sessionId, sequence = ++sequence, buttons = (ushort)sample.Buttons,
                        leftX = Math.Clamp(sample.LeftX / 32767.0, -1, 1), leftY = Math.Clamp(sample.LeftY / 32767.0, -1, 1),
                        connected = sample.Connected, otherInput = Other(sample)
                    }, sessionCancellation?.Token ?? default);
                    if (operation == generation) ApplyNativeState(data);
                }
                finally { transport.Release(); }
            }
        }
        catch (Exception e)
        { core.ReportGamepadDiagnostic("map-tools-input-failed", e.Message); if (operation == generation) await CancelCanvasAsync(UiText.Get("手柄绘制已取消")); }
        finally { if (operation == generation) sending = false; }
    }

    private async Task CancelCanvasAsync(string message)
    {
        if (window is null) return;
        long operation = generation;
        samples.Clear(); navigation.Reset(); lastSampleAt = 0; canvasControllerOwned = false;
        window.SetCanvas("pan");
        try { await UpdateAsync(!closing && !returnFailed); }
        catch (Exception e) { core.ReportGamepadDiagnostic("map-tools-cancel-failed", e.Message); }
        if (operation == generation && window is not null) { Report(message); window.FocusCurrent(); }
    }

    private async Task CommandAsync(string action)
    {
        long operation = generation;
        try { await RunCommandAsync(action); }
        catch (Exception e)
        {
            core.ReportGamepadDiagnostic("map-tools-action-failed", $"{action}: {e.Message}");
            if (operation == generation && window is not null) Report(UiText.Get("操作未完成，请重试：") + e.Message);
        }
    }

    private async Task RunCommandAsync(string action)
    {
        if (window is null || opening || closing || handoff || commandBusy || !OwnsForeground()) return;
        if (returnFailed || action == "close") { await CloseAsync(UiText.Get("已返回游戏"), true); return; }
        if (action == "back")
        {
            core.ReportGamepadDiagnostic("map-tools-back", $"page={window.Page} canvas={window.CanvasTool} foreground={GetForegroundWindow()}");
            if (window.CanvasTool != "pan") await CancelCanvasAsync(UiText.Get("已取消绘制，保留已确认选点"));
            else if (window.Page == "hand") { ShowPage("routes"); navigation.Reset(); await UpdateAsync(true); }
            else await CloseAsync(UiText.Get("已返回游戏"), true);
            return;
        }
        if (action.StartsWith("page:", StringComparison.Ordinal))
        {
            string previousPage = window.Page;
            string previousLastPage = lastPage;
            string target = action[5..];
            try
            {
                if (target == "routes")
                {
                    ShowPage("routes"); navigation.Reset();
                    commandBusy = true; window.SetBusy(true); samples.Clear();
                    try
                    {
                        await core.ExecuteRoutePlanningAsync("list", new Dictionary<string, object?> { ["profileId"] = profile },
                            sessionCancellation?.Token ?? default);
                        window.RenderRoutes(core.RoutePlanning, RouteFilterActive, FilteredRouteName, FilteredKindCount);
                    }
                    finally { commandBusy = false; window?.SetBusy(false); }
                    await UpdateAsync(true);
                    return;
                }
                ShowPage(target); navigation.Reset(); await UpdateAsync(true);
            }
            catch (Exception e)
            {
                // 切页同步失败时回滚到上一有效页面，避免 lastPage 卡在被拒页导致重开继续失败。
                lastPage = previousLastPage;
                window?.ShowPage(previousPage);
                Report(UiText.Get("操作未完成：") + e.Message);
            }
            return;
        }
        commandBusy = true; window.SetBusy(true); samples.Clear();
        long operation = generation;
        try
        {
            bool IsSameActiveSession(IMapToolsSurface? owner, CancellationToken token) =>
                owner is not null && !closing && !handoff && operation == generation &&
                ReferenceEquals(window, owner) && !token.IsCancellationRequested;
            if (action == "saveCurrent" || action.StartsWith("delete:", StringComparison.Ordinal))
            {
                var owner = window;
                var token = sessionCancellation?.Token ?? default;
                if (action.StartsWith("delete:", StringComparison.Ordinal))
                {
                    var deleteId = action["delete:".Length..];
                    var before = core.RoutePlanning;
                    var matchingBefore = before.SavedRoutes.Where(row => string.Equals(row.Id, deleteId, StringComparison.OrdinalIgnoreCase)).ToArray();
                    if (matchingBefore.Length > 1) { Report(UiText.Get("存在重复路线 ID 冲突，已取消删除，请刷新列表核对")); return; }
                    var targetRow = matchingBefore.FirstOrDefault(row => row.Collection == before.CurrentCollection);
                    if (targetRow is null) { Report(UiText.Get("未找到要删除的路线")); return; }
                    if (!await owner.ConfirmDeleteSavedAsync(targetRow) || !IsSameActiveSession(owner, token)) return;
                    var latest = core.RoutePlanning;
                    var matchingLatest = latest.SavedRoutes.Where(row => string.Equals(row.Id, targetRow.Id, StringComparison.OrdinalIgnoreCase)).ToArray();
                    if (before.Revision != latest.Revision || before.Generation != latest.Generation ||
                        before.ProfileId != latest.ProfileId || before.CurrentCollection != latest.CurrentCollection ||
                        matchingLatest.Length != 1 || matchingLatest[0].Name != targetRow.Name ||
                        matchingLatest[0].Collection != targetRow.Collection ||
                        matchingLatest[0].HandDrawn != targetRow.HandDrawn ||
                        matchingLatest[0].StopCount != targetRow.StopCount)
                    {
                        Report(UiText.Get("当前路线列表已变化，请重新选择。"));
                        return;
                    }
                    await core.ExecuteRoutePlanningAsync("delete",
                        new Dictionary<string, object?>
                        {
                            ["profileId"] = profile,
                            ["routeId"] = targetRow.Id,
                            ["expectedRevision"] = before.Revision,
                            ["expectedGeneration"] = before.Generation,
                            ["expectedCollection"] = targetRow.Collection,
                            ["expectedHandDrawn"] = targetRow.HandDrawn,
                            ["expectedStopCount"] = targetRow.StopCount,
                            ["expectedName"] = targetRow.Name
                        },
                        token);
                    EndRouteFilterLoanIfNavigationEnded();
                    if (!IsSameActiveSession(owner, token)) return;
                    try
                    {
                        await core.ExecuteRoutePlanningAsync("list", new Dictionary<string, object?> { ["profileId"] = profile }, token);
                        if (!IsSameActiveSession(owner, token)) return;
                        owner.RenderRoutes(core.RoutePlanning, RouteFilterActive, FilteredRouteName, FilteredKindCount);
                        Report(core.RoutePlanning.Message);
                    }
                    catch (OperationCanceledException) when (token.IsCancellationRequested) { }
                    catch (Exception refreshEx)
                    {
                        core.ReportGamepadDiagnostic("map-tools-delete-list-failed", refreshEx.Message);
                        if (IsSameActiveSession(owner, token))
                        {
                            owner.RenderRoutes(core.RoutePlanning, RouteFilterActive, FilteredRouteName, FilteredKindCount);
                            Report(UiText.Get("路线已删除，列表刷新失败，请稍后手动刷新。"));
                        }
                    }
                    return;
                }
                var current = core.RoutePlanning.CurrentRoute;
                if (current is null) { Report(UiText.Get("当前没有可操作的路线")); return; }
                var savedRow = core.RoutePlanning.SavedRoutes.FirstOrDefault(row => string.Equals(row.Id, current.Id, StringComparison.OrdinalIgnoreCase));
                // 未保存的手绘草稿走 handCommit，规划预览走通用 save。
                if (core.RoutePlanning.HandDrawnCount > 0 && savedRow is null && current.Id == HandDraftRouteId)
                    await core.ExecuteRoutePlanningAsync("handCommit",
                        new Dictionary<string, object?> { ["profileId"] = profile, ["name"] = current.Name },
                        token);
                else
                    await core.ExecuteRoutePlanningAsync("save",
                        new Dictionary<string, object?> { ["profileId"] = profile, ["target"] = "preview", ["name"] = current.Name },
                        token);
                if (!IsSameActiveSession(owner, token)) return;
                await core.ExecuteRoutePlanningAsync("list", new Dictionary<string, object?> { ["profileId"] = profile }, token);
                if (!IsSameActiveSession(owner, token)) return;
                owner.RenderRoutes(core.RoutePlanning, RouteFilterActive, FilteredRouteName, FilteredKindCount);
                Report(core.RoutePlanning.Message);
                return;
            }
            if(action=="autoRotate") {
                var owner = window;
                var token = sessionCancellation?.Token ?? default;
                var collection=core.RoutePlanning.Collections.FirstOrDefault(c=>c.Id==core.RoutePlanning.CurrentCollection);
                await core.ExecuteRoutePlanningAsync("collectionAutoRotate",new Dictionary<string,object?> {
                    ["profileId"]=profile,["collectionId"]=core.RoutePlanning.CurrentCollection,["enabled"]=!(collection?.AutoRotate??false)
                },token);
                if (IsSameActiveSession(owner, token)) Report(core.RoutePlanning.Message);
                return;
            }
            if (action.StartsWith("collection:", StringComparison.Ordinal))
            {
                // 切合集与桌面端共用同一份持久化状态；捕获当前窗口、代际与取消令牌，避免关闭或跨会话回刷空引用。
                var owner = window;
                var token = sessionCancellation?.Token ?? default;
                await core.ExecuteRoutePlanningAsync("collectionCurrent",
                    new Dictionary<string, object?> { ["profileId"] = profile, ["collectionId"] = action["collection:".Length..] },
                    token);
                if (!IsSameActiveSession(owner, token)) return;
                try
                {
                    await core.ExecuteRoutePlanningAsync("list", new Dictionary<string, object?> { ["profileId"] = profile }, token);
                    if (!IsSameActiveSession(owner, token)) return;
                    owner.RenderRoutes(core.RoutePlanning, RouteFilterActive, FilteredRouteName, FilteredKindCount);
                    // 切换合集本身已有强视觉高亮与卡片刷新反馈，不再向路线页推送冗余提示条，避免噪音与干扰。
                }
                catch (OperationCanceledException) when (token.IsCancellationRequested) { }
                catch (Exception refreshEx)
                {
                    core.ReportGamepadDiagnostic("map-tools-collection-list-failed", refreshEx.Message);
                    if (IsSameActiveSession(owner, token))
                    {
                        owner.RenderRoutes(core.RoutePlanning, RouteFilterActive, FilteredRouteName, FilteredKindCount);
                        Report(UiText.Get("已切换合集，但路线列表刷新失败，请稍后手动刷新。"));
                    }
                }
                return;
            }
            if (action.StartsWith("switch:", StringComparison.Ordinal))
            {
                var owner = window;
                var token = sessionCancellation?.Token ?? default;
                var routeId = action["switch:".Length..];
                // Switching applies the route AND starts guiding it: that is what choosing a route
                // from the in-game list means. Leaving the list still happens with 退出导航.
                await core.ExecuteRoutePlanningAsync("switch",
                    new Dictionary<string, object?> { ["profileId"] = profile, ["routeId"] = routeId, ["start"] = true,
                        ["expectedSceneId"] = core.RoutePlanning.SceneId, ["expectedGeneration"] = core.RoutePlanning.Generation },
                    token);
                // 核心已切换导航状态，优先同步借用筛选（即使窗口随后退场）；界面回刷仅在仍属同一会话时执行。
                bool hadLoanBefore = RouteFilterActive && FilteredKindCount > 0;
                SynchronizeRouteFilter(core.RoutePlanning);
                if (!IsSameActiveSession(owner, token)) return;
                await core.ExecuteRoutePlanningAsync("list", new Dictionary<string, object?> { ["profileId"] = profile }, token);
                if (!IsSameActiveSession(owner, token)) return;
                owner.RenderRoutes(core.RoutePlanning, RouteFilterActive, FilteredRouteName, FilteredKindCount);
                // 路线触发借用筛选时在底栏状态槽合并展示 3.2s 轻提示，不被通用切换消息覆盖；
                // 若切换至已完成路线触发了筛选恢复，也保留刚才的恢复提示不被空/通用文案冲掉。
                if (RouteFilterActive && FilteredKindCount > 0 && !string.IsNullOrWhiteSpace(FilteredRouteName))
                    Report(UiText.Format($"已开始指引 · 暂仅显示路线用到的 {FilteredKindCount} 种点位，退出导航自动恢复"));
                else if (!(hadLoanBefore && !RouteFilterActive))
                    Report(core.RoutePlanning.Message);
                return;
            }
            if(action.StartsWith("edit:",StringComparison.Ordinal)) {
                var owner = window;
                var token = sessionCancellation?.Token ?? default;
                await core.ExecuteRoutePlanningAsync("handEdit",new Dictionary<string,object?> {
                    ["profileId"]=profile,["routeId"]=action["edit:".Length..],
                    ["expectedSceneId"]=core.RoutePlanning.SceneId,["expectedGeneration"]=core.RoutePlanning.Generation
                },token);
                if (!IsSameActiveSession(owner, token)) return;
                ShowPage("hand");
                owner.RenderRoutes(core.RoutePlanning,RouteFilterActive,FilteredRouteName,FilteredKindCount);
                Report(core.RoutePlanning.Message);return;
            }
            string? handCategory=null;
            if(action.StartsWith("handStart:",StringComparison.Ordinal)){handCategory=action["handStart:".Length..];action="handStart";}
            if (action is "handStart" or "handUndo" or "handCancel" or "handCommit" or "handFinish" or "handDiscard")
            {
                var owner = window;
                var token = sessionCancellation?.Token ?? default;
                var name = string.IsNullOrWhiteSpace(owner.HandRouteName) ? UiText.Get("我的路线") : owner.HandRouteName.Trim();
                var handArguments = new Dictionary<string, object?>
                    {
                        ["profileId"] = profile,
                        ["sceneId"] = core.RoutePlanning.SceneId,
                        ["name"] = name
                    };
                if(handCategory is not null)handArguments["category"]=handCategory;
                if (action == "handDiscard" && (core.RoutePlanning.HandDrawnCount > 0 || core.RoutePlanning.HandCanUndo ||
                    core.RoutePlanning.HandDrawnActive || core.RoutePlanning.HandDrawnPending))
                {
                    var before = core.RoutePlanning;
                    bool editingExisting = before.HandEditingRouteId.Length > 0;
                    if (!await owner.ConfirmHandDiscardAsync(editingExisting, before.HandDrawnCount) ||
                        !IsSameActiveSession(owner, token)) return;
                    var latest = core.RoutePlanning;
                    if (before.Generation != latest.Generation || before.ProfileId != latest.ProfileId ||
                        before.HandRevision != latest.HandRevision)
                    {
                        Report(UiText.Get("当前手绘草稿状态已变化，请重新确认。"));
                        return;
                    }
                    handArguments["expectedHandRevision"] = before.HandRevision;
                }
                else if (action == "handCommit")
                {
                    handArguments["expectedHandRevision"] = core.RoutePlanning.HandRevision;
                }
                if(action=="handStart"&&handCategory=="daily"&&!core.RoutePlanning.HandDrawnActive&&!core.RoutePlanning.HandDrawnPending) {
                    var context=core.RoutePlanning;
                    var choice=await owner.ChooseFarmAsync();
                    if(!IsSameActiveSession(owner, token) || choice is null)return;
                    handArguments["farmMode"]=choice.Value;
                    handArguments["expectedSceneId"]=context.SceneId;
                    handArguments["expectedGeneration"]=context.Generation;
                }
                await core.ExecuteRoutePlanningAsync(action,handArguments,token);
                if (!IsSameActiveSession(owner, token)) return;
                await core.ExecuteRoutePlanningAsync("list", new Dictionary<string, object?> { ["profileId"] = profile }, token);
                if (!IsSameActiveSession(owner, token)) return;
                // 手绘提交或放弃后自动回到路线列表，方便立即查看或启用刚保存的路线
                if (action is "handCommit" or "handDiscard" && !core.RoutePlanning.HandDrawnActive && !core.RoutePlanning.HandDrawnPending)
                    ShowPage("routes");
                owner.RenderRoutes(core.RoutePlanning, RouteFilterActive, FilteredRouteName, FilteredKindCount);
                Report(core.RoutePlanning.Message);
                return;
            }
            if (action == "guide")
            {
                // 桌面与轻量后台统一由核心常驻 C++ NativeGuide 打开当前目标攻略。
                // 必须在 CloseAsync（其会销毁窗口）之前按本次工具台实际输入来源判定，避免插着手柄用鼠标点开被强切手柄态。
                bool fromGamepad = window.UsingGamepadInput;
                await UpdateAsync(false);
                var target = core.RoutePlanning;
                if (!target.Guiding || target.CurrentTarget is null || target.Active is null)
                { Report(UiText.Get("当前没有正在导航的路线目标")); return; }
                var game = unchecked((ulong)gameIdentity.Handle.ToInt64());
                await CloseAsync(UiText.Get("查看目标攻略"), true);
                if (window is null && gameIdentity.IsCurrent && GetForegroundWindow() == gameIdentity.Handle)
                    await core.SendGuideCommandAsync("serviceRouteGuide", new()
                    {
                        ["gameHwnd"] = game, ["profileId"] = target.ProfileId, ["routeId"] = target.Active.Id,
                        ["revision"] = target.Revision, ["key"] = target.CurrentTarget.Key,
                        ["gamepad"] = fromGamepad
                    }, CancellationToken.None);
                return;
            }
            if (action == "resetDaily")
            {
                var owner=window;var token = sessionCancellation?.Token ?? default;
                var context=core.RoutePlanning;var current=context.CurrentRoute;
                if(current is null||context.CurrentRouteIsPreview||current.RefreshableCount<=0)return;
                var choice=await owner.ConfirmDailyAsync(current);
                if(!choice||!IsSameActiveSession(owner, token))return;
                await core.ExecuteRoutePlanningAsync("resetDaily",new Dictionary<string,object?> {
                    ["profileId"]=profile,["routeId"]=current.Id,["expectedGeneration"]=context.Generation,["confirmed"]=true
                },token);
                if (!IsSameActiveSession(owner, token)) return;
                owner.RenderRoutes(core.RoutePlanning,RouteFilterActive,FilteredRouteName,FilteredKindCount);
                Report(core.RoutePlanning.Message);return;
            }
            if (action == "gapFill")
            {
                bool applied = await core.ConfigureAsync(gapFillModeEnabled: !core.Configuration.GapFillModeEnabled,
                    expectedGapFillModeEnabled: core.Configuration.GapFillModeEnabled,
                    cancellationToken: sessionCancellation?.Token ?? default);
                if (!applied) Report(UiText.Get("查漏补缺设置尚未应用：") + core.LastFault);
                return;
            }
            if (action == "autoReplan")
            {
                bool applied = await core.ConfigureAsync(autoReplanEnabled: !core.Configuration.AutoReplanEnabled,
                    expectedAutoReplanProfile: profile, cancellationToken: sessionCancellation?.Token ?? default);
                if (!applied) Report(UiText.Get("实时规划设置尚未应用：") + core.LastFault);
                return;
            }
            var state = core.RoutePlanning;
            var payload = new Dictionary<string, object?> { ["profileId"] = profile };
            string routeAction = action;
            // 刷怪采集 是路线自己的设置（随路线文件保存），不是当前地图视口的设置，所以它跟
            // 「退出导航」一样不绑 expectedSceneId/expectedGeneration：玩家在大地图上换了区域
            // 不该让这次开关失效。
            if (action == "farm")
            {
                if (state.Active is null) return;
                payload["enabled"] = !state.FarmMode;
            }
            if (action.StartsWith("tool:", StringComparison.Ordinal))
            {
                routeAction = "tool";
                payload["tool"] = action[5..] == "edit" ? "pan" : action[5..];
            }
            if (action is "skip" or "undoSkip" or "stop")
            {
                if (state.Active is null) return;
                payload["routeId"] = state.Active.Id;
                if (action == "skip") payload["key"] = state.CurrentTarget?.Key;
            }
            // addVisible/generate bind to the exact selection/scene the user saw.
            if (state.SceneId > 0 && action is not ("new" or "resume" or "pause" or "stop" or "undoSkip" or "farm"))
            { payload["expectedSceneId"] = state.SceneId; payload["expectedGeneration"] = state.Generation; }
            await core.ExecuteRoutePlanningAsync(routeAction, payload, sessionCancellation?.Token ?? default);
            // 退出导航 is the ordinary way a navigation ends, and it is the moment the borrowed map
            // filter has to go back. Deleting the route is handled where that happens, and the core
            // dropping a broken route is caught here too, because this reads the resulting state.
            EndRouteFilterLoanIfNavigationEnded();
            if (operation != generation || window is null) return;
            window.RenderRoute(core.RoutePlanning);
            if (action is "tool:box" or "tool:lasso" or "tool:point" or "tool:start")
            {
                navigation.Reset(); samples.Clear(); previous = default; lastSampleAt = 0; canvasControllerOwned = false;
                window.SetCanvas(action[5..]);
                // Finish the panel reflow before publishing canvas input permission.
                await Task.Delay(32, sessionCancellation?.Token ?? default);
            }
            else if (action == "tool:pan") { await CloseAsync(UiText.Get("已返回游戏，可拖动地图"), true); return; }
            await UpdateAsync(true);
        }
        catch (Exception e) when (e is not StackOverflowException)
        { if (operation == generation) { Report(UiText.Get("操作未完成：") + e.Message); core.ReportGamepadDiagnostic("map-tools-command-failed", $"{action}: {e.Message}"); } }
        finally
        {
            if (operation == generation && window is { } current)
            {
                commandBusy = false;
                try { if (!closing && !handoff) await UpdateAsync(true); }
                finally
                {
                    if (operation == generation && ReferenceEquals(window, current))
                    { current.SetBusy(false); navigation.Reset(); current.FocusCurrent(); geometryDirty = true; }
                }
            }
        }
    }

    /// <summary>Shows a page and remembers it, so reopening the window lands where the player left.</summary>
    private void ShowPage(string page)
    {
        page = NormalizePage(page);
        if (page != "hand") lastPage = page;
        window?.ShowPage(page);
    }

    /// <summary>The identity the core gives a drawing that has no route file yet.</summary>
    private const string HandDraftRouteId = "hand-draft";

    /// <summary>
    /// Narrows the map to the point types a saved route visits, so navigating is not a hunt through
    /// unrelated icons. The narrowing is a **loan tied to the navigation**: the player's own filter is
    /// remembered first, and leaving that navigation gives it back. Nothing here is a preference
    /// change, which is why the loan is written to disk — closing the app mid-route must not leave the
    /// narrowed filter saved as if the player had chosen it.
    /// </summary>
    private bool BorrowFilter(string id, IReadOnlyDictionary<string, bool> current)
    {
        if (File.Exists(RouteFilterSnapshot.Path) && RouteFilterSnapshot.Load() is null)
        {
            Report(UiText.Get("无法读取筛选备份，已保留当前设置"));
            return false;
        }
        RouteFilterSnapshot.Begin(id, current);
        if (RouteFilterSnapshot.Load() is not { } saved || saved.RouteId != id)
        {
            Report(UiText.Get("未能备份原有筛选，已保留当前设置"));
            return false;
        }
        loanedRouteId = id;
        return true;
    }

    private bool RestoreFilter(IReadOnlyDictionary<string, bool> previous)
    {
        var now = filters.Rows.ToDictionary(row => row.Id, row => row.IsEnabled, StringComparer.Ordinal);
        // At most two atomic file replacements and syncs, even for hundreds of types.
        foreach (var group in RouteFilterPlan.Restore(previous, now).GroupBy(change => change.Enabled))
            if (!filters.SetEnabled(group.Select(change => change.Id), group.Key))
            {
                Report(UiText.Get("筛选恢复未完成，已保留备份。") + filters.Message);
                return false;
            }
        return true;
    }

    private bool ApplyRouteFilter(string routeId, string routeName, string[] kinds)
    {
        var current = filters.Rows.ToDictionary(row => row.Id, row => row.IsEnabled, StringComparer.Ordinal);
        if (!BorrowFilter(routeId, current)) return false;
        var plan = RouteFilterPlan.Narrow(current, kinds);
        if (!filters.SetEnabled(plan.Disable, false) || !filters.SetEnabled(plan.Enable, true))
        {
            Report(UiText.Get("路线筛选未完成，已保留备份。") + filters.Message);
            return false;
        }
        FilteredRouteName = routeName;
        FilteredKindCount = plan.Kept;
        Report(UiText.Format($"已按路线筛选：导航期间只显示这条路线用到的 {plan.Kept} 种点位，退出导航后自动恢复"));
        return true;
    }

    /// <summary>
    /// Gives the map back to the player. Called when the navigation the loan belongs to ends, and
    /// when that route is deleted. Returns whether a loan was actually in effect.
    /// </summary>
    private bool EndRouteFilterLoan(string reason)
    {
        if (RouteFilterSnapshot.Load() is not { } loan)
        {
            if (File.Exists(RouteFilterSnapshot.Path))
            {
                Report(UiText.Get("无法读取筛选备份，已保留现有文件"));
                return false;
            }
            loanedRouteId = ""; FilteredRouteName = ""; FilteredKindCount = 0;
            return true;
        }
        if (!RestoreFilter(loan.Enabled)) return false;
        RouteFilterSnapshot.End();
        if (File.Exists(RouteFilterSnapshot.Path))
        {
            Report(UiText.Get("原有筛选已恢复，备份暂未能清理"));
            return false;
        }
        loanedRouteId = ""; FilteredRouteName = ""; FilteredKindCount = 0;
        Report(reason);
        return true;
    }

    /// <summary>
    /// Notices that the navigation which took the filter over has ended, whatever ended it — the
    /// 退出导航 button, a deleted route, or the core refusing to keep a broken one. The loan names its
    /// route, so only that route's end can give the map back.
    /// </summary>
    private void EndRouteFilterLoanIfNavigationEnded()
    {
        if (loanedRouteId.Length == 0) return;
        var active = core.RoutePlanning.Active;
        if (active is not null && core.RoutePlanning.NavigationStatus != "finished") return;
        EndRouteFilterLoan(UiText.Get("已退出路线导航，恢复了导航前的点位筛选"));
    }
    public GamepadHandoffLease? AcquireHandoff(nint source)
    {
        var current = window;
        if (current is null || current.Handle != source || !OwnsForeground() || handoff || !gameIdentity.IsCurrent) return null;
        handoff = true; handoffAt = Environment.TickCount64; samples.Clear(); navigation.Reset();
        current.SetBusy(true);
        return new GamepadHandoffLease((target, confirmed) =>
        {
            if (!ReferenceEquals(window, current)) return;
            handoff = false;
            core.ReportGamepadDiagnostic("map-tools-handoff", $"source={source} target={target} confirmed={confirmed} foreground={GetForegroundWindow()}");
            if (confirmed && target != 0 && GetForegroundWindow() == target || !OwnsForeground()) _ = RetireAsync();
            else _ = CloseAsync(UiText.Get("攻略未打开，返回游戏"), true);
        });
    }

    public async Task CloseAsync(string reason, bool restoreGame)
    {
        var current = window;
        if (current is null || closing || current.IsClosed || handoff) return;
        long operation = generation;
        closing = true; returnFailed = false; handoff = false; samples.Clear(); navigation.Reset();
        current.SetBusy(true); current.SetCanvas("pan");
        try
        {
            try { if (core.IsConnected) await UpdateAsync(false); }
            catch (Exception e) { core.ReportGamepadDiagnostic("map-tools-end-input-failed", e.Message); }
            if (!ReferenceEquals(window, current)) return;
            if (restoreGame && OwnsForeground() && gameIdentity.IsCurrent)
            {
                var result = await GamepadWindowReturn.TryReturnAsync(gameIdentity, GamepadWindowIdentity.Capture(current.Handle));
                core.ReportGamepadDiagnostic("map-tools-return", result.ToString());
                if (!ReferenceEquals(window, current)) return;
                if (!result.Success && OwnsForeground())
                {
                    returnFailed = true;
                    current.SetReturnFailed(UiText.Get("未能返回游戏。松开按键后按 B 重试，或点击游戏窗口。"));
                    return;
                }
            }
            if (GetForegroundWindow() == gameIdentity.Handle && !current.IsClosed)
                await current.AnimateAsync(false, sessionCancellation?.Token ?? default);
            await RetireAsync();
            StatusChanged?.Invoke(reason);
        }
        catch (Exception e)
        {
            core.ReportGamepadDiagnostic("map-tools-close-failed", e.Message);
            if (operation == generation && ReferenceEquals(window, current))
            {
                if (OwnsForeground()) { returnFailed = true; current.SetReturnFailed(UiText.Get("返回游戏未完成，请按 B 重试。")); }
                else await RetireAsync();
            }
        }
        finally { if (operation == generation) closing = false; }
    }

    private async Task RetireAsync()
    {
        var retired = window; var session = sessionId;
        window = null; enemyFeedback = default; sessionId = 0; ++generation;
        var cancellation = sessionCancellation; sessionCancellation = null;
        cancellation?.Cancel(); cancellation?.Dispose();
        samples.Clear(); navigation.Reset(); opening = handoff = returnFailed = closing = querying = sending = commandBusy = false;
        controllerConnected = canvasControllerOwned = false;
        if (retired is not null && !retired.IsClosed) { retired.SetClearHoldProgress(0); retired.Close(); }
        Ended?.Invoke();
        await UnregisterAsync(session);
    }

    private async Task UnregisterAsync(ulong session)
    {
        if (session != 0 && core.IsConnected)
        {
            try
            {
                using var timeout = new CancellationTokenSource(1000);
                await core.ExecuteConnectedMarkerAsync("markerMapToolsUnregister", new { sessionId = session }, timeout.Token);
            }
            catch (Exception e) { core.ReportGamepadDiagnostic("map-tools-unregister-failed", e.Message); }
        }
    }

    public void Dispose()
    {
        if (disposed) return; disposed = true;
#if !GAME_SERVICES
        if (timer is not null) { timer.Stop(); timer.Tick -= OnTimer; }
#endif
        core.MarkerEvent -= OnMarkerEvent; core.RoutePlanningChanged -= OnRouteChanged; core.PropertyChanged -= OnCoreChanged;
#if GAME_SERVICES
        if (loaded is not null) loaded.SelectionChanged -= OnFilterChanged;
#else
        filters.SelectionChanged -= OnFilterChanged;
#endif
        _ = CloseAsync(UiText.Get("工具台已关闭"), true);
    }

    private static string Text(JsonElement data, string key) => data.ValueKind == JsonValueKind.Object && data.TryGetProperty(key, out var p) && p.ValueKind == JsonValueKind.String ? p.GetString() ?? "" : "";
    private static ulong Number(JsonElement data, string key) => data.ValueKind == JsonValueKind.Object && data.TryGetProperty(key, out var p) && p.TryGetUInt64(out var n) ? n : 0;
    [DllImport("user32.dll")] private static extern nint GetForegroundWindow();
    [DllImport("user32.dll")] private static extern nint GetWindow(nint window, uint command);
}
