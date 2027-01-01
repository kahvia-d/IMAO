using IMao_WinUI.Core.Helpers;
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
    // Resource roots and locale are fixed for this worker. Keep only the
    // immutable names, groups and paths; never cache selections or bitmaps.
    private MapFilterCatalog? catalog;
    private long nextTick, idleSince, lastInput;
    private bool reclaimPending;
    internal void ObserveActivity(long now) => lastInput=now;
    private string lastPage="route";
    private bool disposed, closing;
    private GamepadButtonLayout detectedLayout=GamepadButtonLayout.Xbox;
    internal GamepadButtonLayout DetectedLayout
    {
        get => detectedLayout;
        set
        {
            if (detectedLayout==value) return;
            detectedLayout=value;
            tools?.RefreshPadHints();
        }
    }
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
        idleSince=0;
        tools = new MapToolsController(core, () => filters ??= new FilterSelectionService(core,catalog), lastPage);
        tools.StatusChanged += message => core.ReportGamepadDiagnostic("game-tools-notice", message);
        StartupLog.Write("background-game-tools-ready");
    }
    // A pad or sync worker can stay alive for hours. Keep a short reopen
    // window, then drop subscriptions and mutable selection state. A route
    // loan or a pending write must keep its original owner until settled.
    private void RetireIdleTools(long now)
    {
        if (closing || tools is null || !tools.CanRetire || !callbacks.IsEmpty ||
            filters is { IsSynchronizing:true } or { IsSyncPending:true } or { HasSaveError:true })
        {
            idleSince=0;
            return;
        }
        if (idleSince==0) idleSince=now;
        if (now-idleSince<8000) return;
        lastPage=tools.LastPage;
        tools.Dispose();
        tools=null;
        bool used=filters!=null;
        if (filters?.Catalog is { HasOfficialCatalog:true, Warnings.Count:0 } current) catalog=current;
        filters?.Dispose();
        filters=null;
        idleSince=0;
        reclaimPending |= used;
        StartupLog.Write($"background-game-tools-retired cached={catalog!=null} pending={reclaimPending}");
    }
    // Retirement may coincide with an active guide. Retry after the next quiet
    // interval, outside the disposal stack, at most once per retired session.
    private void ReclaimIdleBuffers(long now)
    {
        if (!reclaimPending || closing || tools!=null || now-lastInput<=1500 || !callbacks.IsEmpty) return;
        reclaimPending=false;
        long start=System.Diagnostics.Stopwatch.GetTimestamp();
        long before=GC.GetGCMemoryInfo().TotalCommittedBytes;
        bool reclaim=GC.GetTotalMemory(false)>=6*1024*1024 || before>=16*1024*1024;
        if (reclaim) GC.Collect(GC.MaxGeneration, GCCollectionMode.Aggressive, blocking:true, compacting:true);
        StartupLog.Write($"background-game-tools-reclaim reclaimed={reclaim} committedBefore={before} committedAfter={GC.GetGCMemoryInfo().TotalCommittedBytes} elapsedMs={System.Diagnostics.Stopwatch.GetElapsedTime(start).TotalMilliseconds:F1}");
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
            if (now >= nextTick)
            {
                nextTick = now+45;
                tools?.Tick();
                RetireIdleTools(now);
                ReclaimIdleBuffers(now);
            }
            if (sample.HasValue && !closing) tools?.Feed(sample.Value,now);
        }
        finally { SetSynchronizationContext(previous); }
    }
    // Priority actions may overtake a guide progress update. Keep both
    // operations until the service has drained, even if the newer one
    // completes first. Ordinary non-overlapping sends allocate no extra task.
    private Task dispatch = Task.CompletedTask;
    internal bool DispatchIdle => dispatch.IsCompleted;
    internal void TrackDispatch(Task command) =>
        dispatch = dispatch.IsCompletedSuccessfully ? command : Task.WhenAll(dispatch, command);

    internal void Finish(Action processMessages)
    {
        closing=true;
        // No lock on an async operation that can continue on this pump.
        // Finish in-flight filter writes before the restored owner loads them.
        Task? close=null;
        Run(() => close=tools?.CloseAsync(UiText.Get("正在返回主界面"),true));
        var end=Environment.TickCount64+1300;
        do
        {
            Run(processMessages);
            if ((close?.IsCompleted ?? true) && dispatch.IsCompleted && callbacks.IsEmpty &&
                !(filters?.IsSynchronizing ?? false) && !Open) break;
            if (Environment.TickCount64>=end)
                throw new TimeoutException(UiText.Get("后台工具台关闭超时"));
            ready.WaitOne(8);
        } while (true);
        dispatch.GetAwaiter().GetResult();
        close?.GetAwaiter().GetResult();
    }
    public void Dispose()
    {
        core.ServiceDispatch=null;
        core.EnsureGameTools=null;
        try { tools?.Dispose(); }
        finally
        {
            try { filters?.Dispose(); }
            finally { lock (callbacks) { disposed=true; ready.Dispose(); } }
        }
    }
}
