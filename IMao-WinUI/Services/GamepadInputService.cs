using IMao_WinUI.Core.Helpers;
using IMao_WinUI.Models;
using Microsoft.UI.Dispatching;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text.Json;

namespace IMao_WinUI.Services;

public sealed class GamepadInputService : INotifyPropertyChanged, IDisposable
{
    private readonly CoreHostService core;
    private readonly MarkerGuideCoordinator guides;
    private readonly RouteGamepadController toolbar;
    private readonly IMapToolsController? mapTools;
    private readonly Func<int, GamepadSample> readController;
    private readonly IGamepadDeviceSource devices;
    private readonly GamepadDeviceSelection selection = new();
    private string configuredId = "";
    private GamepadButtonLayout configuredLayout;
    public IReadOnlyList<GamepadDeviceInfo> GetDevices() => devices.GetDevices();
    public GamepadButtonLayout ButtonLayout => configuredLayout == GamepadButtonLayout.Auto
        ? selection.Device?.Layout ?? GamepadButtonLayout.Xbox : configuredLayout;
    public string FormatButtons(string text) => GamepadLabels.Format(text, ButtonLayout);
    private readonly GamepadInputInterpreter input = new();
    private readonly DispatcherQueueTimer timer;
    private readonly CancellationTokenSource lifetime = new();
    private JsonElement runtime;
    private long runtimeAt, pollAt, searchAt;
    private int selectedDevice = -1;
    private bool querying, dispatching, disposed, enabled, configurationPending, toggling;
    private readonly ExplorationChordLatch explorationChord = new();
    // 手柄开出的攻略窗口与游戏之间用 LS 切换聚焦。这个闩锁同样在状态机之外：默认聚焦在游戏时
    // 那段手柄输入根本不走状态机，而切换也不该被"请先松开按键"之类的等待挡住。
    private readonly GuideFocusToggleLatch guideFocusToggle = new();
    // 攻略开着时在原始样本上认两条世界和弦（LB+B 完成、LB+X 开关攻略），不走状态机。
    private readonly GuideWorldChordLatch guideChord = new();
    private bool guideFocusOwned;
    private int configuredDevice = -1;
    private string message = UiText.Get("手柄适配已关闭");
    private string sessionProfile = "";
    private ulong sessionHwnd;
    private string sessionScene = "";
    private long configurationGeneration;
    private double lastHold;
    // 手柄的两条长按语义（A 完成 / Y 跳过）共用一条进度通道，必须记住是哪一条，
    // 否则跳过进度会画到完成条上。
    private GamepadAction? lastHoldAction;
    private long lastTickAt, diagnosticAt;
    private string lastDiagnosticState = "";
    private GamepadButtons lastEntryButtons;

    public event PropertyChangedEventHandler? PropertyChanged;
    public string StatusMessage => message;
    /// <summary>
    /// 当前使用的 XInput 设备号（-1 = 还没选中设备）。协调器在"等手柄回到中位再交还前台"
    /// 时用它去读同一只手柄，避免各读一只手柄（见 MarkerGuideCoordinator.DeferGamepadFocusHandoff）。
    /// </summary>
    internal int SelectedDevice => selectedDevice;
    internal string SelectedId => selection.Device?.Id ?? configuredId;
    internal bool NeedsShell => configurationPending || dispatching || toggling || toolbar.HasHost;
    internal void PauseInput() => timer.Stop();
    internal void ResumeInput() { if (enabled && !disposed) timer.Start(); }

    // Opening XAML may take longer than a map transition. Never apply a queued
    // shoulder button to another map, ledger or window.
    internal async Task ResumeMapActionAsync(JsonElement request)
    {
        if (disposed || !enabled || dispatching || !core.IsConnected) return;
        try
        {
            var current = await core.ExecuteMarkerAsync("markerGetGamepadContext", new { }, lifetime.Token);
            if (disposed || !enabled || dispatching || !Flag(current, "available") || !Flag(current, "bigMap") ||
                Number(current, "gameHwnd") != unchecked((ulong)GetForegroundWindow().ToInt64()) ||
                Number(current, "gameHwnd") != Number(request, "gameHwnd") ||
                Number(current, "contextGeneration") != Number(request, "contextGeneration") ||
                Text(current, "profileId") != Text(request, "profileId"))
            {
                core.ReportGamepadDiagnostic("background-map-action-expired", "map context or focus changed");
                return;
            }
            runtime = current; runtimeAt = Now;
            if (Text(request, "action") == "OpenToolbar") await DispatchAsync(GamepadAction.OpenToolbar);
            else if (Text(request, "action") == "OpenAssistant") await DispatchAsync(GamepadAction.OpenAssistant);
        }
        catch (OperationCanceledException) when (disposed) { }
        catch (Exception error) { core.ReportUserError(UiText.Get("后台手柄操作未完成：") + error.Message); }
    }

    public GamepadInputService(CoreHostService core, MarkerGuideCoordinator guides)
        : this(core, guides, new ControllerDeviceSource(), null) { }

    public GamepadInputService(CoreHostService core, MarkerGuideCoordinator guides, IMapToolsController mapTools)
        : this(core, guides, new ControllerDeviceSource(), mapTools) { }

    internal GamepadInputService(CoreHostService core, MarkerGuideCoordinator guides,
        Func<int, GamepadSample> readController)
        : this(core, guides, readController, null) { }

    internal GamepadInputService(CoreHostService core, MarkerGuideCoordinator guides,
        Func<int, GamepadSample> readController, IMapToolsController? mapTools)
        : this(core, guides, new DelegateControllerDeviceSource(readController), mapTools) { }

    internal GamepadInputService(CoreHostService core, MarkerGuideCoordinator guides,
        IGamepadDeviceSource devices, IMapToolsController? mapTools)
    {
        this.core = core; this.guides = guides;
        this.mapTools = mapTools;
        toolbar = new RouteGamepadController(core);
        toolbar.StatusChanged += SetMessage;
        toolbar.Ended += input.Reset;
        guides.AcquireGamepadHandoff = source => mapTools?.AcquireHandoff(source) ?? toolbar.AcquireHandoff(source);
        if (mapTools is not null) { mapTools.StatusChanged += SetMessage; mapTools.Ended += input.Reset; }
        this.devices = devices ?? throw new ArgumentNullException(nameof(devices));
        this.readController = devices.Read;
        // 协调器用同一个读取器判断"手柄是不是已经全部松开"，再决定什么时候把前台交还游戏。
        guides.ReadGamepadSample = index => this.readController(index);
        guides.FormatGamepadButtons = FormatButtons;
        guides.GamepadDevice = selectedDevice < 0 ? 0 : selectedDevice;
        timer = DispatcherQueue.GetForCurrentThread().CreateTimer();
        timer.Interval = TimeSpan.FromMilliseconds(16);
        timer.Tick += OnTick;
        core.PropertyChanged += OnCoreChanged;
        ApplyConfiguration();
    }

    private static long Now => Environment.TickCount64;
    private static bool Flag(JsonElement value, string key) => value.ValueKind == JsonValueKind.Object &&
        value.TryGetProperty(key, out var p) && p.ValueKind == JsonValueKind.True;
    private static string Text(JsonElement value, string key) => value.ValueKind == JsonValueKind.Object &&
        value.TryGetProperty(key, out var p) && p.ValueKind == JsonValueKind.String ? p.GetString() ?? "" : "";
    private static ulong Number(JsonElement value, string key) => value.ValueKind == JsonValueKind.Object &&
        value.TryGetProperty(key, out var p) && p.ValueKind == JsonValueKind.Number && p.TryGetUInt64(out var n) ? n : 0;
    [DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] private static extern bool IsWindow(IntPtr hwnd);

    private void SetMessage(string value)
    {
        value = FormatButtons(value);
        if (message == value) return;
        message = value; PropertyChanged?.Invoke(this, new(nameof(StatusMessage)));
    }

    private void OnCoreChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(CoreHostService.Configuration)) ApplyConfiguration();
        if (e.PropertyName == nameof(CoreHostService.IsConnected) && !core.IsConnected)
        {
            input.Reset(); runtime = default; runtimeAt = 0;
            toolbar.Stop(UiText.Get("核心连接已断开"), restoreGame: true);
            guides.SuspendGamepad(UiText.Get("核心连接已断开"));
        }
    }

    private void ApplyConfiguration()
    {
        var c = core.Configuration;
        bool requestedEnabled = c.GamepadEnabled && !configurationPending;
        if (enabled == requestedEnabled && configuredDevice == c.GamepadControllerIndex &&
            configuredId == c.GamepadDeviceId && configuredLayout == c.GamepadButtonLayout && timer.IsRunning) return;
        enabled = requestedEnabled; configuredDevice = c.GamepadControllerIndex;
        configuredId = c.GamepadDeviceId; configuredLayout = c.GamepadButtonLayout;
        selection.Configure(configuredId, configuredDevice);
        configurationGeneration++;
        selectedDevice = -1; searchAt = 0; runtime = default; runtimeAt = pollAt = 0;
        input.Reset(); toolbar.Stop(UiText.Get("手柄配置已更改"), restoreGame: true); guides.SuspendGamepad(UiText.Get("手柄配置已更改"));
        mapTools?.Feed(new(false, selectedDevice, GamepadButtons.None), Now);
        core.ReportGamepadDiagnostic("configuration", $"enabled={enabled} pending={configurationPending} device={configuredDevice} map=LB:tools,RB:assistant world=LB+B:complete,LB+X:guide");
        lastDiagnosticState = ""; diagnosticAt = lastTickAt = 0;
        if (enabled) { timer.Start(); SetMessage(UiText.Get("正在检测 Xbox / PlayStation 手柄…")); }
        else { timer.Stop(); SetMessage(UiText.Get("手柄适配已关闭")); }
    }

    public void SetConfigurationPending(bool pending)
    {
        configurationPending = pending;
        ApplyConfiguration();
    }

    private GamepadSample Sample(long now)
    {
        if (selectedDevice < 0 && now < searchAt) return new(false, -1, GamepadButtons.None);
        searchAt = now + 1500;
        var sample = selection.Read(devices);
        if (selectedDevice != selection.Handle) { selectedDevice = selection.Handle; input.Reset(); }
        return sample;
    }

    /// <summary>
    /// LB+Start 触发的启停。与首页「开始探索 / 停止探索」按钮共用 CoreHostService.ToggleExplorationAsync。
    /// </summary>
    private async Task ToggleExplorationFromGamepadAsync()
    {
        toggling = true;
        try
        {
            var result = await core.ToggleExplorationAsync(GameWindow.CheckGameWindowSize(), lifetime.Token);
            if (result == ExplorationToggleResult.WindowSizeRejected)
                core.ReportUserError(UiText.Get("没有找到游戏窗口（可能已最小化或太小），无法开始探索（与首页按钮同样的要求）。"));
        }
        catch (Exception exception) when (exception is IOException or InvalidOperationException or ArgumentException or OperationCanceledException)
        { core.ReportUserError(UiText.Get("手柄启停探索失败：") + exception.Message); }
        finally { toggling = false; }
    }

    private void OnTick(DispatcherQueueTimer sender, object args)
    {
        if (disposed || !enabled) return;
        try
        {
            long now = Now;
            long tickGap = lastTickAt == 0 ? 0 : now - lastTickAt;
            lastTickAt = now;
            var sample = Sample(now);
            // 设备号可能在这一刻才被选中；协调器等手柄回中位时读的是同一个号。
            guides.GamepadDevice = selectedDevice < 0 ? 0 : selectedDevice;
            guides.PollGamepadReturn();
            // 启停和弦（LB+Start）**在状态机之外**先处理：核心停止时没有游戏上下文，
            // 状态机不工作，而那一刻恰恰需要用手柄把工具重新打开（这就是"只能停不能开"的原因）。
            if (explorationChord.Observe(sample.Buttons))
            {
                core.ReportGamepadDiagnostic("input-toggle-chord",
                    $"buttons={sample.Buttons} connected={sample.Connected} available={Flag(runtime, "available")} " +
                    $"generation={Number(runtime, "contextGeneration")} foreground={GetForegroundWindow()}");
                if (!toggling) _ = ToggleExplorationFromGamepadAsync();
            }
            var entryButtons = toolbar.HasHost ? sample.Buttons : sample.Buttons & (GamepadButtons.LB | GamepadButtons.RB);
            bool entryChanged = entryButtons != lastEntryButtons;
            lastEntryButtons = entryButtons;
            void Diagnose(string state)
            {
                if (state == lastDiagnosticState && !entryChanged && now < diagnosticAt) return;
                lastDiagnosticState = state; diagnosticAt = now + 5000;
                core.ReportGamepadDiagnostic("input-state", $"state={state} device={selectedDevice} connected={sample.Connected} " +
                    $"buttons={sample.Buttons} lt={sample.LeftTrigger} rt={sample.RightTrigger} " +
                    $"lx={sample.LeftX} ly={sample.LeftY} rx={sample.RightX} ry={sample.RightY} " +
                    $"axesNeutral={sample.AxesNeutral} tickGapMs={tickGap} contextAgeMs={(runtimeAt == 0 ? -1 : now - runtimeAt)} " +
                    $"generation={Number(runtime, "contextGeneration")} available={Flag(runtime, "available")} " +
                    $"bigMap={Flag(runtime, "bigMap")} gameHwnd={Number(runtime, "gameHwnd")} foreground={GetForegroundWindow()}");
            }
            if (!sample.Connected)
            {
                Diagnose("disconnected");
                input.Reset(); guides.SuspendGamepad(UiText.Get("手柄连接已断开"));
                toolbar.Stop(UiText.Get("手柄连接已断开"), restoreGame: true);
                mapTools?.Feed(sample, now);
                SetMessage((selectedDevice < 0 ? UiText.Get("未检测到所选 Xbox / PlayStation 手柄") :
                    selection.WaitingForNeutral && readController(selectedDevice).Connected ? UiText.Get("请先松开按键、扳机并回正摇杆") :
                    UiText.Format($"{selection.Device?.Name ?? UiText.Get("手柄")} 已断开，等待重新连接")) +
                    (devices.Diagnostic.Length == 0 ? "" : " · " + devices.Diagnostic));
                return;
            }
            if (core.IsConnected && !toolbar.IsOpen && now >= pollAt && !querying)
            {
                pollAt = now + 300; _ = RefreshRuntimeAsync();
            }
            if (!core.IsConnected || core.Status.CoreState is not ("running" or "recovering"))
            {
                Diagnose("core-" + core.Status.CoreState);
                input.Reset(); guides.SuspendGamepad(UiText.Get("请先启动游戏叠加"));
                toolbar.Stop(UiText.Get("游戏叠加已停止"), restoreGame: true);
                SetMessage(UiText.Format($"手柄 {selectedDevice + 1} 已连接 · 请先启动游戏叠加"));
                return;
            }

            if (toolbar.HasHost)
            {
                Diagnose(toolbar.IsReturning ? "route-returning" : toolbar.ReturnFailed ? "route-return-failed" : "route-toolbar");
                input.Reset(); toolbar.Tick(sample, now);
                // A leased source HWND stays alive while the guide activates, but
                // cannot intercept guide input after the coordinator confirms it.
                if (toolbar.BlocksGuideInput) return;
            }

            if (mapTools is { IsOpen: true })
            {
                Diagnose(mapTools.IsReturning ? "tools-returning" : mapTools.ReturnFailed ? "tools-return-failed" : "map-tools");
                input.Reset(); mapTools.Feed(sample, now);
                if (mapTools.BlocksGuideInput) return;
            }

            GamepadInputContext context;
            string gate;
            if (guides.IsGamepadSessionOpen || guides.IsStandaloneGamepadGuideOpen || guides.IsGamepadReturnPending)
            {
                context = guides.GetGamepadInputContext();
                gate = "assistant-" + context.Mode;
                if (context.Mode == GamepadInputMode.Disabled && !dispatching && !guides.IsStandaloneGamepadGuideOpening && !guides.IsGamepadReturnPending)
                {
                    guides.SuspendGamepad(UiText.Get("手柄面板已失去焦点")); input.Reset();
                    Diagnose("assistant-unfocused");
                    SetMessage(UiText.Get("面板已暂停，重新打开大地图后进入")); return;
                }
            }
            else
            {
                bool fresh = runtimeAt != 0 && now - runtimeAt < 1200;
                ulong hwnd = Number(runtime, "gameHwnd");
                bool gameFocused = hwnd != 0 && unchecked((ulong)GetForegroundWindow().ToInt64()) == hwnd;
                bool map = fresh && Flag(runtime, "available") && Flag(runtime, "bigMap") && gameFocused;
                bool gameplay = fresh && Flag(runtime, "available") && Flag(runtime, "gameplay") && gameFocused;
                gate = !fresh ? "context-stale" : !Flag(runtime, "available") ? "context-unavailable" :
                    !Flag(runtime, "bigMap") ? "not-map" : !gameFocused ? "game-unfocused" : "map-ready";
                context = map ? new(GamepadInputMode.Map, $"{Number(runtime, "contextGeneration")}:{Text(runtime, "profileId")}") : gameplay ? new(GamepadInputMode.Gameplay,
                        $"{Number(runtime, "contextGeneration")}:{Text(runtime, "profileId")}", CanComplete: true) : default;
                if (gameplay) gate = "gameplay-ready";
                if (!map && !gameplay) SetMessage(UiText.Format($"手柄 {selectedDevice + 1} 已连接 · ") + (gate switch
                {
                    "context-stale" => UiText.Get("等待核心返回最新地图状态"),
                    "context-unavailable" => Text(runtime, "message"),
                    "game-unfocused" => UiText.Get("请切回游戏后操作"),
                    _ => UiText.Get("等待大地图或大世界画面")
                }));
            }
            // LS：手柄开出的攻略窗口 ↔ 游戏 切换聚焦。攻略一打开就重新取一次基线，
            // 避免"玩家握着摇杆按出攻略"在开窗瞬间白送一次切换。
            //
            // 这一段必须在 `if (dispatching)` **之前**：LS 闩锁是纯物理边沿检测，只看"这一刻按下没有"。
            // 聚焦切换本身是异步派遣（几十毫秒），派遣期间如果整个跳过这段，松开 LS 的那一帧就没人看见，
            // 闩锁会停在"还按着"，玩家下一次按下 LS 被当成同一次按住而失效（实机表现：连按两次 LS
            // 只有一次生效）。所以这里只负责**记录边沿**，真正发号仍然等派遣空闲。
            if (guides.IsStandaloneGamepadGuideOpen != guideFocusOwned)
            {
                guideFocusOwned = guides.IsStandaloneGamepadGuideOpen;
                guideFocusToggle.Prime(sample.Buttons);
                guideChord.Reset();
            }
            var focusFired = guideFocusOwned && guideFocusToggle.Observe(sample.Buttons);
            if (dispatching) { Diagnose("dispatching"); input.Reset(); return; }
            if (focusFired && !guides.IsGamepadReturnPending)
            {
                core.ReportGamepadDiagnostic("guide-focus-toggle",
                    $"buttons={sample.Buttons} foreground={GetForegroundWindow()} guideForeground={guides.IsStandaloneGuideForeground}");
                _ = DispatchAsync(GamepadAction.ToggleGuideFocus);
                return;
            }
            // 攻略开着时的两条世界和弦：LB+B 完成附近点位、LB+X 收起这份攻略。
            // 它们不依赖聚焦状态：攻略窗口自己在前台时原生收不到，手柄归游戏时攻略又不解释手柄。
            // 攻略开着，所以 LB+X 一定是"收起"，直接走托管层，不绕原生那条依赖世界观测的路。
            if (guideFocusOwned && !guides.IsGamepadReturnPending && guideChord.Observe(sample) is { } chord)
            {
                var dispatched = chord == GamepadAction.ToggleGuide ? GamepadAction.CloseGuide : chord;
                core.ReportGamepadDiagnostic("guide-world-chord",
                    $"chord={chord} dispatch={dispatched} buttons={sample.Buttons} mode={context.Mode} " +
                    $"foreground={GetForegroundWindow()}");
                _ = DispatchAsync(dispatched);
                return;
            }
            // 攻略窗口开着但聚焦在游戏上：这段输入留给游戏，我们只留 LS（切换聚焦）与上面两条和弦。
            // 单独按 LB 什么都不做——大地图上的"打开工具台"只在大地图生效，不会弹在攻略上面。
            if (context.Mode == GamepadInputMode.GuidePassive)
            {
                input.Reset();
                Diagnose(gate + "/guide-passive");
                SetMessage(UiText.Get("攻略已打开 · LS / B 退出聚焦回到游戏 · LB+X 收起攻略 · LB+B 完成附近点位"));
                return;
            }
            var update = input.Update(sample, context, now);
            Diagnose(gate + (update.WaitingForRelease ? "/release-required" : "/ready"));
            if (Math.Abs(lastHold - update.HoldProgress) > .015 || (lastHold != 0 && update.HoldProgress == 0))
            { lastHold = update.HoldProgress; lastHoldAction = update.HoldAction; guides.SetGamepadHoldProgress(lastHold, lastHoldAction); }
            if (guides.IsStandaloneGamepadGuideOpen)
                SetMessage(update.WaitingForRelease ? UiText.Get("请先松开按键、扳机并回正摇杆") :
                    UiText.Get("攻略窗口 · LS / B 退出聚焦回到游戏 / LB+X 收起攻略 / LB·RB 翻图 / X 放大图片 / 长按 A 完成 / 长按 Y 跳过"));
            else if (guides.IsGamepadSessionOpen)
                SetMessage(update.WaitingForRelease ? UiText.Get("请先松开按键、扳机并回正摇杆") : "点位助手 · A 确认 / B 返回 / X 放大图片 / 长按 A 完成当前点");
            else if (context.Mode == GamepadInputMode.Map)
                SetMessage(update.WaitingForRelease ? UiText.Get("请先松开按键、扳机并回正摇杆") :
                    UiText.Format($"{selection.Device?.Name ?? UiText.Get("手柄")} 已连接 · LB 地图工具台 / RB 点位助手"));
            else if (context.Mode == GamepadInputMode.Gameplay)
                SetMessage(update.WaitingForRelease ? UiText.Get("请先松开按键和扳机") :
                    UiText.Get("大世界 · LB＋B 完成附近点位 / LB＋X 附近或当前路线目标攻略"));
            if (update.Action is { } action) _ = DispatchAsync(action);
        }
        catch (Exception e)
        {
            input.Reset(); guides.SuspendGamepad(UiText.Get("手柄输入已暂停"));
            toolbar.Stop(UiText.Get("手柄输入已暂停"), restoreGame: true);
            core.ReportGamepadDiagnostic("input-error", e.ToString());
            SetMessage(UiText.Get("手柄输入已暂停：") + e.Message);
        }
    }

    private async Task RefreshRuntimeAsync()
    {
        querying = true;
        long configurationVersion = configurationGeneration;
        try
        {
            if (!core.IsConnected || disposed || !enabled) return;
            var result = await core.ExecuteMarkerAsync("markerGetGamepadContext", new { }, lifetime.Token);
            if (disposed || !enabled || configurationVersion != configurationGeneration) return;
            runtime = result.Clone(); runtimeAt = Now;
            if (guides.IsGamepadSessionOpen && !dispatching &&
                (Text(runtime, "profileId") != sessionProfile || Flag(runtime, "gameplay") ||
                 (Text(runtime, "sceneName").Length > 0 && sessionScene.Length > 0 && Text(runtime, "sceneName") != sessionScene) ||
                 Number(runtime, "gameHwnd") != sessionHwnd || !IsWindow(unchecked((IntPtr)(long)sessionHwnd))))
            {
                guides.SuspendGamepad(UiText.Get("地图或点位档案已变化，请重新进入")); input.Reset();
            }
        }
        catch (Exception e) when (e is IOException or InvalidOperationException or OperationCanceledException)
        {
            if (configurationVersion == configurationGeneration) { runtime = default; runtimeAt = 0; }
            if (!disposed && enabled) SetMessage(UiText.Get("手柄已连接，地图状态暂不可用：") + e.Message);
        }
        finally { querying = false; }
    }

    private async Task DispatchAsync(GamepadAction action)
    {
        dispatching = true;
        core.ReportGamepadDiagnostic("action", action.ToString());
        try
        {
            if (action == GamepadAction.OpenToolbar)
            {
                if (mapTools is not null) await mapTools.OpenAsync(runtime.Clone());
                else await toolbar.BeginAsync(runtime.Clone(), selectedDevice);
            }
            else if (action is GamepadAction.CompleteCurrent or GamepadAction.ToggleGuide)
            {
                await core.ExecuteMarkerAsync("markerGamepadWorldAction", new
                {
                    profileId = Text(runtime, "profileId"), contextGeneration = Number(runtime, "contextGeneration"),
                    gameHwnd = Number(runtime, "gameHwnd"),
                    action = action == GamepadAction.CompleteCurrent ? "completeCurrent" : "toggleGuide"
                }, lifetime.Token);
            }
            else if (action == GamepadAction.OpenAssistant)
            {
                sessionProfile = Text(runtime, "profileId"); sessionHwnd = Number(runtime, "gameHwnd");
                sessionScene = Text(runtime, "sceneName");
                await guides.OpenGamepadAsync(runtime.Clone());
                core.ReportGamepadDiagnostic("entry-result", $"opened={guides.IsGamepadSessionOpen} foreground={GetForegroundWindow()}");
            }
            else await guides.HandleGamepadAsync(action);
        }
        catch (Exception e) when (e is IOException or InvalidOperationException or ArgumentException or OperationCanceledException)
        { SetMessage(UiText.Get("手柄操作未完成：") + e.Message); core.ReportUserError(UiText.Get("手柄操作未完成：") + e.Message); }
        finally { dispatching = false; }
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true; timer.Stop(); timer.Tick -= OnTick; core.PropertyChanged -= OnCoreChanged;
        lifetime.Cancel(); lifetime.Dispose(); guides.AcquireGamepadHandoff = null;
        if (mapTools is not null) { mapTools.StatusChanged -= SetMessage; mapTools.Ended -= input.Reset; }
        toolbar.Dispose(); input.Reset(); guides.SuspendGamepad(UiText.Get("手柄输入已停止"));
        guides.FormatGamepadButtons = text => text;
        devices.Dispose();
    }
}
