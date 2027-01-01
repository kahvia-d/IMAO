using IMao_WinUI.Core.Helpers;
using IMao_WinUI.Models;
using Microsoft.UI.Dispatching;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text.Json;

namespace IMao_WinUI.Services;

// 桌面端手柄输入服务：与轻量后台共用同一套 BackgroundPad 状态机与核心常驻 NativeGuide 协议，
// 保证桌面模式与轻量托盘模式下所有局内浮窗、键帽布局与和弦语义完全一致。
public sealed class GamepadInputService : INotifyPropertyChanged, IDisposable
{
    private readonly CoreHostService core;
    private readonly MarkerGuideCoordinator guides;
    private readonly IMapToolsController? mapTools;
    private readonly Func<int, GamepadSample> readController;
    private readonly IGamepadDeviceSource devices;
    private readonly GamepadDeviceSelection selection = new();
    private readonly BackgroundPad pad = new();
    private readonly DispatcherQueueTimer timer;
    private readonly CancellationTokenSource lifetime = new();
    private CancellationTokenSource padSession = new();

    private string configuredId = "";
    private GamepadButtonLayout configuredLayout;
    private JsonElement runtime;
    private long runtimeAt, pollAt, searchAt;
    private int selectedDevice = -1;
    private bool querying, dispatching, disposed, enabled, configurationPending, toggling, wasConnected;
    private int configuredDevice = -1;
    private string message = UiText.Get("手柄适配已关闭");
    private long configurationGeneration;
    private double lastHold;
    private GamepadAction? lastHoldAction;
    private long lastTickAt, diagnosticAt, holdErrorAt;
    private string lastDiagnosticState = "";
    private GamepadButtons lastEntryButtons;

    public IReadOnlyList<GamepadDeviceInfo> GetDevices() => devices.GetDevices();
    public GamepadButtonLayout ButtonLayout => configuredLayout == GamepadButtonLayout.Auto
        ? selection.Device?.Layout ?? GamepadButtonLayout.Xbox : configuredLayout;
    public string FormatButtons(string text) => GamepadLabels.Format(text, ButtonLayout);

    public event PropertyChangedEventHandler? PropertyChanged;
    public string StatusMessage => message;
    internal int SelectedDevice => selectedDevice;
    internal string SelectedId => selection.Device?.Id ?? configuredId;
    internal bool NeedsShell => configurationPending || dispatching || toggling;
    internal void PauseInput() => timer.Stop();
    internal void ResumeInput() { if (enabled && !disposed) timer.Start(); }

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
        this.core = core;
        this.guides = guides;
        this.mapTools = mapTools;
        if (mapTools is not null) mapTools.StatusChanged += SetMessage;
        this.devices = devices ?? throw new ArgumentNullException(nameof(devices));
        readController = devices.Read;
        guides.FormatGamepadButtons = FormatButtons;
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
    private static bool HasNativeGuide(JsonElement value, out JsonElement guide)
    {
        if (value.ValueKind == JsonValueKind.Object && value.TryGetProperty("nativeGuide", out guide) &&
            guide.ValueKind == JsonValueKind.Object) return true;
        guide = default;
        return false;
    }

    [DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();

    private void SetMessage(string value)
    {
        value = FormatButtons(value);
        if (message == value) return;
        message = value;
        PropertyChanged?.Invoke(this, new(nameof(StatusMessage)));
    }

    private void OnCoreChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(CoreHostService.Configuration)) ApplyConfiguration();
        if (e.PropertyName == nameof(CoreHostService.IsConnected) && !core.IsConnected)
        {
            runtime = default; runtimeAt = 0; lastHold = 0;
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
        selectedDevice = -1; searchAt = 0; runtime = default; runtimeAt = pollAt = 0; lastHold = 0; lastHoldAction = null;
        ResetPadSession(notifyCore: !enabled || wasConnected);
        wasConnected = false;
        mapTools?.Feed(new(false, selectedDevice, GamepadButtons.None), Now);
        _ = guides.SyncPadLayoutAsync(ButtonLayout == GamepadButtonLayout.PlayStation);
        core.ReportGamepadDiagnostic("configuration", $"enabled={enabled} pending={configurationPending} device={configuredDevice}");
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
        if (selectedDevice != selection.Handle)
        {
            selectedDevice = selection.Handle;
            ResetPadSession(notifyCore: selectedDevice < 0 && wasConnected);
            _ = guides.SyncPadLayoutAsync(ButtonLayout == GamepadButtonLayout.PlayStation);
        }
        return sample;
    }

    // 断连、禁用或切换手柄设备时取消在途手柄会话请求，并通知常驻 NativeGuide 收起手柄开启的助手与充能进度。
    private void ResetPadSession(bool notifyCore)
    {
        var previous = padSession;
        padSession = CancellationTokenSource.CreateLinkedTokenSource(lifetime.Token);
        try { previous.Cancel(); } catch { }
        previous.Dispose();
        lastHold = 0;
        lastHoldAction = null;
        if (notifyCore && !disposed && core.IsConnected)
            _ = NotifyCancelPadAsync();
    }

    private async Task NotifyCancelPadAsync()
    {
        try { await core.SendGuideCommandAsync("serviceCancelPad", new(), lifetime.Token); }
        catch (Exception ex) when (ex is IOException or InvalidOperationException or OperationCanceledException)
        { core.ReportGamepadDiagnostic("native-guide-cancel-pad", ex.Message); }
    }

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
            ulong foreground = unchecked((ulong)GetForegroundWindow().ToInt64());

            var entryButtons = sample.Buttons & (GamepadButtons.LB | GamepadButtons.RB);
            bool entryChanged = entryButtons != lastEntryButtons;
            lastEntryButtons = entryButtons;
            void Diagnose(string state)
            {
                if (state == lastDiagnosticState && !entryChanged && now < diagnosticAt) return;
                lastDiagnosticState = state; diagnosticAt = now + 5000;
                core.ReportGamepadDiagnostic("input-state", $"state={state} device={selectedDevice} connected={sample.Connected} " +
                    $"buttons={sample.Buttons} tickGapMs={tickGap} contextAgeMs={(runtimeAt == 0 ? -1 : now - runtimeAt)} " +
                    $"generation={Number(runtime, "contextGeneration")} available={Flag(runtime, "available")} " +
                    $"bigMap={Flag(runtime, "bigMap")} gameHwnd={Number(runtime, "gameHwnd")} foreground={foreground}");
            }

            // 同步当前识别到的 PS/Xbox 键位给常驻 NativeGuide
            _ = guides.SyncPadLayoutAsync(ButtonLayout == GamepadButtonLayout.PlayStation);

            if (!sample.Connected)
            {
                Diagnose("disconnected");
                if (wasConnected)
                {
                    wasConnected = false;
                    ResetPadSession(notifyCore: true);
                }
                pad.Observe(sample, default, foreground, now);
                mapTools?.Feed(sample, now);
                SetMessage((selectedDevice < 0 ? UiText.Get("未检测到所选 Xbox / PlayStation 手柄") :
                    selection.WaitingForNeutral && readController(selectedDevice).Connected ? UiText.Get("请先松开按键、扳机并回正摇杆") :
                    UiText.Format($"{selection.Device?.Name ?? UiText.Get("手柄")} 已断开，等待重新连接")) +
                    (devices.Diagnostic.Length == 0 ? "" : " · " + devices.Diagnostic));
                return;
            }
            wasConnected = true;

            bool nativeOpen = HasNativeGuide(runtime, out var nativeGuide);
            if (core.IsConnected && now >= pollAt && !querying)
            {
                // 攻略/候选窗打开时高频刷新上下文（50ms），空闲态低频轮询（250ms）。
                pollAt = now + (nativeOpen ? 50 : 250);
                _ = RefreshRuntimeAsync();
            }

            if (mapTools is { IsOpen: true })
            {
                Diagnose(mapTools.IsReturning ? "tools-returning" : mapTools.ReturnFailed ? "tools-return-failed" : "map-tools");
                mapTools.Feed(sample, now);
                if (mapTools.BlocksGuideInput)
                {
                    // 工具台打开期间屏蔽普通大地图/攻略操作，但保持全局 LB+Start 启停和弦有效。
                    var (toggleInTools, _) = pad.Observe(sample, default, foreground, now);
                    if (toggleInTools && !toggling) _ = ToggleExplorationFromGamepadAsync();
                    return;
                }
            }

            // 复用共享 BackgroundPad 状态机观察 LB+Start 启停和弦、NativeGuide 攻略/助手/候选输入与大地图/大世界快捷键。
            bool coreRunning = core.IsConnected && core.Status.CoreState is "running" or "recovering";
            bool fresh = coreRunning && runtimeAt != 0 && now - runtimeAt < 1200;
            var effectiveContext = fresh ? runtime : default;
            var (toggleFired, action) = pad.Observe(sample, effectiveContext, foreground, now);
            if (toggleFired && !toggling) _ = ToggleExplorationFromGamepadAsync();

            if (!coreRunning)
            {
                Diagnose("core-" + core.Status.CoreState);
                SetMessage(UiText.Format($"手柄 {selectedDevice + 1} 已连接 · 请先启动游戏叠加"));
                return;
            }

            // FinishCommittedHold 属于紧跟 Complete/SkipGuideStop 之后的松键关窗指令：绝不能因上一条提交尚在 dispatching 被静默丢弃。
            if (action == GamepadAction.FinishCommittedHold && fresh && HasNativeGuide(effectiveContext, out nativeGuide))
            {
                _ = SendNativeGuideActionImmediateAsync(effectiveContext.Clone(), nativeGuide.Clone(), "FinishCommittedHold", padSession.Token);
                return;
            }

            if (dispatching) { Diagnose("dispatching"); return; }

            if (fresh && HasNativeGuide(effectiveContext, out nativeGuide))
            {
                if (Math.Abs(lastHold - pad.Progress) > 0.02 || (lastHold > 0 && pad.Progress == 0) || lastHoldAction != pad.HoldAction)
                {
                    lastHold = pad.Progress;
                    lastHoldAction = pad.HoldAction;
                    _ = SendNativeGuideHoldAsync(effectiveContext.Clone(), nativeGuide.Clone(), lastHold, lastHoldAction, padSession.Token);
                }
                bool isList = Flag(nativeGuide, "list");
                SetMessage(isList
                    ? UiText.Get("点位选择 · A 确认 / B 返回游戏 / 长按 X 一键收集")
                    : UiText.Get("攻略窗口 · LS 切换聚焦 / LB·RB 翻图 / X 放大图片 / 长按 A 完成 / LB+X 收起"));
                Diagnose(isList ? "native-list" : "native-guide");
            }
            else
            {
                lastHold = 0;
                lastHoldAction = null;
                ulong hwnd = Number(runtime, "gameHwnd");
                bool gameFocused = hwnd != 0 && foreground == hwnd;
                if (fresh && Flag(runtime, "available") && Flag(runtime, "bigMap") && gameFocused)
                {
                    Diagnose("map-ready");
                    SetMessage(UiText.Format($"{selection.Device?.Name ?? UiText.Get("手柄")} 已连接 · LB 地图工具台 / RB 点位助手"));
                }
                else if (fresh && Flag(runtime, "available") && Flag(runtime, "gameplay") && gameFocused)
                {
                    Diagnose("gameplay-ready");
                    SetMessage(UiText.Get("大世界 · LB＋B 完成附近点位 / LB＋X 附近或当前路线目标攻略"));
                }
                else
                {
                    Diagnose(!fresh ? "context-stale" : !gameFocused ? "game-unfocused" : "waiting");
                    SetMessage(UiText.Format($"手柄 {selectedDevice + 1} 已连接 · ") +
                        (!fresh ? UiText.Get("等待核心返回最新地图状态") : !gameFocused ? UiText.Get("请切回游戏后操作") : UiText.Get("等待大地图或大世界画面")));
                }
            }

            if (action is { } fired) _ = DispatchAsync(fired);
        }
        catch (Exception e)
        {
            core.ReportGamepadDiagnostic("input-error", e.ToString());
            SetMessage(UiText.Get("手柄输入已暂停：") + e.Message);
        }
    }

    private async Task SendNativeGuideActionImmediateAsync(JsonElement ctx, JsonElement nativeGuide, string actionName, CancellationToken ct)
    {
        try
        {
            await core.SendGuideCommandAsync("serviceGuide", new()
            {
                ["token"] = Number(nativeGuide, "token"),
                ["gameHwnd"] = Number(ctx, "gameHwnd"),
                ["profileId"] = Text(ctx, "profileId"),
                ["action"] = actionName
            }, ct);
            pollAt = 0;
        }
        catch (OperationCanceledException) { }
        catch (Exception ex) { core.ReportGamepadDiagnostic("native-guide-finish-failed", ex.Message); }
    }

    private async Task SendNativeGuideHoldAsync(JsonElement ctx, JsonElement nativeGuide, double progress, GamepadAction? holdAction, CancellationToken ct)
    {
        try
        {
            await core.SendGuideCommandAsync("serviceGuide", new()
            {
                ["token"] = Number(nativeGuide, "token"),
                ["gameHwnd"] = Number(ctx, "gameHwnd"),
                ["profileId"] = Text(ctx, "profileId"),
                ["action"] = "Hold",
                ["progress"] = progress,
                ["holdAction"] = holdAction?.ToString() ?? ""
            }, ct);
        }
        catch (OperationCanceledException) { }
        catch (Exception ex)
        {
            long now = Now;
            if (now >= holdErrorAt)
            {
                holdErrorAt = now + 3000;
                core.ReportGamepadDiagnostic("native-guide-hold-failed", ex.Message);
            }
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
            runtime = result.Clone();
            runtimeAt = Now;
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
        var sessionToken = padSession.Token;
        core.ReportGamepadDiagnostic("action", action.ToString());
        try
        {
            if (action == GamepadAction.OpenToolbar)
            {
                if (mapTools is not null) await mapTools.OpenAsync(runtime.Clone());
            }
            else if (action is GamepadAction.CompleteCurrent or GamepadAction.ToggleGuide)
            {
                await core.ExecuteMarkerAsync("markerGamepadWorldAction", new
                {
                    profileId = Text(runtime, "profileId"),
                    contextGeneration = Number(runtime, "contextGeneration"),
                    gameHwnd = Number(runtime, "gameHwnd"),
                    action = action == GamepadAction.CompleteCurrent ? "completeCurrent" : "toggleGuide"
                }, sessionToken);
            }
            else if (action == GamepadAction.OpenAssistant)
            {
                await core.SendGuideCommandAsync("serviceOpen", new()
                {
                    ["action"] = "OpenAssistant",
                    ["profileId"] = Text(runtime, "profileId"),
                    ["contextGeneration"] = Number(runtime, "contextGeneration"),
                    ["gameHwnd"] = Number(runtime, "gameHwnd")
                }, sessionToken);
            }
            else if (HasNativeGuide(runtime, out var nativeGuide))
            {
                await core.SendGuideCommandAsync("serviceGuide", new()
                {
                    ["token"] = Number(nativeGuide, "token"),
                    ["gameHwnd"] = Number(runtime, "gameHwnd"),
                    ["profileId"] = Text(runtime, "profileId"),
                    ["action"] = action.ToString()
                }, sessionToken);
                // 操作完成后主动拉取最新攻略上下文，减少下一帧响应延迟
                pollAt = 0;
            }
        }
        catch (OperationCanceledException) when (sessionToken.IsCancellationRequested && !lifetime.IsCancellationRequested)
        {
            // 手柄断连或切设备主动取消了本次在途操作，不向玩家弹出虚假失败报错。
        }
        catch (Exception e) when (e is IOException or InvalidOperationException or ArgumentException or OperationCanceledException)
        {
            SetMessage(UiText.Get("手柄操作未完成：") + e.Message);
            core.ReportUserError(UiText.Get("手柄操作未完成：") + e.Message);
        }
        finally { dispatching = false; }
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        timer.Stop();
        timer.Tick -= OnTick;
        core.PropertyChanged -= OnCoreChanged;
        lifetime.Cancel();
        padSession.Dispose();
        lifetime.Dispose();
        if (mapTools is not null) mapTools.StatusChanged -= SetMessage;
        guides.FormatGamepadButtons = text => text;
        devices.Dispose();
    }
}
