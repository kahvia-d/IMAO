using IMao_WinUI.Core.Helpers;
#nullable enable
using System.Diagnostics;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

namespace IMao_WinUI.Services;

internal readonly record struct ThreadCounter(int Tid, long Created, long Kernel, long User, ulong? Cycles, string Role);
internal readonly record struct ThreadUsage(int Tid, string Role, long Created, double? KernelMs, double? UserMs,
    ulong? Cycles, double? OneCorePercent);
internal sealed record ThreadWindow(DateTimeOffset At, int? Pid, long? StartQpc, long EndQpc,
    int Unreadable, int Ended, List<ThreadUsage> Threads, string Warning);

// Explicit recordings only. One pass over CoreHost per sampler tick, never
// over game threads. Keep just the previous counters, with no handles retained.
internal sealed class PerformanceThreads
{
    private Dictionary<int, ThreadCounter> previous = new();
    private int? lastPid;
    private long lastQpc;

    public ThreadWindow Sample(int? pid)
    {
        var rows = new List<ThreadCounter>();
        int failed = 0;
        if (pid is null) return Update(null, Stopwatch.GetTimestamp(), rows, 0, UiText.Get("识别核心未连接"));
        try
        {
            using var process = Process.GetProcessById(pid.Value);
            foreach (ProcessThread thread in process.Threads)
            {
                using (thread)
                {
                    using var handle = OpenThread(0x0800 /* THREAD_QUERY_LIMITED_INFORMATION */, false, thread.Id);
                    if (handle.IsInvalid || GetProcessIdOfThread(handle) != pid ||
                        !GetThreadTimes(handle, out var created, out _, out var kernel, out var user))
                    {
                        ++failed;
                        continue;
                    }
                    ulong? cycles = QueryThreadCycleTime(handle, out var value) ? value : null;
                    rows.Add(new(thread.Id, created, kernel, user, cycles, Role(handle)));
                }
            }
        }
        catch (Exception e)
        {
            return Update(pid, Stopwatch.GetTimestamp(), [], failed, UiText.Format($"识别核心线程采样失败（{e.GetType().Name}）"));
        }
        var warning = rows.Count == 0 ? UiText.Get("未取得识别核心线程样本") :
            failed > 0 ? UiText.Get("部分线程已退出或无法读取") :
            rows.Any(x => x.Role == "unavailable" || !x.Cycles.HasValue) ? UiText.Get("部分线程名称或周期计数不可用") : "";
        return Update(pid, Stopwatch.GetTimestamp(), rows, failed, warning);
    }

    internal ThreadWindow Update(int? pid, long qpc, List<ThreadCounter> rows, int failed, string warning = "")
    {
        var at = DateTimeOffset.Now;
        long? start = pid.HasValue && pid == lastPid && qpc > lastQpc && previous.Count != 0 ? lastQpc : null;
        var window = new List<ThreadUsage>(rows.Count);
        var next = new Dictionary<int, ThreadCounter>(rows.Count);
        int ended = start.HasValue ? previous.Count : 0;
        foreach (var row in rows)
        {
            // TIDs are recycled. Use the kernel creation FILETIME as part of
            // identity. A new thread needs a baseline, not a fabricated zero.
            double? kernel = null, user = null, load = null;
            ulong? cycles = null;
            if (start is long from && previous.TryGetValue(row.Tid, out var old) && row.Created == old.Created)
            {
                --ended;
                if (row.Kernel >= old.Kernel && row.User >= old.User)
                {
                    kernel = (row.Kernel - old.Kernel) / (double)TimeSpan.TicksPerMillisecond;
                    user = (row.User - old.User) / (double)TimeSpan.TicksPerMillisecond;
                    load = Math.Min(100, (kernel.Value + user.Value) * 100 / Stopwatch.GetElapsedTime(from, qpc).TotalMilliseconds);
                }
                if (row.Cycles >= old.Cycles) cycles = row.Cycles - old.Cycles;
            }
            window.Add(new(row.Tid, row.Role, row.Created, kernel, user, cycles, load));
            next[row.Tid] = row;
        }
        previous = next;
        lastPid = pid;
        lastQpc = qpc;
        return new(at, pid, start, qpc, failed, ended, window, warning);
    }

    // Never export arbitrary thread descriptions set by third-party libraries.
    private static string Role(SafeFileHandle handle)
    {
        if (GetThreadDescription(handle, out var name) < 0) return "unavailable";
        try
        {
            var role = Marshal.PtrToStringUni(name);
            return role switch
            {
                "IMao.capture" or "IMao.localization" or "IMao.visibility" or "IMao.hotkeys" or
                "IMao.ocr" or "IMao.visual" or "IMao.viewport" or "IMao.readout" or "IMao.overlay" or
                "IMao.route" or "IMao.auto-route" => role,
                _ => "other"
            };
        }
        finally { LocalFree(name); }
    }

    [DllImport("kernel32.dll")] private static extern SafeFileHandle OpenThread(uint access, bool inherit, int tid);
    [DllImport("kernel32.dll")] private static extern int GetProcessIdOfThread(SafeFileHandle thread);
    [DllImport("kernel32.dll")] private static extern bool GetThreadTimes(SafeFileHandle thread,
        out long created, out long exit, out long kernel, out long user);
    [DllImport("kernel32.dll")] private static extern bool QueryThreadCycleTime(SafeFileHandle thread, out ulong cycles);
    [DllImport("kernel32.dll")] private static extern int GetThreadDescription(SafeFileHandle thread, out IntPtr name);
    [DllImport("kernel32.dll")] private static extern IntPtr LocalFree(IntPtr value);
}
