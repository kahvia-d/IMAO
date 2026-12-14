#nullable enable
using IMao_WinUI.Helpers;
using IMao_WinUI.Models;
using System.Runtime.InteropServices;
using System.Text.Json;

namespace IMao_WinUI.Services;

// Runs before App construction. Only CoreHost starts this process, and only
// while the user's controller or sync needs a managed owner. No XAML dispatcher,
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
            !Guid.TryParseExact(args[2], "B", out var ticket)) throw new IOException("无效的后台服务请求");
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
        core.ServiceEvent += OnMessage;
        core.PropertyChanged += (_, change) =>
        {
            if (change.PropertyName == nameof(core.IsConnected) && !core.IsConnected) stop.Cancel();
        };
        using var startup = CancellationTokenSource.CreateLinkedTokenSource(stop.Token);
        startup.CancelAfter(TimeSpan.FromSeconds(8));
        KuroAutoSyncService? sync = null;
        try
        {
            core.AttachServicesAsync(pid, ticket, startup.Token).GetAwaiter().GetResult();
            var options = setup.Task.WaitAsync(startup.Token).GetAwaiter().GetResult();
            var continuation = options.GetProperty("sync").Deserialize<KuroAutoSyncService.Handoff>();
            if (continuation != null)
            {
                if (core.ActiveLocalAccount?.Id != continuation.Profile)
                    throw new IOException("记录本不匹配");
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
            if (devices != null) Poll(devices, selection);
            else stop.Token.WaitHandle.WaitOne();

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
            }
            using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(2));
            core.SendServiceCommandAsync("serviceFinished", new() { ["sync"] = returned }, deadline.Token)
                .GetAwaiter().GetResult();
            StartupLog.Write("background-services-stopped");
        }
        finally
        {
            sync?.Dispose();
            core.DisposeAsync().AsTask().GetAwaiter().GetResult();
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

    private void Poll(IGamepadDeviceSource devices, GamepadDeviceSelection selection)
    {
        var input = new BackgroundPad();
        Task dispatch = Task.CompletedTask;
        long nextScan = 0;
        while (!stop.IsCancellationRequested)
        {
            while (PeekMessageW(out var msg, 0, 0, 0, 1)) DispatchMessageW(ref msg);
            long now = Environment.TickCount64;
            if (now >= nextScan)
            {
                var sample = selection.Read(devices);
                nextScan = now + (selection.Handle < 0 ? 1500 : 16);
                var snapshot = state;
                var context = snapshot != null && now - snapshot.At < 1200 ? snapshot.Context : default;
                var active = unchecked((ulong)GetForegroundWindow().ToInt64());
                var result = input.Observe(sample, context, active, now);
                if (result.Toggle)
                {
                    core.ReportGamepadDiagnostic("background-input-toggle-chord");
                    core.SendServiceCommandAsync("serviceToggle", new() { ["canStart"] = GameWindow.CheckGameWindowSize() },
                        CancellationToken.None).GetAwaiter().GetResult();
                }
                else if (result.Action is { } action)
                {
                    if (dispatch.IsCompleted || action is GamepadAction.Complete or GamepadAction.SkipGuideStop
                        or GamepadAction.CloseGuide or GamepadAction.ToggleGuideFocus)
                        dispatch = DispatchAsync(action, context);
                }
                else if (context.ValueKind == JsonValueKind.Object && context.TryGetProperty("nativeGuide", out _) &&
                    dispatch.IsCompleted && (Math.Abs(input.Progress - sentProgress) >= .08 ||
                        (input.Progress == 0 && sentProgress != 0)))
                {
                    sentProgress = input.Progress;
                    dispatch = DispatchAsync(null, context);
                }
            }
            stop.Token.WaitHandle.WaitOne((int)Math.Clamp(nextScan - Environment.TickCount64, 1, 50));
        }
        dispatch.GetAwaiter().GetResult();
    }

    private double sentProgress;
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
                    ["profileId"] = profileId, ["gameHwnd"] = gameHwnd, ["progress"] = sentProgress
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
