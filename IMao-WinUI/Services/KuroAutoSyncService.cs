using IMao_WinUI.Core.Helpers;
using CommunityToolkit.Mvvm.ComponentModel;
using IMao_WinUI.Contracts.Services;
using IMao_WinUI.Core.KuroSync;
#if !GAME_SERVICES
using Microsoft.UI.Dispatching;
#endif
using System.Collections.Concurrent;
using System.ComponentModel;
using System.Text.Json;

namespace IMao_WinUI.Services;

/// <summary>
/// Keeps both sides equal without the user pressing anything: it runs the same
/// union sync the manual button does (push local completions, pull cloud ones)
/// on a timer, backs off after failures, and reports the last result in settings.
/// It always writes to the ledger the map is showing and never selects one itself.
/// </summary>
public sealed partial class KuroAutoSyncService : ObservableObject, IDisposable
{
    private readonly KuroProgressSyncService sync;
    // One live owner, one timer. The deadline uses the same machine's monotonic
    // clock and never survives the session. No settings or secrets are copied.
    internal sealed record Handoff(long Due, int Failures, int State, string Profile);
    private readonly ILocalSettingsService? settings;
    private readonly object transfer = new();
    private long due;
    private int? resumedState;
    private volatile bool paused, timerRunning, initializing = true;
    private readonly CancellationTokenSource shutdown = new();
    internal bool Busy => sync.Busy || timerRunning || gate.CurrentCount == 0 ||
        Volatile.Read(ref instantRunning) != 0 || !instant.IsEmpty;
    private readonly CoreHostService core;
    private readonly KuroSyncSchedule schedule = new();
    private readonly Timer timer;
    private readonly SemaphoreSlim gate = new(1, 1);
    // Points the player marked locally, waiting to be written to Kuro. Keyed by
    // point so that a fast back-and-forth edit only sends its final state.
    private readonly ConcurrentDictionary<(string Profile, string Point), KuroLocalChange> instant = new();
    private int instantRunning;
    // The timer runs on a thread-pool thread, but every subscriber is a page that
    // touches its controls from this notification, so it has to arrive on the UI
    // thread the same way the other services raise theirs.
#if !GAME_SERVICES
    private readonly DispatcherQueue? dispatcherQueue = DispatcherQueue.GetForCurrentThread();
#endif
    private bool disposed;

    [ObservableProperty] private bool isEnabled;
    [ObservableProperty] private string status = UiText.Get("自动同步未启用");
    [ObservableProperty] private string lastResult = "";

    public KuroAutoSyncService(KuroProgressSyncService sync, ILocalSettingsService? settings, CoreHostService core)
    {
        this.sync = sync;
        this.settings = settings;
        this.core = core;
        core.MarkerEvent += OnMarkerEvent;
        timer = new Timer(_ => _ = RunScheduledAsync(), null, Timeout.InfiniteTimeSpan, Timeout.InfiniteTimeSpan);
    }

    /// <summary>Reads the persisted switch once at start-up and arms the timer.</summary>
    public Task InitializeAsync() => InitializeAsync(null);

    internal async Task InitializeAsync(Handoff? resumed)
    {
        bool enabled = await settings!.ReadSettingAsync<bool?>(KuroSyncSettings.Automatic) ?? false;
        IsEnabled = enabled;
        if (!enabled)
        {
            lock (transfer) { initializing = false; instant.Clear(); }
            Status = UiText.Get("自动同步未启用");
            return;
        }
        if (resumed != null && resumed.Profile == ActiveLedger()) { ResumeHandoff(resumed); return; }
        schedule.RecordStartup();
        Status = UiText.Get("自动同步已启用，稍后开始第一次同步");
        ScheduleNext();
        lock (transfer)
        {
            initializing = false;
            if (!instant.IsEmpty) StartInstantPush();
        }
    }

    public async Task SetEnabledAsync(bool enabled)
    {
        IsEnabled = enabled;
        await settings!.SaveSettingAsync(KuroSyncSettings.Automatic, enabled);
        if (enabled)
        {
            schedule.RecordStartup();
            Status = UiText.Get("自动同步已启用，稍后开始第一次同步");
            ScheduleNext();
        }
        else
        {
            timer.Change(Timeout.InfiniteTimeSpan, Timeout.InfiniteTimeSpan);
            LastResult = "";
            Status = UiText.Get("自动同步未启用");
        }
    }

    /// <summary>
    /// The ledger the synchronization writes to: whatever the map is showing. Nothing here
    /// selects one — the player does that in the ledger list — and a pass that cannot name
    /// one pauses instead of guessing.
    /// </summary>
    private string ActiveLedger() => core.ActiveLocalAccount?.Id ?? "";

    /// <summary>A manual preview or apply also restarts the normal interval.</summary>
    public void NotifyManualSync()
    {
        if (!IsEnabled) return;
        schedule.RecordManual();
        ScheduleNext();
    }

    /// <summary>Runs one automatic pass now; returns null when there was nothing to write.</summary>
    public async Task<KuroSyncApplyResult?> RunOnceAsync(CancellationToken cancellationToken = default)
    {
        if (disposed || paused) return null;
        // A timer callback can still be in flight while the app shuts down.
        bool entered;
        try { entered = await gate.WaitAsync(0, cancellationToken); }
        catch (ObjectDisposedException) { return null; }
        if (!entered) return null;
        try
        {
            string profile = ActiveLedger();
            if (profile.Length == 0)
            {
                schedule.RecordSuccess();
                Status = UiText.Get("自动同步已暂停：还没有选择本地点位记录本");
                return null;
            }
            if ((core.ActiveLocalAccount?.KuroAccountId ?? "").Length == 0)
            {
                schedule.RecordSuccess();
                Status = UiText.Format($"自动同步已暂停：记录本“{core.ActiveLocalAccount?.Name}”还没有绑定库街区账号");
                return null;
            }
            // A ledger without a stored credential cannot be synced at all; pause
            // at the normal interval instead of backing off on a doomed request.
            if (!sync.IsConnected(profile))
            {
                schedule.RecordSuccess();
                Status = UiText.Format($"自动同步已暂停：记录本 {profile} 在本机没有库街区凭据，请在设置页重新连接");
                return null;
            }
            int state = resumedState ?? await settings!.ReadSettingAsync<int?>(KuroSyncSettings.State) ?? 0;
            var comparison = await sync.PreviewAsync(profile, state == 0 ? null : state, cancellationToken);
            if (!comparison.NeedsApply)
            {
                schedule.RecordSuccess();
                LastResult = UiText.Format($"{DateTime.Now:HH:mm} 已是最新（本地 {comparison.LocalCompleted} · 云端 {comparison.CloudCompleted}）");
                Status = LastResult;
                return null;
            }
            var result = await sync.ApplyAsync(profile, comparison, cancellationToken);
            schedule.RecordSuccess();
            LastResult = UiText.Format($"{DateTime.Now:HH:mm} 推送 {result.Pushed} 个、拉取 {result.Fetched} 个；本地还有 {result.PendingLocal} 个待推送");
            Status = LastResult;
            return result;
        }
        catch (Exception error) when (error is not OperationCanceledException)
        {
            schedule.RecordFailure();
            Status = UiText.Format($"自动同步失败（约 {schedule.NextDelay.TotalMinutes:0} 分钟后重试）：{error.Message}");
            return null;
        }
        finally { gate.Release(); }
    }

    private void ScheduleNext()
    {
        lock (transfer)
        {
            due = Environment.TickCount64 + (long)schedule.NextDelay.TotalMilliseconds;
            if (!disposed && !paused) timer.Change(schedule.NextDelay, Timeout.InfiniteTimeSpan);
        }
    }

    internal async Task<Handoff?> PrepareHandoffAsync()
    {
        if (!IsEnabled || disposed || paused) return null;
        int state = resumedState ?? await settings!.ReadSettingAsync<int?>(KuroSyncSettings.State) ?? 0;
        lock (transfer)
        {
            if (disposed || paused || !IsEnabled || Busy) return null;
            paused = true;
            timer.Change(Timeout.Infinite, Timeout.Infinite);
            return new(due, schedule.FailureCount, state, ActiveLedger());
        }
    }

    internal void ResumeHandoff(Handoff continuation)
    {
        if (continuation.Profile != ActiveLedger())
            throw new InvalidOperationException(UiText.Get("自动同步记录本已切换"));
        lock (transfer)
        {
            IsEnabled = true;
            initializing = false;
            if (settings is null) resumedState = continuation.State;
            schedule.RecordStartup();
            for (int i = 0; i < Math.Clamp(continuation.Failures, 0, 32); i++) schedule.RecordFailure();
            due = continuation.Due;
            Status = UiText.Get("自动同步已恢复");
            RollbackHandoff();
        }
    }

    internal void RollbackHandoff()
    {
        lock (transfer)
        {
            if (disposed || !IsEnabled) return;
            paused = false;
            timer.Change((int)Math.Clamp(due - Environment.TickCount64, 0,
                (long)KuroSyncSchedule.MaximumRetry.TotalMilliseconds), Timeout.Infinite);
            if (!instant.IsEmpty) StartInstantPush();
        }
    }

    /// <summary>
    /// A local completion should not wait ten minutes, so it is written as soon as
    /// the core reports it. Cloud applies are ignored here: they are already the
    /// other side's state and pushing them back would echo every download.
    /// </summary>
    private void OnMarkerEvent(object? sender, JsonElement value)
    {
        // A new owner can receive a pending completion in the same pipe batch
        // as its activation, before the settings read continuation is scheduled.
        if (disposed || (!IsEnabled && !initializing)) return;
        try
        {
            string profile = ActiveLedger();
            if (!KuroLocalChange.TryRead(value, profile, out var change) || !sync.IsConnected(profile)) return;
            lock (transfer)
            {
                if (disposed || (!IsEnabled && !initializing)) return;
                instant[(profile, change.Key)] = change;
                if (!paused && !initializing) StartInstantPush();
            }
        }
        catch (Exception error) { ReportInstantPush(0, 1, error.GetType().Name); }
    }

    private void StartInstantPush()
    {
        if (disposed || Interlocked.CompareExchange(ref instantRunning, 1, 0) != 0) return;
        _ = Task.Run(InstantPushAsync);
    }

    private async Task InstantPushAsync()
    {
        try
        {
            while (!disposed)
            {
                var batch = instant.ToArray();
                if (batch.Length == 0) break;
                // A newer edit can arrive between enumeration and removal.
                // Remove only the revision we are actually about to send.
                var pending = (ICollection<KeyValuePair<(string Profile, string Point), KuroLocalChange>>)instant;
                int pushed = 0, failed = 0;
                foreach (var entry in batch)
                {
                    if (!pending.Remove(entry)) continue;
                    // If the player changed ledgers, leave this revision in the
                    // original outbox. Never apply it to the newly active one.
                    if (!IsEnabled || ActiveLedger() != entry.Key.Profile) continue;
                    try { if (await sync.PushLocalChangeAsync(entry.Key.Profile, entry.Value, shutdown.Token)) ++pushed; }
                    catch (Exception) { ++failed; }
                }
                ReportInstantPush(pushed, failed);
            }
        }
        catch (Exception error) { ReportInstantPush(0, 1, error.Message); }
        finally
        {
            Interlocked.Exchange(ref instantRunning, 0);
            // Anything queued while the loop was draining still has to go out.
            if (!disposed && !instant.IsEmpty) StartInstantPush();
        }
    }

    private void ReportInstantPush(int pushed, int failed, string message = "")
    {
        if (pushed == 0 && failed == 0) return;
        LastResult = pushed > 0
            ? UiText.Format($"{DateTime.Now:HH:mm} 已立即推送 {pushed} 个点位")
            : UiText.Format($"{DateTime.Now:HH:mm} 立即推送失败：{message}");
        if (failed > 0 && pushed > 0) LastResult += UiText.Format($"（{failed} 个稍后重试）");
        Status = LastResult;
    }

    protected override void OnPropertyChanged(PropertyChangedEventArgs e)
    {
#if GAME_SERVICES
        base.OnPropertyChanged(e);
#else
        if (dispatcherQueue is null || dispatcherQueue.HasThreadAccess) base.OnPropertyChanged(e);
        else dispatcherQueue.TryEnqueue(() => base.OnPropertyChanged(e));
#endif
    }

    private async Task RunScheduledAsync()
    {
        lock (transfer)
        {
            if (disposed || paused || !IsEnabled || timerRunning) return;
            timerRunning = true;
        }
        try { await RunOnceAsync(shutdown.Token); }
        catch (OperationCanceledException) when (shutdown.IsCancellationRequested) { }
        finally
        {
            lock (transfer)
            {
                if (!disposed && IsEnabled) ScheduleNext();
                timerRunning = false;
            }
        }
    }

    public void Dispose()
    {
        lock (transfer)
        {
            if (disposed) return;
            disposed = true;
            timer.Dispose();
        }
        shutdown.Cancel();
        core.MarkerEvent -= OnMarkerEvent;
        // A cancelled HTTP pass can still unwind through gate.Release().
    }
}
