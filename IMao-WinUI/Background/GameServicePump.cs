#nullable enable
using System.Collections.Concurrent;
using IMao_WinUI.Models;
using IMao_WinUI.Helpers;

namespace IMao_WinUI.Services;

// Win32 and SDL are both affine to the service thread. Keep continuations
// there too, without a Microsoft.UI.Xaml.Application or a second UI thread.
internal sealed class GameServicePump(CoreHostService core) : SynchronizationContext, IDisposable
{
    private readonly ConcurrentQueue<Action> callbacks = new();
    private readonly AutoResetEvent ready = new(false);
    private MapToolsController? tools;
    private FilterSelectionService? filters;
    private long nextTick;
    private bool disposed, closing;
    internal GamepadButtonLayout DetectedLayout { get; set; } = GamepadButtonLayout.Xbox;
    internal bool Open => tools?.IsOpen == true;
    internal WaitHandle Ready => ready;
    public override void Post(SendOrPostCallback d, object? state) => Enqueue(() => d(state));
    internal void Enqueue(Action action)
    {
        lock (callbacks)
        {
            if (disposed) return;
            callbacks.Enqueue(action);
            ready.Set();
        }
    }
    internal void EnsureTools()
    {
        if (tools != null || closing) return;
        filters = new FilterSelectionService(core);
        tools = new MapToolsController(core, filters);
        tools.StatusChanged += message => core.ReportGamepadDiagnostic("game-tools-notice", message);
        StartupLog.Write("background-game-tools-ready");
    }
    internal void Run(Action? processMessages = null, GamepadSample? sample = null)
    {
        var previous = Current;
        SetSynchronizationContext(this);
        try
        {
            for (int n=0; n<96 && callbacks.TryDequeue(out var next); ++n) next();
            processMessages?.Invoke();
            long now = Environment.TickCount64;
            if (now >= nextTick) { nextTick = now+45; tools?.Tick(); }
            if (sample.HasValue && !closing) tools?.Feed(sample.Value,now);
        }
        finally { SetSynchronizationContext(previous); }
    }
    internal void Finish(Task dispatch, Action processMessages)
    {
        closing=true;
        // No lock on an async operation that can continue on this pump.
        // Finish in-flight filter writes before the restored owner loads them.
        Task? close=null;
        Run(() => close=tools?.CloseAsync("正在返回主界面",true));
        var end=Environment.TickCount64+1300;
        do
        {
            Run(processMessages);
            if ((close?.IsCompleted ?? true) && dispatch.IsCompleted && callbacks.IsEmpty &&
                !(filters?.IsSynchronizing ?? false) && !Open) break;
            if (Environment.TickCount64>=end)
                throw new TimeoutException("后台工具台关闭超时");
            ready.WaitOne(8);
        } while (true);
        dispatch.GetAwaiter().GetResult();
        close?.GetAwaiter().GetResult();
    }
    public void Dispose()
    {
        core.ServiceDispatch=null;
        core.EnsureGameTools=null;
        tools?.Dispose();
        filters?.Dispose();
        lock (callbacks) { disposed=true; ready.Dispose(); }
    }
}
