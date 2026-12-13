#nullable enable
using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Threading;

namespace IMao_WinUI.Services;

internal sealed class PerformanceMemoryDiagnostics : IDisposable
{
    private readonly object gate = new();
    private readonly string session = Guid.NewGuid().ToString("N");
    private readonly Action<string> log;
    private readonly StreamWriter writer;
    private readonly int limit;
    private readonly PerformanceMemoryPages probe = new();
    private readonly Timer timer;
    private readonly bool profile = Environment.GetEnvironmentVariable("IMAO_MEMORY_PROFILE") == "1";
    [DllImport("kernel32.dll")]
    private static extern uint GetProcessHeaps(uint count, IntPtr heaps);

    private static long[] Generations(GCMemoryInfo info)
    {
        var data = info.GenerationInfo;
        var result = new long[data.Length];
        for (int i = 0; i < data.Length; ++i) result[i] = data[i].SizeAfterBytes;
        return result;
    }

    private int ticks;
    private long pairedHigh;
    private Process? core;
    private int rows, dropped, errors, launches;
    private bool disposed;
    public string DirectoryPath { get; }

    public static PerformanceMemoryDiagnostics? Start(string? enabled, string root, Action<string> log, int limit = 1800)
    {
        if (enabled != "1") return null;
        try { return new PerformanceMemoryDiagnostics(root, log, limit); }
        catch (Exception ex) { log("memory-start-failed " + ex.GetType().Name); return null; }
    }

    private PerformanceMemoryDiagnostics(string root, Action<string> log, int limit)
    {
        this.log = log;
        this.limit = limit;
        DirectoryPath = Path.Combine(root, session);
        Directory.CreateDirectory(DirectoryPath);
        writer = new StreamWriter(Path.Combine(DirectoryPath, "ui.jsonl")) { AutoFlush = true };
        Mark("ui-start");
        timer = new Timer(Tick, null, 1000, 1000);
        AppDomain.CurrentDomain.ProcessExit += OnExit;
    }

    private void Tick(object? state)
    {
        // Avoid a backlog of callbacks if enumeration is slow under memory pressure.
        if (!Monitor.TryEnter(gate, 200)) { Interlocked.Increment(ref dropped); return; }
        try
        {
            if (disposed) return;
            ++ticks;
            Mark("sample");
        }
        finally { Monitor.Exit(gate); }
    }

    public void ConfigureChild(ProcessStartInfo start)
    {
        start.Environment["IMAO_MEMORY_DIAGNOSTICS"] = "1";
        start.Environment["IMAO_MEMORY_SESSION"] = session;
    }

    // Keep the original process handle for the entire sampling window. Never look up a recycled PID.
    public void Attach(Process child)
    {
        lock (gate)
        {
            core = child;
            pairedHigh = 0;
            launches++;
            Mark("core-launched");
        }
    }

    public void Detach()
    {
        lock (gate) core = null;
    }

    private void Failure(string step, Exception ex)
    {
        if (++errors == 1) log($"memory-{step}-failed {ex.GetType().Name}");
    }

    private object? Pages(Process process)
    {
        try { return probe.Read(process.SafeHandle); }
        catch (Exception ex)
        {
            Failure("pages", ex);
            return new { error = ex.GetType().Name, code = (ex as Win32Exception)?.NativeErrorCode };
        }
    }

    // Read both totals together, before either expensive working-set enumeration.
    // After startup only walk every fifth second, or on a new combined high.
    private bool ShouldSample(string stage, long total)
    {
        bool high = total > pairedHigh;
        pairedHigh = Math.Max(pairedHigh, total);
        return high || stage != "sample" || ticks <= 10 || ticks % 5 == 0;
    }

    public void Mark(string stage)
    {
        lock (gate)
        {
            if (disposed) return;
            if (rows >= limit - 1 && stage != "ui-exit") { Interlocked.Increment(ref dropped); return; }
            try
            {
                using var ui = Process.GetCurrentProcess();
                var utcMs = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
                var (working, commit, peakWorking) = PerformanceMemoryPages.Totals(ui.SafeHandle);
                object? child = null;
                if (core != null)
                {
                    try
                    {
                        if (core.HasExited) child = new { pid = core.Id, exited = true };
                        else
                        {
                            var totals = PerformanceMemoryPages.Totals(core.SafeHandle);
                            if (!ShouldSample(stage, working + totals.working)) return;
                            child = new { pid = core.Id, totals.working, totals.commit, peakWorking = totals.peak, pages = Pages(core) };
                        }
                    }
                    catch (Exception ex) { Failure("child", ex); child = new { error = ex.GetType().Name }; }
                }
                else if (!ShouldSample(stage, working)) return;
                var gc = GC.GetGCMemoryInfo();
                writer.WriteLine(JsonSerializer.Serialize(new
                {
                    utcMs, stage, pid = ui.Id, working, commit, peakWorking,
                    gcEstimate = GC.GetTotalMemory(false), gcAllocated = GC.GetTotalAllocatedBytes(false),
                    gcLastCommitted = gc.TotalCommittedBytes, gcCollections = GC.CollectionCount(2),
                    gcLastFragmented = gc.FragmentedBytes, defaultHeap = PerformanceMemoryPages.DefaultHeap(),
                    pages = Pages(ui), core = child, probeBytes = probe.BufferBytes,
                    gpu = profile ? PerformanceGpuMemory.Read() : null,
                    heapCount = profile ? GetProcessHeaps(0, IntPtr.Zero) : (uint?)null,
                    gcGenerations = profile ? Generations(gc) : null,
                    dropped, errors
                }));
                rows++;
            }
            catch (Exception ex) { Interlocked.Increment(ref dropped); Failure("write", ex); }
        }
    }

    private void OnExit(object? sender, EventArgs args) => Dispose();
    public void Dispose()
    {
        lock (gate)
        {
            if (disposed) return;
            timer.Dispose();
            AppDomain.CurrentDomain.ProcessExit -= OnExit;
            Mark("ui-exit");
            disposed = true;
            try
            {
                writer.Dispose();
                PerformanceMemoryReport.Write(DirectoryPath, launches);
            }
            catch (Exception ex) { log("memory-report-failed " + ex.GetType().Name); }
        }
    }
}
