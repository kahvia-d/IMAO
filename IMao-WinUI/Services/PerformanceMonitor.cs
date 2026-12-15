using IMao_WinUI.Core.Helpers;
#nullable enable
using System.Diagnostics;
using System.Text;
using System.Text.Json;

namespace IMao_WinUI.Services;

// Lifetime follows the application, including time in the tray. The page
// only reads snapshots and never owns an active sampling session.
internal sealed class PerformanceMonitor : IAsyncDisposable
{
    public static PerformanceMonitor? Current { get; set; }
    private readonly object gate = new();
    private readonly Func<PerformanceTarget> target;
    private readonly string version;
    private readonly CancellationTokenSource lifetime = new();
    private readonly Task background;
    private readonly Queue<PerformancePoint> history = new(120);
    private readonly PerformanceEvents rolling = new();
    private PerformanceEvents? recording;
    private CancellationTokenSource? stop;
    private Task completion = Task.CompletedTask;
    private volatile string error = "";
    private volatile DiskUsage? storage;
    public string Root { get; }
    public string Error => error;
    public Task Completion { get { lock (gate) return completion; } }
    public bool IsRecording { get { lock (gate) return !completion.IsCompleted; } }
    public TimeSpan? Limit { get; private set; }
    public PerformancePoint[] Snapshot() { lock (gate) return history.ToArray(); }

    public PerformanceMonitor(string root, string version, Func<PerformanceTarget> target)
    {
        Root = root;
        this.version = version;
        this.target = target;
        background = Task.Run(RollingAsync);
    }

    public void Record(string message, string details, bool isError = false)
    {
        rolling.Record(message, details, isError);
        Volatile.Read(ref recording)?.Record(message, details, isError);
    }

    public void MarkTeleport() => Volatile.Read(ref recording)?.MarkTeleport();

    private void Publish(PerformancePoint sample)
    {
        lock (gate)
        {
            if (history.Count == 120) history.Dequeue();
            history.Enqueue(sample);
        }
    }

    private async Task RollingAsync()
    {
        using var sampler = new PerformanceSampler();
        using var timer = new PeriodicTimer(TimeSpan.FromSeconds(5));
        var clock = Stopwatch.StartNew();
        var nextDisk = TimeSpan.FromSeconds(15);
        try
        {
            do
            {
                try
                {
                    if (clock.Elapsed >= nextDisk)
                    {
                        storage = PerformanceSampler.MeasureStorage(Path.GetDirectoryName(Root)!);
                        nextDisk = clock.Elapsed + TimeSpan.FromMinutes(5);
                    }
                    var window = rolling.Take();
                    if (!IsRecording) Publish(sampler.Sample(target(), window, storage, clock.Elapsed.TotalSeconds, null));
                }
                catch (Exception e) { error = UiText.Format($"日常采样失败（{e.GetType().Name}）"); }
            } while (await timer.WaitForNextTickAsync(lifetime.Token).ConfigureAwait(false));
        }
        catch (OperationCanceledException) when (lifetime.IsCancellationRequested) { }
    }

    public void Start(TimeSpan? limit)
    {
        if (limit <= TimeSpan.Zero) throw new ArgumentOutOfRangeException(nameof(limit));
        lock (gate)
        {
            ObjectDisposedException.ThrowIf(lifetime.IsCancellationRequested, this);
            if (!completion.IsCompleted) throw new InvalidOperationException(UiText.Get("已有采集正在进行"));
            stop?.Dispose();
            stop = new CancellationTokenSource();
            var events = new PerformanceEvents();
            var token = stop.Token;
            Limit = limit;
            error = "";
            Volatile.Write(ref recording, events);
            completion = Task.Run(async () =>
            {
                try { await CaptureAsync(limit, events, token).ConfigureAwait(false); }
                catch (Exception e) { error = UiText.Format($"性能采集或保存失败（{e.GetType().Name}，0x{e.HResult:X8}）"); }
                finally { Volatile.Write(ref recording, null); }
            });
        }
    }

    // Only an explicitly started capture needs a process independent of the shell.
    // The live five-second panel remains local. Resume receives the latest sample.
    internal Func<string, int, Task>? RemoteCommand { get; set; }
    private TaskCompletionSource? remote;
    private DateTimeOffset lastRemotePoint;

    public async Task StartRecordingAsync(TimeSpan? limit)
    {
        if (RemoteCommand is null) { Start(limit); return; }
        if (IsRecording) throw new InvalidOperationException(UiText.Get("已有采集正在进行"));
        await RemoteCommand("start", (int)(limit?.TotalSeconds ?? 0));
    }

    public Task MarkRecordingAsync()
    {
        if (RemoteCommand is not null) return RemoteCommand("mark", 0);
        MarkTeleport();
        return Task.CompletedTask;
    }

    internal void AcceptRecording(JsonElement value)
    {
        lock (gate)
        {
            if (value.GetProperty("active").GetBoolean())
            {
                if (remote is null)
                {
                    remote = new(TaskCreationOptions.RunContinuationsAsynchronously);
                    completion = remote.Task;
                    int seconds = value.GetProperty("seconds").GetInt32();
                    Limit = seconds == 0 ? null : TimeSpan.FromSeconds(seconds);
                    error = "";
                }
            }
            else
            {
                error = value.GetProperty("error").GetString() ?? "";
                remote?.TrySetResult();
                remote = null;
            }
            if (value.TryGetProperty("point", out var sample) && sample.Deserialize<PerformancePoint>() is { } point &&
                point.At > lastRemotePoint)
            {
                lastRemotePoint = point.At;
                Publish(point);
            }
        }
    }

    internal void DisconnectRecording()
    {
        lock (gate)
        {
            if (remote is null) return;
            error = UiText.Get("与采集进程断开，请检查本地报告");
            remote.TrySetResult();
            remote = null;
        }
    }

    public async Task StopRecordingAsync()
    {
        if (RemoteCommand is null) { await StopAsync(); return; }
        if (!IsRecording) return;
        await RemoteCommand("stop", 0);
        await Completion.WaitAsync(TimeSpan.FromSeconds(15));
    }

    public Task StopAsync()
    {
        lock (gate)
        {
            stop?.Cancel();
            return completion;
        }
    }

    public async ValueTask DisposeAsync()
    {
        lifetime.Cancel();
        if (RemoteCommand != null) DisconnectRecording();
        await Task.WhenAll(background, StopAsync()).ConfigureAwait(false);
        stop?.Dispose();
        lifetime.Dispose();
    }

    internal static TimeSpan NextTick(TimeSpan elapsed, TimeSpan? limit)
    {
        var tick = TimeSpan.FromSeconds(Math.Floor(elapsed.TotalSeconds) + 1);
        return limit is { } until && until < tick ? until : tick;
    }

    private async Task CaptureAsync(TimeSpan? limit, PerformanceEvents events, CancellationToken token)
    {
        var start = DateTimeOffset.Now;
        var clock = Stopwatch.StartNew();
        var id = $"Run-{start:yyyyMMdd-HHmmss-fff}-{Guid.NewGuid():N}";
        var directory = Path.Combine(Root, id);
        Directory.CreateDirectory(directory);
        using var sampler = new PerformanceSampler();
        using var rawFrames = new StreamWriter(Path.Combine(directory, "frames.csv"), false, new UTF8Encoding(false));
        rawFrames.WriteLine(PerformanceFrames.Header);
        rawFrames.Flush();
        var trace = new PerformanceTrace(rawFrames);
        using var rawThreads = new StreamWriter(Path.Combine(directory, "threads.jsonl"), false, new UTF8Encoding(false));
        var threads = new PerformanceThreads();
        var windows = new PerformanceWindow();
        var cpu = new Measurement();
        var recorderCpu = new Measurement();
        var recorderWorking = new Measurement();
        var servicesCpu = new Measurement();
        var servicesWorking = new Measurement();
        var uiCpu = new Measurement();
        var coreCpu = new Measurement();
        var uiGpu = new Measurement();
        var coreGpu = new Measurement();
        var gameCpu = new Measurement();
        var gameGpu = new Measurement();
        var working = new Measurement();
        var committed = new Measurement();
        var chart = new List<PerformancePoint>(1200);
        var eventLines = new List<string>();
        var warnings = new HashSet<string>();
        long stride = 1, count = 0, related = 0;
        string resolution = "";
        using var timeline = new StreamWriter(Path.Combine(directory, "timeline.jsonl"), false, new UTF8Encoding(false));
        var last = TimeSpan.Zero;
        void Sample(PerformanceTarget state, TimeSpan elapsed, bool final)
        {
            var point = sampler.Sample(state, events.Take(), storage, elapsed.TotalSeconds, trace);
            var snapshot = threads.Sample(state.CorePid);
            rawThreads.WriteLine(JsonSerializer.Serialize(snapshot));
            rawThreads.Flush();
            if (snapshot.Warning.Length > 0 && warnings.Count < 12) warnings.Add(snapshot.Warning);
            // A single scheduler tick can dominate very short final intervals.
            // Retain raw data for those tails but exclude them from the chart.
            ThreadUsage? hottest = null;
            if (snapshot.StartQpc is long from && Stopwatch.GetElapsedTime(from, snapshot.EndQpc).TotalMilliseconds >= 250)
            {
                foreach (var thread in snapshot.Threads)
                    if (thread.OneCorePercent is double load && load > (hottest?.OneCorePercent ?? -1)) hottest = thread;
            }
            point = point with { ThreadSampleQpc = snapshot.EndQpc, BusiestCoreThread = hottest };
            windows.Merge(point.Events);
            foreach (var warning in point.Warning.Split(" · ", StringSplitOptions.RemoveEmptyEntries))
                if (warning != UiText.Get("GPU 计数器预热中") && warnings.Count < 12) warnings.Add(warning);
            if (point.Resolution.Length > 0) resolution = point.Resolution;
            if (point.Events.GlobalSearches > 0) related += point.Frames.Stutters;
            // A manual stop just after a tick can contain more events but
            // effectively no CPU interval. Do not give that tail a full vote.
            if (!final || elapsed - last >= TimeSpan.FromMilliseconds(250))
            {
                cpu.Add(point.TotalCpu);
                recorderCpu.Add(point.Recorder?.Cpu);
                recorderWorking.Add(point.Recorder?.WorkingMiB);
                servicesCpu.Add(point.Services?.Cpu);
                servicesWorking.Add(point.Services?.WorkingMiB);
                uiCpu.Add(point.Ui?.Cpu);
                coreCpu.Add(point.Core?.Cpu);
                uiGpu.Add(point.Ui?.Gpu);
                coreGpu.Add(point.Core?.Gpu);
                gameCpu.Add(point.Game?.Cpu);
                gameGpu.Add(point.Game?.Gpu);
                working.Add(point.TotalWorking);
                committed.Add(point.TotalPrivate);
            }
            if (eventLines.Count < 200 && PerformanceReport.EventLine(point) is { Length: > 0 } line) eventLines.Add(line);
            timeline.WriteLine(JsonSerializer.Serialize(point));
            timeline.Flush();
            if (count++ % stride == 0)
            {
                chart.Add(point);
                if (chart.Count >= 1200)
                {
                    for (int i = 1; i < chart.Count / 2; ++i) chart[i] = chart[2 * i];
                    chart.RemoveRange(600, 600);
                    stride *= 2;
                }
            }
            last = elapsed;
            Publish(point);
        }
        PerformanceTarget endState;
        TimeSpan length;
        try
        {
            while (true)
            {
                var state = target();
                sampler.FindGame(state.Cloud);
                if (trace.Pid is null && sampler.GamePid is int pid && !token.IsCancellationRequested)
                    trace.Start(Root, pid, limit - clock.Elapsed);
                Sample(state, clock.Elapsed, false);
                var next = NextTick(clock.Elapsed, limit);
                try
                {
                    while (!token.IsCancellationRequested && next > clock.Elapsed)
                    {
                        var ms = Math.Max(1, (int)Math.Ceiling((next - clock.Elapsed).TotalMilliseconds));
                        await Task.Delay(ms, token).ConfigureAwait(false);
                    }
                }
                catch (OperationCanceledException) when (token.IsCancellationRequested) { break; }
                if (token.IsCancellationRequested || next == limit) break;
            }
            length = clock.Elapsed;
            Volatile.Write(ref recording, null);
            endState = target();
            sampler.FindGame(endState.Cloud);
        }
        finally { await trace.DisposeAsync().ConfigureAwait(false); }
        Sample(endState, length, true);
        storage = PerformanceSampler.MeasureStorage(Path.GetDirectoryName(Root)!);
        if (storage.Incomplete)
            warnings.Add(UiText.Get("部分存储目录无法读取"));
        if (uiGpu.Count + coreGpu.Count + gameGpu.Count == 0) warnings.Add(UiText.Get("未取得 GPU 样本"));
        var total = trace.Frames?.Total ?? default;
        if (trace.Frames?.Untimed is > 0)
            warnings.Add(UiText.Format($"有 {trace.Frames.Untimed} 条显示间隔缺少有效时间戳"));
        var report = new PerformanceReport
        {
            QpcFrequency = Stopwatch.Frequency, LogicalProcessors = Environment.ProcessorCount,
            UntimedIntervals = trace.Frames?.Untimed ?? 0,
            Started = start, Version = version, Seconds = length.TotalSeconds, Id = id, Resolution = resolution,
            ServicesCpu = servicesCpu.Mean, ServicesWorking = servicesWorking.Mean,
            RecorderCpu = recorderCpu.Mean, RecorderWorking = recorderWorking.Mean,
            Samples = count, Cpu = cpu.Mean, UiCpu = uiCpu.Mean, CoreCpu = coreCpu.Mean, UiGpu = uiGpu.Mean, CoreGpu = coreGpu.Mean,
            Working = working.Mean, PeakWorking = working.Peak, Private = committed.Mean, GameCpu = gameCpu.Mean, GameGpu = gameGpu.Mean,
            GameFps = total.Fps, LowFps = trace.Frames?.OnePercentLow, Frames = total.Count, DisplaySeconds = total.Milliseconds / 1000,
            Stutters = total.Stutters, SearchStutters = related, CaptureFps = windows.CaptureFps.Mean, CaptureMs = windows.CaptureMs.Mean,
            ReadbackMs = windows.Readback.Mean, OcrAgeMs = windows.OcrAge.Mean, OcrWorkMs = windows.OcrWork.Mean,
            MapMs = windows.Map.Mean, FirstMapMs = windows.FirstMap.Mean, TrackingMs = windows.Tracking.Mean,
            TrackingPercent = windows.TrackingPercent, TrackCount = windows.Tracking.Count, MapCount = windows.Map.Count,
            StaleOcrCount = windows.StaleOcrAge.Count, StaleOcrPeakMs = windows.StaleOcrAge.Peak,
            OcrCount = windows.OcrAge.Count, Lost = windows.Lost, Reacquired = windows.Reacquired, Teleports = windows.Teleports,
            Errors = windows.Errors, Storage = storage, FrameStatus = endState.Cloud ? UiText.Get("云游戏无本地显示帧") :
                trace.Pid is null ? UiText.Get("未找到可采集的本地游戏") : trace.Status,
            Warning = string.Join("；", warnings)
        };
        report.Save(directory, chart, eventLines);
    }
}
