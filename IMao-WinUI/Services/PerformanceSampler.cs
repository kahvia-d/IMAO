using IMao_WinUI.Core.Helpers;
#nullable enable
using System.Diagnostics;
using System.Runtime.InteropServices;

namespace IMao_WinUI.Services;

internal readonly record struct PerformanceTarget(int? CorePid, bool Cloud, string Scene, string Localization, int? ShellPid = null, int? ServicesPid = null);
internal sealed record ProcessUsage(double? Cpu, double WorkingMiB, double PrivateMiB, double? Gpu);
internal sealed record DiskUsage(double? LogsMiB, double? GuidesMiB, double? DiagnosticsMiB, double? PerformanceMiB)
{
    public bool Incomplete => LogsMiB is null || GuidesMiB is null || DiagnosticsMiB is null || PerformanceMiB is null;
}
internal sealed record PerformancePoint(DateTimeOffset At, double Seconds, string Scene, string Localization,
    ProcessUsage? Ui, ProcessUsage? Core, ProcessUsage? Game, bool Foreground, string Resolution,
    FrameStats Frames, PerformanceWindow Events, DiskUsage? Storage, string FrameStatus, string Warning, ProcessUsage? Recorder = null, ProcessUsage? Services = null, bool ServicesExpected = false)
{
    public long? ThreadSampleQpc { get; init; }
    public ThreadUsage? BusiestCoreThread { get; init; }
    private bool MissingServices => ServicesExpected && Services is null;
    public double? TotalCpu => !MissingServices && Ui?.Cpu is double ui && Core?.Cpu is double core
        ? ui + core + (Recorder is null ? 0 : Recorder.Cpu) + (Services is null ? 0 : Services.Cpu) : null;
    public double? TotalWorking => MissingServices ? null : Ui?.WorkingMiB + Core?.WorkingMiB + (Recorder?.WorkingMiB ?? 0) + (Services?.WorkingMiB ?? 0);
    public double? TotalPrivate => MissingServices ? null : Ui?.PrivateMiB + Core?.PrivateMiB + (Recorder?.PrivateMiB ?? 0) + (Services?.PrivateMiB ?? 0);
}

// PDH's English path avoids localized category names. Report the busiest
// engine for each PID. Adding percentages from different engines is invalid.
internal sealed class PerformanceGpu : IDisposable
{
    [StructLayout(LayoutKind.Sequential)]
    private struct Item { public IntPtr Name; public uint Status; public double Value; }

    [DllImport("pdh.dll")] private static extern uint PdhOpenQueryW(IntPtr source, IntPtr data, out IntPtr query);
    [DllImport("pdh.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern uint PdhAddEnglishCounterW(IntPtr query, string path, IntPtr data, out IntPtr counter);
    [DllImport("pdh.dll")] private static extern uint PdhCollectQueryData(IntPtr query);
    [DllImport("pdh.dll")] private static extern uint PdhGetFormattedCounterArrayW(IntPtr counter, uint format,
        ref uint bytes, out uint count, IntPtr items);
    [DllImport("pdh.dll")] private static extern uint PdhCloseQuery(IntPtr query);

    private IntPtr query, counter, buffer;
    private uint capacity;
    private bool primed;
    public string Problem { get; private set; } = "";
    public bool Ready => primed;

    public Dictionary<int, double> Sample(params int?[] pids)
    {
        var result = new Dictionary<int, double>();
        try
        {
            if (query == IntPtr.Zero)
            {
                Verify(PdhOpenQueryW(IntPtr.Zero, IntPtr.Zero, out query));
                Verify(PdhAddEnglishCounterW(query, @"\GPU Engine(*)\Utilization Percentage", IntPtr.Zero, out counter));
            }
            Verify(PdhCollectQueryData(query));
            if (!primed) { primed = true; Problem = UiText.Get("GPU 计数器预热中"); return result; }
            uint bytes = capacity;
            const uint formatDouble = 0x200, moreData = 0x800007D2;
            var code = PdhGetFormattedCounterArrayW(counter, formatDouble, ref bytes, out var count, buffer);
            if (code == moreData && bytes is > 0 and <= 4194304)
            {
                buffer = Marshal.ReAllocHGlobal(buffer, (IntPtr)bytes);
                capacity = bytes;
                code = PdhGetFormattedCounterArrayW(counter, formatDouble, ref bytes, out count, buffer);
            }
            Verify(code);
            int size = Marshal.SizeOf<Item>();
            if (count > capacity / size) throw new InvalidDataException();
            for (var i = 0; i < count; i++)
            {
                var item = Marshal.PtrToStructure<Item>(buffer + size * i);
                if (item.Status > 1 || !double.IsFinite(item.Value) || item.Name == IntPtr.Zero) continue;
                var instance = Marshal.PtrToStringUni(item.Name).AsSpan();
                if (!instance.StartsWith("pid_") || instance[4..].IndexOf('_') is not > 0) continue;
                var number = instance[4..];
                if (int.TryParse(number[..number.IndexOf('_')], out var pid) && Array.IndexOf(pids, pid) >= 0)
                    result[pid] = Math.Max(result.GetValueOrDefault(pid), Math.Clamp(item.Value, 0, 100));
            }
            Problem = result.Count == 0 ? UiText.Get("GPU 未返回目标进程计数器") : "";
        }
        catch (Exception e)
        {
            Problem = UiText.Get("GPU 无法读取（") + (e is InvalidOperationException ? e.Message : e.GetType().Name) + "）";
            Dispose();
        }
        return result;
    }

    private static void Verify(uint result)
    {
        if (result != 0) throw new InvalidOperationException($"PDH 0x{result:X8}");
    }
    public void Dispose()
    {
        if (query != IntPtr.Zero) PdhCloseQuery(query);
        if (buffer != IntPtr.Zero) Marshal.FreeHGlobal(buffer);
        query = counter = buffer = IntPtr.Zero;
        capacity = 0;
        primed = false;
    }
}

internal sealed class PerformanceSampler : IDisposable
{
    private sealed class CpuReader
    {
        private (int Pid, DateTime Started, TimeSpan Cpu, long Tick)? last;
        public ProcessUsage Read(Process process, Dictionary<int, double>? gpu)
        {
            var cpu = process.TotalProcessorTime;
            var now = Stopwatch.GetTimestamp();
            var start = process.StartTime;
            double? load = null;
            if (last is { } prior && process.Id == prior.Pid && start == prior.Started && now > prior.Tick)
                load = Math.Clamp((cpu - prior.Cpu).TotalSeconds / Stopwatch.GetElapsedTime(prior.Tick, now).TotalSeconds
                    * 100 / Environment.ProcessorCount, 0, 100);
            last = (process.Id, start, cpu, now);
            return new(load, process.WorkingSet64 / 1048576d, process.PrivateMemorySize64 / 1048576d,
                gpu is not null && gpu.TryGetValue(process.Id, out var value) ? value : null);
        }
    }

    private readonly CpuReader recorder = new(), services = new(), ui = new(), core = new(), game = new();
    private readonly PerformanceGpu gpu = new();
    private Task? gpuWarmup;
    private Process? client;
    private long nextSearch;
    private string gameIssue = "";
    [DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] private static extern bool GetClientRect(IntPtr hwnd, out Rect rect);
    [StructLayout(LayoutKind.Sequential)]
    private struct Rect { public int Left, Top, Right, Bottom; }

    public int? GamePid { get; private set; }
    public bool Focused { get; private set; }

    public void FindGame(bool cloud)
    {
        GamePid = null;
        Focused = false;
        if (cloud) { gameIssue = UiText.Get("云游戏不统计本地游戏进程和帧率"); return; }
        try
        {
            if (client?.HasExited == true) { client.Dispose(); client = null; }
            if (client is null && Stopwatch.GetTimestamp() >= nextSearch)
            {
                nextSearch = Stopwatch.GetTimestamp() + 3 * Stopwatch.Frequency;
                var matches = Process.GetProcessesByName("Client-Win64-Shipping");
                if (matches.Length == 1) client = matches[0];
                else
                {
                    foreach (var match in matches) match.Dispose();
                    gameIssue = matches.Length == 0 ? UiText.Get("未检测到本地游戏") : UiText.Get("检测到多个游戏进程，无法确定目标");
                }
            }
            if (client is null) return;
            GamePid = client.Id;
            GetWindowThreadProcessId(GetForegroundWindow(), out var foreground);
            Focused = foreground == GamePid;
            gameIssue = Focused ? "" : UiText.Get("游戏未处于前台");
        }
        catch (Exception e) { gameIssue = UiText.Format($"游戏进程无法读取（{e.GetType().Name}）"); }
    }

    public PerformancePoint Sample(PerformanceTarget target, PerformanceWindow events, DiskUsage? disk,
        double seconds, PerformanceTrace? trace)
    {
        var issues = new List<string>();
        Dictionary<int, double>? values = null;
        string resolution = "";
        if (trace != null)
        {
            if (gameIssue.Length > 0) issues.Add(gameIssue);
            // The initial PDH provider lookup can take several seconds on a cold
            // machine. Keep recording CPU, frames and events while it initializes.
            gpuWarmup ??= Task.Run(() => gpu.Sample());
            if (!gpuWarmup.IsCompleted) issues.Add(UiText.Get("GPU 计数器预热中"));
            else
            {
                gpuWarmup.GetAwaiter().GetResult();
                if (!gpu.Ready)
                    issues.Add(gpu.Problem);
                else
                {
                    values = gpu.Sample(target.ShellPid ?? Environment.ProcessId, target.CorePid, GamePid, target.ServicesPid);
                    if (gpu.Problem.Length > 0) issues.Add(gpu.Problem);
                }
            }
            if (GamePid.HasValue && client is not null)
            {
                try
                {
                    client.Refresh();
                    if (GetClientRect(client.MainWindowHandle, out var rect) && rect.Right > 0 && rect.Bottom > 0)
                        resolution = $"{rect.Right}×{rect.Bottom}";
                    else issues.Add(UiText.Get("无法获取游戏分辨率"));
                }
                catch (Exception e) { issues.Add(UiText.Format($"游戏窗口不可用（{e.GetType().Name}）")); }
            }
        }
        if (disk?.Incomplete == true)
            issues.Add(UiText.Get("部分存储目录无法读取"));
        ProcessUsage? Read(CpuReader reader, int? pid, string name)
        {
            if (pid is null) return null;
            try
            {
                using var process = Process.GetProcessById(pid.Value);
                var reading = reader.Read(process, values);
                if (values is not null && reading.Gpu is null && gpu.Problem.Length == 0) issues.Add(name + UiText.Get(" 无 GPU 计数器"));
                return reading;
            }
            catch (Exception e) { issues.Add(UiText.Format($"{name} 采样失败（{e.GetType().Name}）")); return null; }
        }
        if (target.CorePid is null) issues.Add(UiText.Get("识别核心未连接"));
        var frames = trace?.Sample(GamePid, Focused) ?? default;
        var scene = target.Scene is "gameplay" or "bigMap" or "enteringBigMap" or "leavingBigMap" ? target.Scene : "unknown";
        var state = target.Localization is "waiting" or "recovering" or "tracking" or "stale" or "mapLocating" or "mapTracking"
            ? target.Localization : "unknown";
        ProcessUsage? recording = null;
        if (target.ShellPid is not null)
        {
            using var self = Process.GetCurrentProcess();
            recording = recorder.Read(self, null);
        }
        var serviceUsage = Read(services, target.ServicesPid, UiText.Get("后台服务"));
        return new(DateTimeOffset.Now, seconds, scene, state,
            target.ShellPid == 0 ? new ProcessUsage(0, 0, 0, 0) : Read(ui, target.ShellPid ?? Environment.ProcessId, UiText.Get("界面")),
            Read(core, target.CorePid, UiText.Get("识别核心")), Read(game, GamePid, UiText.Get("游戏")),
            Focused, resolution, frames, events, disk, trace is null ? "" : target.Cloud ? UiText.Get("云游戏无本地显示帧") : trace.Status,
            string.Join(" · ", issues), recording, serviceUsage, target.ServicesPid.HasValue);
    }

    public static DiskUsage MeasureStorage(string root)
    {
        double? Size(string folder)
        {
            try
            {
                var directory = new DirectoryInfo(Path.Combine(root, folder));
                var attrs = File.GetAttributes(directory.FullName);
                if ((attrs & FileAttributes.ReparsePoint) != 0 || (attrs & FileAttributes.Directory) == 0) return null;
                var options = new EnumerationOptions { RecurseSubdirectories = true, IgnoreInaccessible = false,
                    AttributesToSkip = FileAttributes.ReparsePoint };
                return directory.EnumerateFiles("*", options).Sum(f => f.Length) / 1048576d;
            }
            catch (FileNotFoundException) { return 0; }
            catch (DirectoryNotFoundException) { return 0; }
            catch (Exception) { return null; }
        }
        return new(Size("Logs"), Size("GuideCache"), Size("Diagnostics"), Size("Performance"));
    }

    public void Dispose()
    {
        client?.Dispose();
        if (gpuWarmup is { IsCompleted: false })
            _ = gpuWarmup.ContinueWith(_ => gpu.Dispose(), TaskScheduler.Default);
        else gpu.Dispose();
    }
}
