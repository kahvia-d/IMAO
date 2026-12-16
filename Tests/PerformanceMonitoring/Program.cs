using IMao_WinUI.Services;
using System.Text.Json;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Globalization;

// The report fixtures below assert Chinese labels and decimal points.
CultureInfo.CurrentCulture = CultureInfo.CurrentUICulture = CultureInfo.GetCultureInfo("zh-CN");

static void Check(bool ok, string name)
{
    if (!ok) throw new Exception(name);
    Console.WriteLine($"PASS {name}");
}

Check(PerformanceMonitor.NextTick(TimeSpan.FromMilliseconds(1250), null) == TimeSpan.FromSeconds(2) &&
      PerformanceMonitor.NextTick(TimeSpan.FromMilliseconds(5350), null) == TimeSpan.FromSeconds(6) &&
      PerformanceMonitor.NextTick(TimeSpan.FromMilliseconds(1100), TimeSpan.FromMilliseconds(1250)) == TimeSpan.FromMilliseconds(1250),
    "variable sample work never adds cumulative drift or extends the recording limit");
var diagnosticsRoot = Path.Combine(Path.GetTempPath(), "IMaoMemoryTests-" + Guid.NewGuid().ToString("N"));
Check(PerformanceMemoryDiagnostics.Start(null, diagnosticsRoot, _ => { }) is null &&
      PerformanceMemoryDiagnostics.Start("true", diagnosticsRoot, _ => { }) is null && !Directory.Exists(diagnosticsRoot),
    "startup diagnostics are opt-in and do not touch storage when disabled");
if (OperatingSystem.IsWindows() && Environment.Is64BitProcess)
{
    Directory.CreateDirectory(diagnosticsRoot);
    var dummyDescriptor = Path.Combine(diagnosticsRoot, $"imd-{Guid.NewGuid():N}.tmp");
    using (var file = System.IO.MemoryMappedFiles.MemoryMappedFile.CreateFromFile(dummyDescriptor, FileMode.CreateNew, null, 65536))
    using (var view = file.CreateViewAccessor())
    using (var current = Process.GetCurrentProcess())
    {
        for (int offset = 0; offset < 65536; offset += Environment.SystemPageSize) view.Write(offset, (byte)1);
        var counted = JsonSerializer.SerializeToElement(new PerformanceMemoryPages().Read(current.SafeHandle));
        Check(counted.GetProperty("descriptorResident").GetInt64() >= 65536 && !counted.ToString().Contains("imd-"),
            "mapped descriptor pages are classified without disclosing their backing path");
    }
    Check(PerformanceMemoryPages.Classify(@"X:\private\microsoft.ui.xaml.dll") == "winui" &&
          PerformanceMemoryPages.Classify(@"X:\IMao\onnxruntime.dll") == "onnx" &&
          PerformanceMemoryPages.Classify(@"X:\IMao\OpenCV_world4100.dll") == "opencv" &&
          PerformanceMemoryPages.Classify(@"X:\IMao\imd-0123456789abcdef0123456789abcdeZ.tmp") == "other" &&
          PerformanceMemoryPages.Classify(@"X:\IMao\imd-0123456789abcdef0123456789abcdef.tmp") == "descriptor" &&
          PerformanceMemoryPages.Classify(@"X:\private\NEVER_EXPORT.dll") == "other",
        "only fixed module groups and exact descriptor names are accepted");
    static long Allocated() => JsonSerializer.SerializeToElement(PerformanceMemoryPages.DefaultHeap()).GetProperty("allocated").GetInt64();
    long initial = Allocated();
    const int bytes = 8 * 1024 * 1024;
    var block = Marshal.AllocHGlobal(bytes);
    long holding;
    try { holding = Allocated(); }
    finally { Marshal.FreeHGlobal(block); }
    Check(holding - initial >= bytes * 0.9 && holding - Allocated() >= bytes * 0.9,
        "the default heap follows a known allocate/free cycle independently of residency");
    var graphics = JsonSerializer.SerializeToElement(PerformanceGpuMemory.Read());
    Check((graphics.TryGetProperty("local", out var video) && video.GetInt64() >= 0 &&
            graphics.GetProperty("nonLocal").GetInt64() >= 0 && graphics.GetProperty("adapters").GetInt32() > 0) ||
        graphics.GetProperty("error").GetInt32() != 0, "GPU probe reports per-process bytes or a specific error");
    var failures = new List<string>();
    using var memoryTrace = PerformanceMemoryDiagnostics.Start("1", diagnosticsRoot, failures.Add, limit: 4)!;
    var childInfo = new ProcessStartInfo { UseShellExecute = false };
    memoryTrace.ConfigureChild(childInfo);
    Check(Guid.TryParseExact(childInfo.Environment["IMAO_MEMORY_SESSION"], "N", out _),
        "child receives only a fresh memory session identifier");
    memoryTrace.Mark("ui-ready");
    memoryTrace.Mark("closing");
    memoryTrace.Mark("closing");
    memoryTrace.Dispose();
    var lines = File.ReadAllLines(Path.Combine(memoryTrace.DirectoryPath, "ui.jsonl"));
    var first = JsonDocument.Parse(lines.First()).RootElement;
    var pages = first.GetProperty("pages");
    Check(pages.GetProperty("private").GetInt64() > 0 &&
        pages.GetProperty("private").GetInt64() + pages.GetProperty("shareable").GetInt64() ==
        pages.GetProperty("image").GetInt64() + pages.GetProperty("mapped").GetInt64() +
        pages.GetProperty("heapAndStacks").GetInt64() + pages.GetProperty("unknown").GetInt64(),
        "two views of the same resident pages reconcile without double counting");
    foreach (var type in new[] { "image", "mapped" })
        Check(pages.GetProperty(type + "Groups").EnumerateObject().Sum(g => g.Value.GetInt64()) == pages.GetProperty(type).GetInt64(),
            type + " resident groups reconcile exactly");
    var heap = first.GetProperty("defaultHeap");
    Check(heap.GetProperty("allocated").GetInt64() > 0 && heap.GetProperty("committed").GetInt64() >= heap.GetProperty("allocated").GetInt64() &&
          first.GetProperty("gcLastFragmented").GetInt64() >= 0 && !lines.Any(l => l.Contains(@"\\")),
        "UI heap and GC metrics are captured without module paths");
    Check(first.GetProperty("stage").GetString() == "ui-start" && first.GetProperty("gcEstimate").GetInt64() > 0 &&
        first.GetProperty("commit").GetInt64() > 0 && lines.Length == 4 && lines.Last().Contains("ui-exit") &&
        lines.Last().Contains("\"dropped\":1") && failures.Count == 0,
        "bounded startup capture reserves exit, reports overflow, and stops idempotently");
    Check(File.Exists(Path.Combine(memoryTrace.DirectoryPath, "report.txt")), "exit writes a readable summary");
    // Replaying old-format UI records must neither invent heap values nor
    // carry native details over a restart or a long sampling gap.
    string replay = Path.Combine(diagnosticsRoot, "replay");
    Directory.CreateDirectory(replay);
    var oldPages = new { @private = 100, queryError = 0 };
    File.WriteAllText(Path.Combine(replay, "ui.jsonl"), JsonSerializer.Serialize(new {
        utcMs = 10000, stage = "ui-exit", working = 200, pages = oldPages,
        core = new { pid = 17, working = 300, pages = oldPages }
    }));
    string Core(int pid, int time, int index) => JsonSerializer.Serialize(new {
        utcMs = time, pid, stage = "sample", working = 99, ownedIndex = index * 1048576L, trackingFailures = 0, mappingErrors = 0
    });
    var replayFile = Path.Combine(replay, "core-17.jsonl");
    File.WriteAllLines(replayFile, [Core(18, 10000, 11), Core(17, 9550, 12), Core(17, 10123, 13)]);
    PerformanceMemoryReport.Write(replay, 1);
    var peakDetail = File.ReadAllText(Path.Combine(replay, "report.txt"));
    Check(peakDetail.Contains("偏差 +123 ms") && peakDetail.Contains("搜索树估算 13.0") &&
        peakDetail.Contains("默认堆未提供"), "only the nearest sample from the correct process explains the paired peak");
    CultureInfo.CurrentUICulture = CultureInfo.GetCultureInfo("en-US");
    PerformanceMemoryReport.Write(replay, 1);
    var englishPeak = File.ReadAllText(Path.Combine(replay, "report.txt"));
    Check(englishPeak.Contains("Difference +123 ms") && englishPeak.Contains("Estimated world map search tree 13.0") &&
        englishPeak.Contains("Default heap unavailable"), "English peak report identifies the same sample");
    CultureInfo.CurrentUICulture = CultureInfo.GetCultureInfo("zh-CN");
    File.WriteAllLines(replayFile, [Core(18, 10000, 11), Core(17, 7000, 12)]);
    PerformanceMemoryReport.Write(replay, 1);
    Check(File.ReadAllText(Path.Combine(replay, "report.txt")).Contains("无可对齐的核心样本"),
        "missing synchronized details are explicit when the only matching sample is stale");
    string Pair(int time, int mib) => JsonSerializer.Serialize(new {
        utcMs = time, stage = "sample", working = 1048576, pages = oldPages,
        core = new { pid = 17, working = (mib - 1) * 1048576, pages = oldPages }
    });
    string Boundary(int time, string stage) => JsonSerializer.Serialize(new { pid = 17, utcMs = time, stage, working = 99 });
    File.WriteAllLines(Path.Combine(replay, "ui.jsonl"),
        [Pair(500, 900), Pair(1010, 300), Pair(1800, 600), Pair(2010, 800), Pair(2800, 500)]);
    File.WriteAllLines(replayFile, [Boundary(1000, "recognition-start"), Core(17, 1700, 41), Boundary(1900, "session-stopped"),
        Boundary(2100, "recognition-start"), Core(17, 2680, 45), Boundary(2810, "session-stopped")]);
    PerformanceMemoryReport.Write(replay, 1);
    var sessions = File.ReadAllText(Path.Combine(replay, "report.txt"));
    Check(sessions.Contains("第 1 段探索  工作集合计峰值 600.0") && sessions.Contains("第 2 段探索  工作集合计峰值 500.0") &&
        sessions.Contains("偏差 -100 ms") && sessions.Contains("偏差 -120 ms"),
        "exploration peaks exclude higher startup and idle totals and never use a post-stop core snapshot");
    Directory.Delete(diagnosticsRoot, true);
}
if (args.Length >= 2)
{
    var memoryRoot = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "IMao-WinUI", "Diagnostics", "Memory");
    var traceErrors = new List<string>();
    using var trace = PerformanceMemoryDiagnostics.Start("1", memoryRoot, traceErrors.Add)!;
    var host = Path.GetFullPath(args[1]);
    string pipeName = "IMao.MemoryTest." + Guid.NewGuid().ToString("N");
    var startInfo = new ProcessStartInfo(Path.Combine(host, "IMao-CoreHost.exe"), "--pipe " + pipeName)
        { WorkingDirectory = host, UseShellExecute = false, CreateNoWindow = true };
    if (args.Length >= 3)
        startInfo.Arguments += " --resource-snapshot \"" + Path.GetFullPath(args[2]) + "\"";
    trace.ConfigureChild(startInfo);
    using var child = Process.Start(startInfo)!;
    trace.Attach(child);
    using (var pipe = new System.IO.Pipes.NamedPipeClientStream(".", pipeName,
        System.IO.Pipes.PipeDirection.InOut, System.IO.Pipes.PipeOptions.Asynchronous))
    {
        await pipe.ConnectAsync(30000);
        trace.Mark("core-ready");
        await Task.Delay(5500);
    }
    await child.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(30));
    trace.Detach();
    trace.Dispose();
    var coreRows = File.ReadAllLines(Path.Combine(trace.DirectoryPath, $"core-{child.Id}.jsonl"))
        .Select(line => JsonDocument.Parse(line).RootElement.Clone()).ToArray();
    Check(coreRows.First().GetProperty("stage").GetString() == "core-start" &&
        coreRows.Last().GetProperty("stage").GetString() == "core-exit" &&
        coreRows.Any(row => row.GetProperty("stage").GetString() == "core-shutdown") &&
        coreRows.Any(row => row.GetProperty("stage").GetString() == "sample"),
        "real CoreHost emits startup, background, post-shutdown and exit checkpoints");
    Check(coreRows.All(row => row.GetProperty("owners").EnumerateObject().Sum(owner =>
        owner.Value.GetProperty("allocated").GetInt64() - owner.Value.GetProperty("freed").GetInt64())
        == row.GetProperty("matLive").GetInt64() && row.GetProperty("trackingFailures").GetInt64() == 0),
        "each native snapshot reconciles owner balances with unique live allocations");
    Check(coreRows.All(row => row.GetProperty("owners").EnumerateObject().Sum(owner =>
        owner.Value.GetProperty("atMatPeak").GetInt64()) == row.GetProperty("matPeak").GetInt64()),
        "peak owners describe simultaneous allocations and add up to the retained peak");

    Check(coreRows.All(r => r.GetProperty("matResident").GetInt64() + r.GetProperty("matChanged").GetInt64() <= r.GetProperty("matLive").GetInt64() &&
        r.GetProperty("owners").EnumerateObject().Sum(x => x.Value.GetProperty("resident").GetInt64()) == r.GetProperty("matResident").GetInt64()),
        "mat resident byte counts reconcile and exclude changed buffers");
    var samples = File.ReadAllLines(Path.Combine(trace.DirectoryPath, "ui.jsonl"))
        .Select(line => JsonDocument.Parse(line).RootElement.Clone()).ToArray();
    Check(samples.Count(row => row.GetProperty("stage").GetString() == "sample") >= 3 &&
        samples.Any(row => row.GetProperty("core").ValueKind == JsonValueKind.Object &&
            row.GetProperty("core").GetProperty("pages").TryGetProperty("descriptorResident", out var resident) &&
            resident.GetInt64() >= 0),
        "startup samples include the child working-set partition and descriptor residency");
    var summary = File.ReadAllText(Path.Combine(trace.DirectoryPath, "report.txt"));
    Check(traceErrors.Count == 0 && summary.Contains("双进程") && summary.Contains("工作集合计最高时") &&
        summary.Contains("core-exit") && !summary.Contains("警告") && !summary.Contains(host),
        "same-session summary includes both processes without exporting paths or missing samples");
    Check(coreRows.All(r => r.GetProperty("defaultHeap").GetProperty("allocated").GetInt64() > 0 &&
        r.GetProperty("ownedIndex").GetInt64() >= 0 && r.GetProperty("ownedDescriptors").GetInt64() >= 0 &&
        r.GetProperty("featureRows").GetInt64() >= 0 && r.GetProperty("mapKeypoints").GetInt64() >= 0 &&
        r.GetProperty("ocr").GetProperty("status").GetString() == "idle"),
        "native record includes live cache sizes, default heap and an idle OCR state");
    Check(summary.Contains("默认堆") && summary.Contains("映像分组") && summary.Contains("偏差") && summary.Contains("搜索树"),
        "peak breakdown aligns the corresponding core snapshot and distinguishes metric scopes");
    if (Environment.GetEnvironmentVariable("IMAO_MEMORY_PROFILE") == "1")
    {
        Check(coreRows.All(r => r.TryGetProperty("profile", out var detail) &&
            detail.GetProperty("private").EnumerateObject().Sum(g => g.Value.GetInt64()) ==
                detail.GetProperty("privateResident").GetInt64() &&
            detail.GetProperty("queryErrors").GetInt32() == 0 && detail.GetProperty("missed").GetInt32() == 0 &&
            detail.GetProperty("overlaps").GetInt32() == 0), "native profile partitions the same private resident pages exactly once");
        Check(coreRows.All(r => r.GetProperty("profile").GetProperty("heapWalkError").GetInt32() == 0 &&
            r.GetProperty("owners").EnumerateObject().Sum(o => o.Value.GetProperty("privateResident").GetInt64()) ==
                r.GetProperty("profile").GetProperty("private").GetProperty("mat").GetInt64()),
            "default heap scans finish and the private image subtotal reconciles by producer");
        Check(samples.Any(r => r.GetProperty("gpu").ValueKind == JsonValueKind.Object &&
             r.GetProperty("heapCount").GetInt32() > 0 && r.GetProperty("gcGenerations").GetArrayLength() > 0),
             "opt-in UI snapshots include GPU, heap and managed generation metrics");
        Check(summary.Contains("私有驻留分解") && summary.Contains(".cpp:") && !summary.Contains("符号不可用"),
            "profile summary includes symbolized allocation sites");
    }
    var destination = Path.Combine(Path.GetFullPath(args[0]), "memory-" + Path.GetFileName(trace.DirectoryPath));
    Directory.CreateDirectory(destination);
    foreach (string source in Directory.GetFiles(trace.DirectoryPath))
        File.Copy(source, Path.Combine(destination, Path.GetFileName(source)));
    Directory.Delete(trace.DirectoryPath, true);
}
var events = new PerformanceEvents();
events.Record("coordinate-readout-latency", "request=7 secret=NEVER_EXPORT captureToConsumeMs=95.5 submitToCompleteMs=2.5");
events.Record("coordinate-readout-latency", "captureToConsumeMs=NaN submitToCompleteMs=-43");
events.Record("visual-local-tracking-time", "durationMs=5 accepted=1");
events.Record("visual-local-tracking-time", "durationMs=9 accepted=0");
events.Record("map-viewport-result", "accepted=true scope=global durationMs=120.4");
events.Record("capture-cadence", "fps=19.52 captureAvgMs=4.32");
events.Record("coordinate-recovery", "reason=three-local-tracking-failures");
events.Record("player-location-reacquire", "hints=1");
var data = events.Take();
Check(data.OcrAge.Mean == 95.5 && data.OcrWork.Mean == 2.5 && data.Tracking.Mean == 7 && data.Tracked == 1,
    "separate OCR latency from inference, validate numbers and count tracking results");
Check(data.CaptureFps.Mean == 19.52 && data.Map.Mean == 120.4 && data.Lost == 1 && data.Reacquired == 1,
    "map, capture, loss and reacquisition are distinct");
Check(events.Take().OcrAge.Count == 0 && !JsonSerializer.Serialize(data).Contains("NEVER_EXPORT"),
    "windows reset without retaining or exporting raw log text");

var frames = new PerformanceFrames(572);
frames.Read("Application,ProcessID,SwapChainAddress,Dropped,msBetweenPresents,msBetweenDisplayChange");
foreach (var row in new[] { "game.exe,572,main,0,8,10", "game.exe,572,main,0,8,60", "game.exe,572,main,0,8,30",
        "game.exe,572,main,1,8,200", "other,900,main,0,8,400", "game.exe,572,side,0,8,600",
        "game.exe,572,main,0,8,0", "game.exe,572,main,0,8,NaN" }) frames.Read(row);
var window = frames.Take(true);
Check(window.Fps == 30 && window.Count == 3 && window.Stutters == 1, "display changes only, main swap chain, filter PID and dropped frames");
Check(Math.Abs(frames.OnePercentLow!.Value - 1000d / 60) < 0.001, "1% low is based on slowest displayed intervals");
frames.Read("game.exe,572,main,0,8,900");
Check(frames.Take(false).Fps is null && frames.Take(true).Count == 0 && frames.Total.Count == 3,
    "ignore unfocused gameplay and keep missing FPS distinct from zero");
var absent = new PerformanceFrames(5);
absent.Read("ProcessID,msBetweenPresents");
Check(absent.Problem.Length > 0 && absent.OnePercentLow is null, "an incompatible CSV header never becomes a frame estimate");

var blocked = new PerformanceFrames(5);
blocked.Read("error: failed to start trace session: access denied.");
Check(blocked.Problem.Contains("权限") && blocked.Total.Fps is null, "permission failure is visible even for a zero exit code");

var rawFrames = new PerformanceFrames(572);
var csv = new StringWriter(System.Globalization.CultureInfo.InvariantCulture);
rawFrames.Read("Application,ProcessID,SwapChainAddress,Dropped,msBetweenDisplayChange,msUntilDisplayed,QPCTime");
rawFrames.Read("NEVER_EXPORT,572,main,0,3365.375,2.5,400000000");
rawFrames.Read("NEVER_EXPORT,572,main,0,11.125,3,400100000");
rawFrames.Read("NEVER_EXPORT,572,side,0,11,2,400010000");
rawFrames.Read("NEVER_EXPORT,572,main,1,999,2,400020000");
rawFrames.Read("NEVER_EXPORT,573,main,0,999,2,400030000");
var rawWindow = rawFrames.Take(true, csv);
rawFrames.Read("NEVER_EXPORT,572,main,0,42,1,400200000");
rawFrames.Take(false, csv);
rawFrames.Take(true, csv);
var rows = csv.ToString().Split(Environment.NewLine, StringSplitOptions.RemoveEmptyEntries).Select(x => x.Split(',')).ToList();
var delayed = rows.Single(x => x[4] == "400000000");
Check(rows.Count == 4 && rows.Count(x => x[3] == "1") == 2 && rows.Last()[2] == "0" &&
    rawWindow.Count == 2 && rawFrames.Total.Stutters == 1 && !csv.ToString().Contains("NEVER_EXPORT"),
    "raw frames retain focus and chain selection without dropped frames, foreign PID or process text");
Check(long.Parse(delayed[6]) == 400000000L + (long)Math.Round(Stopwatch.Frequency * .0025)
    && delayed[7] == "3365.375", "delayed frames use present QPC plus display latency, never the reader clock");
var missingClock = new PerformanceFrames(572);
missingClock.Read("ProcessID,SwapChainAddress,Dropped,msBetweenDisplayChange");
missingClock.Read("572,main,0,12");
var missingCsv = new StringWriter();
Check(missingClock.Take(true, missingCsv).Count == 1 && missingCsv.ToString().Trim().EndsWith(",,,,12")
    && missingClock.Untimed == 1, "legacy display intervals remain usable with missing timestamps explicitly counted");

var threads = new PerformanceThreads();
var at = Stopwatch.GetTimestamp();
ThreadCounter Counter(long created, long cpu) => new(77, created, 0, cpu, (ulong)cpu, "IMao.capture");
var baseline = threads.Update(101, at, [Counter(100, 9000000)], 0);
var hot = threads.Update(101, at + Stopwatch.Frequency, [Counter(100, 19000000)], 0);
var reused = threads.Update(101, at + 2 * Stopwatch.Frequency, [Counter(101, 20000000)], 0);
var switched = threads.Update(201, at + 3 * Stopwatch.Frequency, [Counter(101, 30000000)], 1);
Check(baseline.Threads.Single().OneCorePercent is null && hot.Threads.Single().OneCorePercent == 100
    && hot.Threads.Single().UserMs == 1000 && hot.Threads.Single().Cycles == 10000000,
    "a second of thread work is one full logical CPU independent of machine size");
Check(reused.Threads.Single().OneCorePercent is null && switched.Threads.Single().OneCorePercent is null &&
    switched.Unreadable == 1, "PID and TID reuse reset counters and unreadable threads stay explicit");
var realThreads = threads.Sample(Environment.ProcessId);
Check(realThreads.Threads.Count > 0 && realThreads.EndQpc >= at, "real Windows thread snapshot contains the recorder test process");

var mixed = new PerformanceEvents();
mixed.Record("coordinate-readout-latency","eligible=0 captureToConsumeMs=213500 submitToCompleteMs=3");
mixed.Record("coordinate-readout-latency","eligible=1 captureToConsumeMs=4300 submitToCompleteMs=4278");
var merged = new PerformanceWindow();
merged.Merge(mixed.Take());
Check(merged.OcrAge.Count == 1 && merged.OcrAge.Mean == 4300 && merged.OcrWork.Count == 2 &&
      merged.OcrWork.Peak == 4278 && merged.StaleOcrAge.Count == 1 && merged.StaleOcrAge.Peak == 213500,
    "separate expired deliveries while retaining real inference stalls and all worker costs");
var map = new PerformanceEvents();
map.Record("game-state", "state=BigMap observed=BigMap");
map.Record("game-state", "state=BigMap observed=BigMap");
map.Record("map-viewport-result", "accepted=false scope=global durationMs=14");
Check(map.Take() is { MapOpened: 1, FirstMap.Count: 0, GlobalSearches: 1 }, "open map survives a failed search across sample windows");
map.Record("map-viewport-result", "accepted=true scope=local durationMs=10");
map.Record("map-viewport-result", "accepted=true scope=local durationMs=12");
map.Record("game-state", "state=Gameplay");
Check(map.Take() is { MapClosed: 1, FirstMap.Count: 1 }, "first accepted match is timed once per map opening");

var liveWindow = new PerformanceWindow();
liveWindow.Tracking.Add(18); liveWindow.Tracked++;
var remoteSample = new PerformancePoint(DateTimeOffset.UtcNow, 8, "gameplay", "tracking", new(0, 0, 0, 0),
    new(4, 500, 320, 1), null, false, "", default, liveWindow, null, "", "", new(0.2, 46, 22, null));
var roundTrip = JsonSerializer.Deserialize<PerformancePoint>(JsonSerializer.Serialize(remoteSample))!;
Check(roundTrip.TotalCpu == 4.2 && roundTrip.TotalWorking == 546 && roundTrip.TotalPrivate == 342 &&
    roundTrip.Events.Tracking.Mean == 18 && roundTrip.Events.TrackingPercent == 100,
    "recording IPC preserves tracking samples and counts a detached shell as zero and the recorder once");
var serviceSample = remoteSample with { Services = new(0.25, 58, 23, null) };
var serviceRoundTrip = JsonSerializer.Deserialize<PerformancePoint>(JsonSerializer.Serialize(serviceSample))!;
Check(serviceRoundTrip.TotalWorking == 604 && serviceRoundTrip.TotalPrivate == 365 &&
    serviceRoundTrip.TotalCpu == 4.45 && serviceRoundTrip.Ui?.WorkingMiB == 0,
    "headless services are distinct from the UI and included exactly once in all totals");
Check((serviceSample with { Services = new(null, 58, 23, null) }).TotalCpu == null,
    "new worker CPU warmup is not counted as zero");
var failedService = remoteSample with { ServicesExpected = true };
Check(failedService.TotalWorking == null && failedService.TotalPrivate == null && failedService.TotalCpu == null,
    "unreadable background services cannot silently under-report combined process costs");
var root = Path.Combine(Path.GetFullPath(args[0]), Guid.NewGuid().ToString("N"));
await using (var shell = new PerformanceMonitor(root, "test", () => new PerformanceTarget(null, true, "", "")))
{
    shell.RemoteCommand = (_, _) => Task.CompletedTask;
    shell.AcceptRecording(JsonSerializer.SerializeToElement(new { active = true, seconds = 60, point = remoteSample }));
    Check(shell.IsRecording && shell.Limit == TimeSpan.FromMinutes(1) && shell.Snapshot().Last().TotalWorking == 546,
        "restoring a shell reattaches the active recorder");
    shell.AcceptRecording(JsonSerializer.SerializeToElement(new { active = false, error = "", point = remoteSample }));
    Check(!shell.IsRecording && shell.Snapshot().Count(x => x.At == remoteSample.At) == 1,
        "final recorder update does not double-count the latest sample");
}
await using var monitor = new PerformanceMonitor(root, "test", () => new PerformanceTarget(null, true, "gameplay", "NEVER_EXPORT"));
await Task.Delay(350);
Check(!Directory.Exists(root), "rolling mode writes no files");
monitor.Start(TimeSpan.FromMilliseconds(1250));
monitor.Record("game-state", "state=BigMap");
bool duplicate = false;
try { monitor.Start(null); } catch (InvalidOperationException) { duplicate = true; }
Check(duplicate, "overlapping sessions refused");
monitor.Record("coordinate-readout-latency", "secret=NEVER_EXPORT captureToConsumeMs=88 submitToCompleteMs=3");
monitor.MarkTeleport();
await monitor.Completion.WaitAsync(TimeSpan.FromSeconds(15));
Check(!monitor.IsRecording && monitor.Error.Length == 0, "timed capture finalizes automatically " + monitor.Error);
var report = PerformanceReport.List(root).Single();
Check(report.OcrAgeMs == 88 && report.Teleports == 1 && report.GameFps is null && report.FrameStatus.Length > 0,
    "real report records explicit markers and explains unavailable game frames");
var path = Path.Combine(root, report.Id);
var contents = File.ReadAllText(Path.Combine(path, "timeline.jsonl"));
Check(!contents.Contains("NEVER_EXPORT") && File.Exists(Path.Combine(path, "report.html")) && File.Exists(Path.Combine(path, "summary.json")),
    "local readable report and structured timeline without raw event text");
Check(report.QpcFrequency == Stopwatch.Frequency && report.LogicalProcessors == Environment.ProcessorCount &&
    File.ReadLines(Path.Combine(path, "frames.csv")).Single().Contains("DisplayQpc") &&
    File.ReadLines(Path.Combine(path, "threads.jsonl")).Count() == report.Samples &&
    htmlHasDiagnostics(path), "timed recording flushes both diagnostic files and explains unavailable samples");
static bool htmlHasDiagnostics(string dir) => File.ReadAllText(Path.Combine(dir, "report.html")).Contains("threads.jsonl");
monitor.Start(null);
monitor.Record("coordinate-readout-latency", "captureToConsumeMs=33 submitToCompleteMs=1");
await monitor.StopAsync().WaitAsync(TimeSpan.FromSeconds(12));
var reports = PerformanceReport.List(root);
Check(reports.Count == 2 && reports[0].OcrAgeMs == 33 && reports[0].Teleports == 0, "manual stop drains the final interval without leaking previous events");
Check(PerformanceReport.Compare(report, reports[0]).Contains("-55") && PerformanceReport.Compare(report, reports[0]).Contains("—"),
    "compare newer against baseline with missing data explicit");
var html = File.ReadAllText(Path.Combine(path, "report.html"));
Check(html.Contains("打开大地图") && html.Contains("标记传送") && html.Contains("时间线"), "report displays timed map and teleport events");
var corrupt = Directory.CreateDirectory(Path.Combine(root, "Run-broken"));
File.WriteAllText(Path.Combine(corrupt.FullName, "summary.json"), "{");
string? warning = null;
Check(PerformanceReport.List(root, message => warning = message).Count == 2 && !string.IsNullOrEmpty(warning),
    "unreadable history is reported without hiding valid captures");
var components = Directory.CreateDirectory(Path.Combine(root, "Components"));
File.WriteAllText(Path.Combine(components.FullName, PerformanceTrace.Tool), "invalid");
await using (var trace = new PerformanceTrace())
{
    trace.Start(root, Environment.ProcessId, null);
    Check(trace.Status.Contains("校验失败"), "unverified optional tool cannot start");
}
var sizes = Directory.CreateDirectory(Path.Combine(root, "storage"));
var perf = sizes.CreateSubdirectory("Performance");
File.WriteAllBytes(Path.Combine(perf.FullName, "sample"), new byte[1024]);
File.WriteAllText(Path.Combine(sizes.FullName, "Logs"), "not a directory");
var measured = PerformanceSampler.MeasureStorage(sizes.FullName);
Check(measured.PerformanceMiB == 1d / 1024 && measured.LogsMiB is null && measured.GuidesMiB == 0,
    "report storage includes existing bytes and distinguishes missing directories from inaccessible data");

var autoRoot = Path.Combine(root, "shutdown");
await using (var shutdown = new PerformanceMonitor(autoRoot, "test", () => new PerformanceTarget(null, true, "unknown", "waiting")))
{
    shutdown.Start(null);
    shutdown.MarkTeleport();
}
Check(PerformanceReport.List(autoRoot).Single().Teleports == 1, "shutdown saves an active session");
Console.WriteLine("All performance monitoring checks passed.");
