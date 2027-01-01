using IMao_WinUI.Core.Helpers;
#nullable enable
using IMao_WinUI.Helpers;
using IMao_WinUI.Models;
using System.Runtime.InteropServices;
using System.Text.Json;

namespace IMao_WinUI.Services;

// Runs before App construction. Only CoreHost starts this process, and only
// while controller, sync or map tools need a managed owner. No XAML dispatcher,
// updater, account selection, browser registration or second core.
internal sealed class BackgroundServices
{
    private readonly CoreHostService core = new();
    private readonly TaskCompletionSource<JsonElement> setup = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private readonly TaskCompletionSource begin = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private readonly CancellationTokenSource stop = new();
    private volatile InputState? state;
    private sealed record InputState(JsonElement Context, long At);

    internal static void Run(string[] args)
    {
        if (args.Length != 3 || !int.TryParse(args[1], out int pid) || pid <= 0 ||
            !Guid.TryParseExact(args[2], "B", out var ticket)) throw new IOException(UiText.Get("无效的后台服务请求"));
        new BackgroundServices().Serve(pid, ticket);
    }

    private void OnMessage(JsonElement value)
    {
        switch (value.GetProperty("type").GetString())
        {
            case "serviceSetup": setup.TrySetResult(value.GetProperty("options")); break;
            case "serviceBegin": begin.TrySetResult(); break;
            case "serviceInput": state = new(value.GetProperty("context"), Environment.TickCount64); break;
            case "serviceStop": stop.Cancel(); break;
        }
    }

    private void Serve(int pid, Guid ticket)
    {
        using var lifetime = stop;
        void OnConnectionChanged(object? sender, System.ComponentModel.PropertyChangedEventArgs change)
        {
            if (change.PropertyName == nameof(core.IsConnected) && !core.IsConnected) stop.Cancel();
        }
        core.ServiceEvent += OnMessage;
        core.PropertyChanged += OnConnectionChanged;
        using var startup = CancellationTokenSource.CreateLinkedTokenSource(stop.Token);
        startup.CancelAfter(TimeSpan.FromSeconds(8));
        KuroAutoSyncService? sync = null;
        try
        {
            core.AttachServicesAsync(pid, ticket, startup.Token).GetAwaiter().GetResult();
            var options = setup.Task.WaitAsync(startup.Token).GetAwaiter().GetResult();
            ResourceSessionPaths.UseServiceRoots(options.GetProperty("mapDataRoot").GetString()!,
                options.GetProperty("mapIconRoot").GetString()!, options.GetProperty("strict").GetBoolean());
            if ((core.ActiveLocalAccount?.Id ?? "local") != options.GetProperty("profileId").GetString())
                throw new IOException(UiText.Get("后台记录本已变化"));
            using var pump = new GameServicePump(core);
            core.ServiceDispatch = pump.Enqueue;
            core.EnsureGameTools = pump.EnsureTools;
            var continuation = options.GetProperty("sync").Deserialize<KuroAutoSyncService.Handoff>();
            if (continuation != null)
            {
                if (core.ActiveLocalAccount?.Id != continuation.Profile)
                    throw new IOException(UiText.Get("记录本不匹配"));
                var progress = new KuroProgressSyncService(core, new KuroWebDavCredentialSyncService());
                sync = new KuroAutoSyncService(progress, null, core);
            }

            using var devices = options.GetProperty("gamepad").GetBoolean() ? new ControllerDeviceSource() : null;
            var selection = new GamepadDeviceSelection();
            if (devices != null)
            {
                selection.Configure(options.GetProperty("device").GetString() ?? "", options.GetProperty("index").GetInt32());
                devices.GetDevices(); // Initialize SDL on the same thread that pumps its messages.
                if (devices.Diagnostic.Length > 0) core.ReportGamepadDiagnostic("background-device", devices.Diagnostic);
            }
            core.SendServiceCommandAsync("serviceReady", null, startup.Token).GetAwaiter().GetResult();
            begin.Task.WaitAsync(startup.Token).GetAwaiter().GetResult();
            if (sync != null) sync.ResumeHandoff(continuation!);
            StartupLog.Write($"background-services-started gamepad={devices != null} automatic={sync != null}");
            Poll(devices, selection, pump);

            if (!core.IsConnected) return;
            // Let an in-flight push finish before the restored shell takes over.
            // The native outbox keeps any unacknowledged revisions on cancellation.
            KuroAutoSyncService.Handoff? returned = null;
            if (sync != null)
            {
                var until = Environment.TickCount64 + 1000;
                while ((returned = sync.PrepareHandoffAsync().GetAwaiter().GetResult()) == null &&
                       Environment.TickCount64 < until) Thread.Sleep(20);
                if (returned == null) StartupLog.Write("background-sync-drain-timeout");
                sync.Dispose();
                sync = null;
            }
            using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(2));
            core.SendServiceCommandAsync("serviceFinished", new() { ["sync"] = returned }, deadline.Token)
                .GetAwaiter().GetResult();
            StartupLog.Write("background-services-stopped");
        }
        finally
        {
            core.ServiceEvent -= OnMessage;
            core.PropertyChanged -= OnConnectionChanged;
            try { sync?.Dispose(); }
            finally { core.DisposeAsync().AsTask().GetAwaiter().GetResult(); }
        }
    }

    // SDL's device change notifications are delivered to the initializing
    // thread. Pump just its Win32 messages without starting an application.
    [StructLayout(LayoutKind.Sequential)]
    private struct Message
    {
        public nint Window;
        public uint Id;
        public nuint W;
        public nint L;
        public uint Time;
        public int X, Y;
        public uint Private;
    }
    [DllImport("user32.dll")] private static extern bool PeekMessageW(out Message msg, nint window, uint min, uint max, uint remove);
    [DllImport("user32.dll")] private static extern nint DispatchMessageW(ref Message msg);
    [DllImport("user32.dll")] private static extern nint GetForegroundWindow();
    [DllImport("user32.dll", ExactSpelling = true)]
    private static extern uint MsgWaitForMultipleObjectsEx(uint count, nint[] handles, uint milliseconds, uint wakeMask, uint flags);

    [DllImport("user32.dll")] private static extern bool TranslateMessage(ref Message msg);
    private static void Messages()
    {
        while (PeekMessageW(out var msg, 0, 0, 0, 1))
        {
            if (GameToolsWindow.LeaveEditor(msg.Window,msg.Id,msg.W)) continue;
            TranslateMessage(ref msg);
            DispatchMessageW(ref msg);
        }
    }

    private void Poll(IGamepadDeviceSource? devices, GamepadDeviceSelection selection, GameServicePump pump)
    {
        var input = new BackgroundPad();
        long nextScan = 0;
        // User configuration is stable throughout this handoff. Only the
        // active controller family can change without restoring the shell.
        var configured = core.Configuration.GamepadButtonLayout;
        Task<GamepadButtonLayout?>? layout = null;
        long retryLayout = 0;
        bool wasConnected = false;
        // 用 MsgWaitForMultipleObjectsEx 同时监听内核事件与 Win32 消息队列（WM_TIMER / WM_PAINT / 滚轮），
        // 做到有动画/输入时 <0.1ms 秒醒满帧 60FPS、静止时完全阻塞 0% CPU。
        var stopHandle = stop.Token.WaitHandle.SafeWaitHandle;
        var readyHandle = pump.Ready.SafeWaitHandle;
        bool stopRef = false, readyRef = false;
        try
        {
            stopHandle.DangerousAddRef(ref stopRef);
            readyHandle.DangerousAddRef(ref readyRef);
            nint[] waitHandles = [stopHandle.DangerousGetHandle(), readyHandle.DangerousGetHandle()];
            while (!stop.IsCancellationRequested)
            {
                pump.Run(Messages);
                long now = Environment.TickCount64;
                if (devices != null && now >= nextScan)
                {
                    var sample = selection.Read(devices);
                    if (!sample.Connected && wasConnected)
                    {
                        wasConnected = false;
                        sentProgress = 0;
                        sentHoldAction = null;
                        pump.TrackDispatch(CancelPadAsync());
                    }
                    else if (sample.Connected) wasConnected = true;
                    pump.DetectedLayout = selection.Device?.Layout ?? GamepadButtonLayout.Xbox;
                    var current = configured == GamepadButtonLayout.Auto ? pump.DetectedLayout : configured;
                    if (layout == null || (layout.IsCompletedSuccessfully && layout.Result != current &&
                        (layout.Result != null || now >= retryLayout)))
                    {
                        layout = SetLayoutAsync(current);
                        retryLayout = now + 1500;
                    }
                    nextScan = now + (selection.Handle < 0 ? 1500 : 16);
                    var snapshot = state;
                    var context = snapshot != null && now - snapshot.At < 1200 ? snapshot.Context : default;
                    var active = unchecked((ulong)GetForegroundWindow().ToInt64());
                    if (!sample.Neutral || context.ValueKind==JsonValueKind.Object && context.TryGetProperty("nativeGuide",out _))
                        pump.ObserveActivity(now);
                    if (pump.Open) pump.Run(sample:sample);
                    var result = input.Observe(sample, pump.Open ? default : context, active, now);
                    if (result.Toggle)
                    {
                        core.ReportGamepadDiagnostic("background-input-toggle-chord");
                        pump.TrackDispatch(ToggleAsync(GameWindow.CheckGameWindowSize()));
                    }
                    else if (result.Action is { } action)
                    {
                        if (pump.DispatchIdle || action is GamepadAction.Complete or GamepadAction.SkipGuideStop
                            or GamepadAction.FinishCommittedHold or GamepadAction.CompleteAll
                            or GamepadAction.CloseGuide or GamepadAction.ToggleGuideFocus)
                            pump.TrackDispatch(DispatchAsync(action, context));
                    }
                    else if (context.ValueKind == JsonValueKind.Object && context.TryGetProperty("nativeGuide", out _) &&
                        pump.DispatchIdle && (Math.Abs(input.Progress - sentProgress) >= .08 ||
                            (input.Progress == 0 && sentProgress != 0) ||
                            input.HoldAction != sentHoldAction))
                    {
                        sentProgress = input.Progress;
                        sentHoldAction = input.HoldAction;
                        pump.TrackDispatch(DispatchAsync(null, context));
                    }
                }
                var sleep = devices == null ? 200u : (uint)Math.Clamp(nextScan - Environment.TickCount64, 1, 50);
                // QS_ALLINPUT (0x04FF) + MWMO_INPUTAVAILABLE (0x0004)：队列已有消息时立即返回，不空睡。
                MsgWaitForMultipleObjectsEx(2, waitHandles, sleep, 0x04FF, 0x0004);
            }
        }
        finally
        {
            if (readyRef) readyHandle.DangerousRelease();
            if (stopRef) stopHandle.DangerousRelease();
        }
        if (layout != null) pump.TrackDispatch(layout);
        pump.Finish(Messages);
    }
    private async Task<GamepadButtonLayout?> SetLayoutAsync(GamepadButtonLayout layout)
    {
        try
        {
            await core.SendServiceCommandAsync("servicePadLayout",
                new() { ["playStation"] = layout == GamepadButtonLayout.PlayStation }, stop.Token);
            return layout;
        }
        catch (OperationCanceledException) when (stop.IsCancellationRequested) { }
        catch (Exception ex) { core.ReportGamepadDiagnostic("background-layout-failed", ex.GetType().Name); }
        return null;
    }

    private async Task ToggleAsync(bool canStart)
    {
        try { await core.SendServiceCommandAsync("serviceToggle",new() { ["canStart"]=canStart },stop.Token); }
        catch (OperationCanceledException) when (stop.IsCancellationRequested) { }
        catch (Exception ex) { core.ReportGamepadDiagnostic("background-toggle-failed", ex.GetType().Name); }
    }

    private double sentProgress;
    private GamepadAction? sentHoldAction;

    private async Task CancelPadAsync()
    {
        try { await core.SendServiceCommandAsync("serviceCancelPad", new(), stop.Token); }
        catch (OperationCanceledException) when (stop.IsCancellationRequested) { }
        catch (Exception ex) { core.ReportGamepadDiagnostic("background-cancel-pad-failed", ex.GetType().Name); }
    }

    private async Task DispatchAsync(GamepadAction? action, JsonElement context)
    {
        try
        {
            var profileId = context.GetProperty("profileId").GetString();
            var contextGeneration = context.GetProperty("contextGeneration").GetUInt64();
            var gameHwnd = context.GetProperty("gameHwnd").GetUInt64();
            if (action.HasValue) core.ReportGamepadDiagnostic("background-action", action.Value.ToString());
            if (action != GamepadAction.CompleteCurrent && context.TryGetProperty("nativeGuide", out var guide))
                await core.SendServiceCommandAsync("serviceGuide", new()
                {
                    ["action"] = action?.ToString() ?? "Hold", ["token"] = guide.GetProperty("token").GetUInt64(),
                    ["profileId"] = profileId, ["gameHwnd"] = gameHwnd, ["progress"] = sentProgress,
                    ["holdAction"] = sentHoldAction?.ToString() ?? ""
                }, stop.Token);
            else if (action is GamepadAction.CompleteCurrent or GamepadAction.ToggleGuide)
                await core.ExecuteConnectedMarkerAsync("markerGamepadWorldAction", new
                {
                    profileId, contextGeneration, gameHwnd,
                    action = action == GamepadAction.CompleteCurrent ? "completeCurrent" : "toggleGuide"
                }, stop.Token);
            else if (action is GamepadAction.OpenAssistant or GamepadAction.OpenToolbar)
                await core.SendServiceCommandAsync("serviceOpen", new()
                {
                    ["action"] = action.ToString(), ["profileId"] = profileId,
                    ["contextGeneration"] = contextGeneration, ["gameHwnd"] = gameHwnd
                }, stop.Token);
        }
        catch (OperationCanceledException) when (stop.IsCancellationRequested) { }
        catch (Exception ex) { core.ReportGamepadDiagnostic("background-action-failed", ex.GetType().Name); }
    }
}
