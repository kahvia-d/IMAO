using IMao_WinUI.Core.Helpers;
#nullable enable
using System.Diagnostics;
using System.Globalization;
using System.Security.Cryptography;

namespace IMao_WinUI.Services;

internal readonly record struct FrameStats(long Count, double Milliseconds, long Stutters)
{
    public double? Fps => Count > 0 && Milliseconds > 0 ? 1000 * Count / Milliseconds : null;
}

// PresentMon v1 metrics. A present is not necessarily displayed. Keep only the
// busiest swap chain per window and exclude discarded and background frames.
internal sealed class PerformanceFrames(int pid)
{
    private readonly object gate = new();
    public const string Header = "ProcessID,Chain,Foreground,Included,PresentQpc,MsUntilDisplayed,DisplayQpc,MsBetweenDisplayChange";
    private readonly record struct Frame(double Interval, long? Present, double? Until, long? Display);
    private Dictionary<string, List<Frame>> chains = new();
    private int qpc = -1, until = -1;
    public long Untimed { get; private set; }
    private int process = -1, swap, dropped, displayed, last, queued;
    private string problem = "";
    private readonly long[] histogram = new long[10001];
    private double longFrames;
    public FrameStats Total { get; private set; }
    public string Problem { get { lock (gate) return problem; } }

    public void Fail(string message) { lock (gate) problem = message; }
    public void Read(string line)
    {
        if (string.IsNullOrWhiteSpace(line)) return;
        if (line.Contains("access denied", StringComparison.OrdinalIgnoreCase))
        {
            Fail(UiText.Get("没有权限启动 PresentMon 跟踪会话"));
            return;
        }
        if (line.StartsWith("error:", StringComparison.OrdinalIgnoreCase))
        {
            Fail(UiText.Get("PresentMon 报告采集错误"));
            return;
        }
        if (!line.Contains(',')) return;
        var columns = line.Split(',');
        lock (gate)
        {
            if (line.Contains("ProcessID", StringComparison.OrdinalIgnoreCase))
            {
                int At(string name) => Array.FindIndex(columns, c => c.Trim().Equals(name, StringComparison.OrdinalIgnoreCase));
                process = At("ProcessID");
                swap = At("SwapChainAddress");
                dropped = At("Dropped");
                displayed = At("msBetweenDisplayChange");
                qpc = At("QPCTime");
                until = At("msUntilDisplayed");
                last = Math.Max(Math.Max(process, swap), Math.Max(dropped, displayed));
                if (process < 0 || swap < 0 || dropped < 0 || displayed < 0)
                {
                    process = -1;
                    problem = UiText.Get("PresentMon 缺少显示帧间隔列");
                }
                return;
            }
            if (process < 0 || columns.Length <= last || !int.TryParse(columns[process], out var id) || id != pid ||
                columns[dropped] != "0" || !double.TryParse(columns[displayed], NumberStyles.Float,
                    CultureInfo.InvariantCulture, out var ms) || !double.IsFinite(ms) || ms <= 0 || ms > 60000) return;
            if (queued >= 8192) { problem = UiText.Get("帧缓存已满，部分数据缺失"); return; }
            if (!chains.TryGetValue(columns[swap], out var intervals)) chains[columns[swap]] = intervals = new();
            // PresentMon can deliver several seconds in one batch. In v1 QPCTime
            // marks Present, so add its own latency to recover the display time.
            long? present = qpc >= 0 && qpc < columns.Length &&
                long.TryParse(columns[qpc], NumberStyles.Integer, CultureInfo.InvariantCulture, out var tick) && tick > 0 ? tick : null;
            double? latency = until >= 0 && until < columns.Length &&
                double.TryParse(columns[until], NumberStyles.Float, CultureInfo.InvariantCulture, out var delay) &&
                double.IsFinite(delay) && delay >= 0 && delay <= 60000 ? delay : null;
            long? display = null;
            if (present is long start && latency is double elapsed)
            {
                var offset = (long)Math.Round(elapsed * Stopwatch.Frequency / 1000d);
                if (start <= long.MaxValue - offset) display = start + offset;
            }
            intervals.Add(new(ms, present, latency, display));
            queued++;
        }
    }

    public FrameStats Take(bool focused, TextWriter? raw = null)
    {
        Dictionary<string, List<Frame>> batch;
        lock (gate)
        {
            if (queued == 0) return default;
            batch = chains;
            chains = new();
            queued = 0;
        }

        // The sampler is the sole consumer. Do not hold the pipe reader's
        // lock while formatting frames or flushing to disk.
        var selected = focused ? batch.Values.MaxBy(list => list.Count) : null;
        double duration = 0;
        int stutters = 0;
        foreach (var (chain, frames) in batch)
        {
            // Keep chains distinguishable within this run without exporting
            // addresses, executable names or any raw strings from the pipe.
            var chainId = unchecked((uint)StringComparer.Ordinal.GetHashCode(chain));
            bool included = frames == selected;
            foreach (var frame in frames)
            {
                if (!frame.Display.HasValue) ++Untimed;
                var ms = frame.Interval;
                raw?.WriteLine(FormattableString.Invariant(
                    $"{pid},{chainId},{(focused ? 1 : 0)},{(included ? 1 : 0)},{frame.Present},{frame.Until},{frame.Display},{ms}"));
                if (!included) continue;
                duration += ms;
                if (ms > 50) ++stutters;
                var bin = Math.Clamp((int)Math.Round(ms * 10), 1, histogram.Length - 1);
                histogram[bin]++;
                if (bin == histogram.Length - 1) longFrames += ms;
            }
        }
        raw?.Flush();
        var sample = new FrameStats(selected?.Count ?? 0, duration, stutters);
        Total = new(Total.Count + sample.Count, Total.Milliseconds + duration, Total.Stutters + stutters);
        return sample;
    }

    // Constant space even for manual recordings. 0.1 ms buckets, with one
    // overflow bucket whose actual mean is retained for stalls over a second.
    public double? OnePercentLow
    {
        get
        {
            var frames = (Total.Count + 99) / 100;
            if (frames == 0) return null;
            long remaining = frames;
            double ms = 0;
            for (int i = histogram.Length - 1; i >= 1 && remaining > 0; --i)
            {
                if (histogram[i] == 0) continue;
                var take = Math.Min(remaining, histogram[i]);
                ms += take * (i == histogram.Length - 1 ? longFrames / histogram[i] : i / 10d);
                remaining -= take;
            }
            return 1000 * frames / ms;
        }
    }
}

internal sealed class PerformanceTrace(TextWriter? raw = null) : IAsyncDisposable
{
    public const string Tool = "PresentMon-2.5.1.exe";
    private const string Digest = "9BEC3083069F58F911E6A512F4806DB51A27BD096103087BC1D05EF54C80A191";
    private readonly string name = "IMao_" + Guid.NewGuid().ToString("N");
    private Process? child;
    private FileStream? verified;
    private Task? output, errors;
    public int? Pid { get; private set; }
    public PerformanceFrames? Frames { get; private set; }
    public string Status => Frames is null ? UiText.Get("等待本地游戏") : Frames.Problem.Length > 0 ? Frames.Problem :
        Frames.Total.Count > 0 ? UiText.Get("已采集显示帧") : UiText.Get("没有前台显示帧");

    private ProcessStartInfo Command(params string[] arguments)
    {
        var info = new ProcessStartInfo(verified!.Name)
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardError = true,
            RedirectStandardOutput = true, WorkingDirectory = AppContext.BaseDirectory
        };
        foreach (var value in arguments) info.ArgumentList.Add(value);
        return info;
    }

    public void Start(string root, int pid, TimeSpan? duration)
    {
        Pid = pid;
        Frames = new(pid);
        try
        {
            var file = Path.Combine(root, "Components", Tool);
            if (!File.Exists(file)) file = Path.Combine(AppContext.BaseDirectory, Tool);
            if (!File.Exists(file)) { Frames.Fail(UiText.Get("缺少可选的 PresentMon 2.5.1 组件")); return; }
            verified = File.Open(file, FileMode.Open, FileAccess.Read, FileShare.Read);
            if (Convert.ToHexString(SHA256.HashData(verified)) != Digest)
            {
                Frames.Fail(UiText.Get("PresentMon 文件校验失败，未启动"));
                return;
            }
            var info = Command("--session_name", name, "--process_id", pid.ToString(CultureInfo.InvariantCulture),
                "--output_stdout", "--no_console_stats", "--v1_metrics", "--qpc_time", "--terminate_on_proc_exit");
            if (duration.HasValue)
            {
                info.ArgumentList.Add("--timed");
                info.ArgumentList.Add(Math.Max(1, Math.Ceiling(duration.Value.TotalSeconds)).ToString(CultureInfo.InvariantCulture));
                info.ArgumentList.Add("--terminate_after_timed");
            }
            child = Process.Start(info) ?? throw new InvalidOperationException();
            output = DrainAsync(child.StandardOutput);
            errors = DrainAsync(child.StandardError);
        }
        catch (Exception e) { Frames.Fail(UiText.Format($"帧率组件启动失败（{e.GetType().Name}）")); }
    }

    private async Task DrainAsync(StreamReader reader)
    {
        try
        {
            while (await reader.ReadLineAsync().ConfigureAwait(false) is { } line) Frames!.Read(line);
        }
        catch (Exception e) { Frames!.Fail(UiText.Format($"帧率数据流中断（{e.GetType().Name}）")); }
    }

    public FrameStats Sample(int? pid, bool focused)
    {
        if (child?.HasExited == true && Frames!.Problem.Length == 0) Frames.Fail(UiText.Get("帧率组件已退出，数据可能不完整"));
        if (pid != Pid && Pid.HasValue) Frames!.Fail(UiText.Get("游戏已退出或切换，需重新开始帧率采集"));
        return Frames?.Take(focused && pid == Pid, raw) ?? default;
    }

    public async ValueTask DisposeAsync()
    {
        try
        {
            if (child is null) return;
            if (!child.HasExited)
            {
                // Only our unique session. Never stop a preexisting trace or another tool.
                using var stop = Process.Start(Command("--session_name", name, "--terminate_existing_session"));
                if (stop is not null && !stop.WaitForExit(1800)) stop.Kill();
                if (!child.WaitForExit(1800)) child.Kill();
            }
            await Task.WhenAll(output!, errors!).WaitAsync(TimeSpan.FromSeconds(2)).ConfigureAwait(false);
        }
        catch (Exception e)
        {
            Frames?.Fail(UiText.Format($"帧率组件结束异常（{e.GetType().Name}）"));
            try { if (child?.HasExited == false) child.Kill(); } catch (Exception) { Frames?.Fail(UiText.Get("帧率组件退出失败")); }
        }
        finally
        {
            child?.Dispose();
            child = null;
            verified?.Dispose();
        }
    }
}
