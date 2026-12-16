using IMao_WinUI.Core.Helpers;
#nullable enable
using System;
using System.Globalization;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;

namespace IMao_WinUI.Services;

internal static class PerformanceMemoryReport
{
    private static long? Number(JsonElement row, string key) =>
        row.ValueKind == JsonValueKind.Object && row.TryGetProperty(key, out var value) &&
        value.ValueKind == JsonValueKind.Number && value.TryGetInt64(out var n) ? n : null;
    private static string MiB(long? value) => value is > 0 and < 52429 ? "<0.1" :
        (value / 1048576d)?.ToString("F1", CultureInfo.InvariantCulture) ?? "?";
    private static string Time(JsonElement row) => DateTimeOffset.FromUnixTimeMilliseconds(row.GetProperty("utcMs").GetInt64())
        .ToLocalTime().ToString("HH:mm:ss.fff", CultureInfo.InvariantCulture);
    private static long? Private(JsonElement row) =>
        row.TryGetProperty("pages", out var pages) ? Number(pages, "private") : null;
    private static string ProcessLine(JsonElement row)
    {
        row.TryGetProperty("pages", out var pages);
        return UiText.Format($"工作集 {MiB(Number(row, "working"))}  私有驻留 {MiB(Private(row))}  私有提交 {MiB(Number(row, "commit"))}  ") +
            UiText.Format($"可共享 {MiB(Number(pages, "shareable"))}  映像 {MiB(Number(pages, "image"))}  映射 {MiB(Number(pages, "mapped"))}  ") +
            UiText.Format($"其中描述符驻留 {MiB(Number(pages, "descriptorResident"))}  无法识别文件的映射 {MiB(Number(pages, "unnamedMapped"))}  ") +
            UiText.Format($"私有区域 {MiB(Number(pages, "heapAndStacks"))}  未分类 {MiB(Number(pages, "unknown"))}");
    }

    private static string Heap(JsonElement row)
    {
        if (!row.TryGetProperty("defaultHeap", out var heap)) return UiText.Get("默认堆未提供");
        if (Number(heap, "error") is long code) return UiText.Format($"默认堆读取失败（代码 {code}）");
        var allocated = Number(heap, "allocated");
        var committed = Number(heap, "committed");
        return UiText.Format($"默认堆  已分配 {MiB(allocated)}  已提交 {MiB(committed)}  差额 {MiB(committed - allocated)}");
    }

    private static readonly (string Key, string Name)[] GroupNames =
    [
        ("imao", "IMao"), ("winui", "WinUI"), ("dotnet", ".NET"), ("graphics", UiText.Get("图形组件")),
        ("opencv", "OpenCV"), ("onnx", "ONNX Runtime"), ("descriptor", UiText.Get("地图描述符")),
        ("system", UiText.Get("其他系统组件")), ("other", UiText.Get("其他文件")), ("unresolved", UiText.Get("匿名或无法识别"))
    ];

    private static void WriteGroups(StreamWriter text, string name, JsonElement process)
    {
        if (!process.TryGetProperty("pages", out var pages)) return;
        foreach (var (key, title) in new[] { ("imageGroups", UiText.Get("映像分组")), ("mappedGroups", UiText.Get("映射分组")) })
        {
            if (!pages.TryGetProperty(key, out var groups)) continue;
            var parts = GroupNames.Select(g => (g.Name, Bytes: Number(groups, g.Key)))
                .Where(x => x.Bytes > 0).OrderByDescending(x => x.Bytes)
                .Select(x => $"{x.Name} {MiB(x.Bytes)}");
            text.WriteLine($"    {name}{title}  {string.Join("  ", parts)}");
        }
    }

    private static bool HeapFailed(JsonElement row) =>
        row.TryGetProperty("defaultHeap", out var heap) && Number(heap, "error").HasValue;

    private static string Ocr(JsonElement row)
    {
        if (!row.TryGetProperty("ocr", out var ocr)) return UiText.Get("OCR 未提供");
        string detail = ocr.GetProperty("status").GetString() switch
        {
            "idle" => UiText.Get("未加载"),
            "ready" => UiText.Format($"CPU 内存池在用 {MiB(Number(ocr, "inUse"))}  历史在用峰值 {MiB(Number(ocr, "maxInUse"))}  ") +
                       UiText.Format($"分配器报告总量 {MiB(Number(ocr, "totalAllocated"))}"),
            "unsupported" => UiText.Get("运行库未提供内存池统计"),
            _ => UiText.Get("内存池统计失败")
        };
        if (Number(ocr, "input") is null) return $"OCR {detail}";
        return UiText.Format($"OCR  {detail}  输入张量 {MiB(Number(ocr, "input"))}  预处理图像 {MiB(Number(ocr, "workspace"))}  ") +
            UiText.Format($"距上次读取 {Number(ocr, "ageMs")} ms");
    }

    private static string OwnerName(string name) => name switch
    {
        "wgc-buffer" => UiText.Get("游戏截图缓冲"),
        "capture-delivery" => UiText.Get("截图交付"),
        "overlay-motion" => UiText.Get("画面移动跟踪"),
        "viewport-request" => UiText.Get("大地图识别输入"),
        "viewport-anchor" => UiText.Get("大地图定位参考图"),
        "readout-frame" => UiText.Get("坐标识别输入"),
        "viewport-scale" => UiText.Get("大地图缩放图"),
        "minimap-candidates" => UiText.Get("小地图候选特征"),
        "viewport-candidates" => UiText.Get("大地图候选特征"),
        "minimap-vocabulary" => UiText.Get("小地图特征词典"),
        "viewport-vocabulary" => UiText.Get("大地图特征词典"),
        "resource-load" => UiText.Get("地图资源加载"),
        "floor-descriptors" => UiText.Get("楼层特征"),
        "viewport-surf" => UiText.Get("大地图特征提取"),
        "viewport-matcher" => UiText.Get("大地图特征匹配"),
        "state-detection" => UiText.Get("游戏画面状态判断"),
        "minimap-match" => UiText.Get("小地图定位"),
        "viewport-work" => UiText.Get("大地图其他处理"),
        _ => UiText.Get("其他图像")
    };

    private static void WriteGpu(StreamWriter text, string name, JsonElement row)
    {
        if (!row.TryGetProperty("gpu", out var gpu) || gpu.ValueKind != JsonValueKind.Object) return;
        string error = Number(gpu, "error") is long code && code != 0 ? UiText.Format($"  查询不完整（代码 {code}）") : "";
        text.WriteLine(UiText.Format($"    {name} GPU  本地 {MiB(Number(gpu, "local"))}  非本地 {MiB(Number(gpu, "nonLocal"))}{error}"));
    }

    private static void WriteProfile(StreamWriter text, JsonElement row, string directory)
    {
        if (row.TryGetProperty("profileError", out var error))
        {
            text.WriteLine(UiText.Format($"    警告  核心驻留分解不可用（代码 {error}）"));
            return;
        }
        if (!row.TryGetProperty("profile", out var p)) return;
        WriteGpu(text, UiText.Get("核心"), row);
        var groups = p.GetProperty("private");
        var total = Number(p, "privateResident");
        long sum = groups.EnumerateObject().Sum(item => item.Value.GetInt64());
        if (total != sum || Number(p, "missed") != 0 || Number(p, "overlaps") != 0 || Number(p, "queryErrors") != 0)
            text.WriteLine(UiText.Get("    警告  分组不完整或有重叠，不能认定全部归因。"));
        text.WriteLine(UiText.Format($"    核心私有驻留分解  同批私有区域驻留页 {MiB(total)}  采样耗时 {Number(p, "elapsedUs")} 微秒"));
        string Size(string key) => MiB(Number(groups, key));
        text.WriteLine(UiText.Format($"        图像 {Size("mat")}  C++ 对象 {Size("cpp")}  默认堆其他在用 {Size("heapBusy")}  默认堆空闲 {Size("heapFree")}"));
        text.WriteLine(UiText.Format($"        其他堆首区 {Size("otherHeapRoots")}  已定位 {Number(p, "otherHeapHandlesLocated")} 个非默认堆的首区"));
        text.WriteLine(UiText.Format($"        追踪器固定表 {Size("profiler")}  可执行页 {Size("executable")}  未识别大区 {Size("unclassifiedLarge")}  未识别小区 {Size("unclassifiedSmall")}"));
        text.WriteLine(UiText.Format($"    核心已提交私有区域  共 {Number(p, "privateRegions")} 段  合计 {MiB(Number(p, "privateCommit"))}  最大单段 {MiB(Number(p, "largestRegion"))}"));
        text.WriteLine(UiText.Format($"    未提交的私有预留区域 {MiB(Number(p, "privateReserved"))}  堆扫描耗时 {Number(p, "heapWalkUs")} 微秒"));
        text.WriteLine(UiText.Format($"    进程堆数量 {Number(p, "heapCount")}  扫描期间释放或复用的容量 {MiB(Number(p, "changedBytes"))}"));
        if (p.TryGetProperty("defaultWalk", out var h))
            text.WriteLine(UiText.Format($"    默认堆块统计  在用 {MiB(Number(h, "busy"))}  其中小于 1 KiB {MiB(Number(h, "below1K"))}  空闲 {MiB(Number(h, "free"))}  最大空闲块 {MiB(Number(h, "largestFree"))}"));
        else text.WriteLine(UiText.Format($"    默认堆扫描不完整（代码 {Number(p, "heapWalkError")}），对应字节已归入未识别区域。"));
        if (!p.GetProperty("sites").EnumerateArray().Any() && Number(p, "sampledCount") == 0) return;
        try
        {
            string file = Path.Combine(directory, $"sources-{Number(row, "pid")}.json");
            using var symbols = JsonDocument.Parse(File.ReadAllText(file));
            var root = symbols.RootElement;
            if (Number(root, "error") != 0) { text.WriteLine(UiText.Format($"    警告  符号不可用（代码 {Number(root, "error")}）")); return; }
            var names = root.GetProperty("sites");
            long listed = 0;
            text.WriteLine(UiText.Get("    C++ 分配来源，按本次确认驻留排序"));
            foreach (var site in p.GetProperty("sites").EnumerateArray().Take(12))
            {
                long bytes = site.GetProperty("resident").GetInt64();
                if (bytes == 0) continue;
                listed += bytes;
                var key = site.GetProperty("id").GetRawText();
                string? chain = names.TryGetProperty(key, out var n) ? n.GetString() : null;
                if (chain is null or "unresolved") chain = UiText.Get("来源未解析");
                text.WriteLine(UiText.Format($"        {MiB(bytes)}  {Number(site, "count")} 块  最久 {Number(site, "oldestMs") / 1000.0:F1} 秒  {chain}"));
            }
            text.WriteLine(UiText.Format($"        其他来源 {MiB(Number(groups, "cpp") - listed)}"));
            if (p.TryGetProperty("smallSample", out var samples) && Number(p, "sampledBytes") is long bytesTotal && bytesTotal > 0)
            {
                text.WriteLine(UiText.Format($"    小于 1 KiB 的 C++ 对象，按 1/{Number(p, "sampleEvery")} 概率抽样  存活样本 {Number(p, "sampledCount")} 块"));
                text.WriteLine(UiText.Get("    下列百分比只表示存活样本的字节占比，不参与驻留合计。"));
                foreach (var sample in samples.EnumerateArray().Take(6))
                {
                    string key = sample.GetProperty("id").GetRawText();
                    string? label = names.TryGetProperty(key, out var item) ? item.GetString() : null;
                    if (label is null or "unresolved") label = UiText.Get("来源未解析");
                    double percent = 100.0 * sample.GetProperty("bytes").GetInt64() / bytesTotal;
                    text.WriteLine(UiText.Format($"        {percent:F1}%  {Number(sample, "count")} 块  {label}"));
                }
            }
        }
        catch (Exception e) { text.WriteLine(UiText.Format($"    警告  符号不可用（{e.GetType().Name}）")); }
    }

    private static void WriteNativeBreakdown(StreamWriter text, JsonElement row, bool showOwners, string directory)
    {
        text.WriteLine(UiText.Format($"    核心{Heap(row)}"));
        WriteProfile(text, row, directory);
        text.WriteLine(UiText.Format($"    地图关键点容量 {MiB(Number(row, "mapKeypoints"))}  运行时索引 {MiB(Number(row, "runtimeIndex"))}  ") +
            UiText.Format($"小地图候选缓存 {MiB(Number(row, "featureRows"))}  大地图匹配缓存 {MiB(Number(row, "matcherCache"))}"));
        text.WriteLine(UiText.Format($"    大地图候选搜索树估算 {MiB(Number(row, "ownedIndex"))}  引用的描述符 {MiB(Number(row, "ownedDescriptors"))}"));
        text.WriteLine($"    {Ocr(row)}");
        var residency = Number(row, "residencyError") is long code ? UiText.Format($"驻留查询失败（代码 {code}）") :
            UiText.Format($"确认驻留 {MiB(Number(row, "matResident"))}  采样期间释放、驻留未知 {MiB(Number(row, "matChanged"))}");
        text.WriteLine(UiText.Format($"    OpenCV 矩阵  存活容量 {MiB(Number(row, "matLive"))}  {residency}"));
        if (!showOwners || !row.TryGetProperty("owners", out var owners)) return;
        foreach (var owner in owners.EnumerateObject().OrderByDescending(x => Number(x.Value, "live")))
            if (Number(owner.Value, "live") > 0)
                text.WriteLine(UiText.Format($"        {OwnerName(owner.Name)}  存活 {MiB(Number(owner.Value, "live"))}  确认驻留 {MiB(Number(owner.Value, "resident"))}") +
                    (Number(owner.Value, "privateResident") is long bytes ? UiText.Format($"  同批私有区域驻留 {MiB(bytes)}") : ""));
    }

    // Only keep the winning UI/core pair per interval. The UI measures totals,
    // the native log supplies independently timed allocation details.
    private sealed class PairedPeak(long? process = null, long start = long.MinValue, long end = long.MaxValue)
    {
        public long Total { get; private set; } = -1;
        private JsonElement ui;
        public bool IsSamePair(PairedPeak other) => Total >= 0 && Total == other.Total && pid == other.pid && utc == other.utc;
        private long? pid, utc;
        private string? nearest;
        private long offset;

        public bool Contains(long? id, long? when) =>
            (process == null || id == process) && when >= start && when < end;

        public void ObservePair(JsonElement ui, long? id, long? when, long total)
        {
            if (total <= Total || !Contains(id, when)) return;
            Total = total;
            this.ui = ui.Clone();
            pid = id;
            utc = when;
        }

        public void ObserveCore(long id, long when, string line)
        {
            if (pid != id || utc == null || !Contains(id, when)) return;
            long delta = when - utc.Value;
            if (Math.Abs(delta) > 2500 || (nearest != null && Math.Abs(delta) >= Math.Abs(offset))) return;
            nearest = line;
            offset = delta;
        }

        public void Describe(StreamWriter text, string title, string directory)
        {
            text.WriteLine();
            if (Total < 0) { text.WriteLine(UiText.Format($"{title}  没有双进程同时运行的样本")); return; }
            var core = ui.GetProperty("core");
            text.WriteLine(UiText.Format($"{title}  工作集合计峰值 {MiB(Total)}  {Time(ui)}"));
            text.WriteLine(UiText.Format($"    界面  {ProcessLine(ui)}"));
            text.WriteLine(UiText.Format($"    核心  {ProcessLine(core)}"));
            WriteGroups(text, UiText.Get("界面"), ui);
            WriteGroups(text, UiText.Get("核心"), core);
            text.WriteLine(UiText.Format($"    界面{Heap(ui)}"));
            text.WriteLine(UiText.Format($"    界面托管对象估算 {MiB(Number(ui, "gcEstimate"))}  上次 GC 已提交 {MiB(Number(ui, "gcLastCommitted"))}  ") +
                UiText.Format($"上次 GC 碎片 {MiB(Number(ui, "gcLastFragmented"))}"));
            WriteGpu(text, UiText.Get("界面"), ui);
            if (ui.TryGetProperty("gcGenerations", out var generations) && generations.ValueKind == JsonValueKind.Array)
                text.WriteLine(UiText.Format($"    界面进程堆数量 {Number(ui, "heapCount")}  上次 GC 后各代容量（0、1、2、大对象、固定对象）  ") +
                    string.Join("  ", generations.EnumerateArray().Select(x => MiB(x.GetInt64()))));
            if (nearest == null)
            {
                text.WriteLine(UiText.Get("    无可对齐的核心样本（要求同一进程和时段，时间差不超过 2.5 秒）。"));
                return;
            }
            using var matched = JsonDocument.Parse(nearest);
            var near = matched.RootElement;
            text.WriteLine(UiText.Format($"    附近的核心快照  {Time(near)}  偏差 {offset:+0;-0;0} ms  ") +
                UiText.Format($"核心工作集 {MiB(Number(near, "working"))}  不跨时刻相减"));
            WriteNativeBreakdown(text, near, true, directory);
        }
    }

    private static void ReadSessions(string file, List<PairedPeak> sessions, StreamWriter text)
    {
        long? start = null, pid = null;
        foreach (var line in File.ReadLines(file))
        {
            if (!line.Contains("\"recognition-start\"") && !line.Contains("\"session-stopped\"")) continue;
            using var doc = JsonDocument.Parse(line);
            var row = doc.RootElement;
            var stage = row.GetProperty("stage").GetString();
            if (Number(row, "pid") is not long id || Number(row, "utcMs") is not long time) continue;
            if (stage == "recognition-start")
            {
                if (start.HasValue) text.WriteLine(UiText.Get("警告  上一段探索缺少结束标记，已跳过。"));
                start = time;
                pid = id;
            }
            else if (stage == "session-stopped")
            {
                if (pid == id && start < time) sessions.Add(new PairedPeak(pid, start.Value, time));
                else text.WriteLine(UiText.Get("警告  探索起止标记不匹配，已跳过。"));
                start = null;
            }
        }
        if (start.HasValue) text.WriteLine(UiText.Get("警告  最后一段探索缺少结束标记，已跳过。"));
    }

    public static void Write(string directory, int launches)
    {
        using var text = new StreamWriter(Path.Combine(directory, "report.txt"));
        text.WriteLine(UiText.Get("IMao 内存诊断   单位 MiB   本地时间   ? 表示未取得"));
        text.WriteLine(UiText.Get("工作集含可共享页，两个进程相加可能重复计算。私有驻留按不可共享页估算，私有提交含未驻留部分。"));
        text.WriteLine(UiText.Get("映像、映射、私有区域是对同一批驻留页的另一种分类。各项分次读取，可能有时间差。"));
        text.WriteLine(UiText.Get("托管堆为估算，含诊断本身。OpenCV 统计自有二维矩阵 ≥64 KiB 和受跟踪的小帧，忽略浅拷贝。"));
        text.WriteLine(UiText.Get("累计申请含已释放的内存。匹配缓存可能包含矩阵，映射描述符为逻辑大小，均不能与工作集相加。"));
        text.WriteLine(UiText.Get("映像和映射按文件名及系统目录归组。每组只拆分对应的小计。矩阵驻留仅统计查询时仍有效的缓冲区覆盖的字节。"));
        text.WriteLine(UiText.Get("默认堆仅覆盖当前进程的 Windows 默认堆。提交与分配的差额含空闲块、对齐和管理开销，不能视作泄漏或可回收量。"));
        text.WriteLine(UiText.Get("缓存和索引按容量统计，搜索树由 FLANN 估算。它们与矩阵、默认堆可能重叠。OCR 内存池只覆盖模型的 CPU 分配器。"));
        if (Environment.GetEnvironmentVariable("IMAO_MEMORY_PROFILE") == "1")
        {
            text.WriteLine(UiText.Get("深度诊断按同一次核心工作集查询分组，优先归入图像、核心普通 new 分配（至少 1 KiB），再统计其他堆块。"));
            text.WriteLine(UiText.Get("未识别区域按单段是否达到 1 MiB 区分。其他库的堆只标记可定位的首区，堆空闲块不等于可回收量。GPU 用量独立统计，不能加到工作集。"));
        }
        var files = Directory.GetFiles(directory, "core-*.jsonl").OrderBy(File.GetCreationTimeUtc).ToArray();
        if (files.Length != launches) text.WriteLine(UiText.Format($"警告  核心启动 {launches} 次，收到 {files.Length} 份记录。"));
        var sessions = new List<PairedPeak>();
        foreach (var file in files)
        {
            try { ReadSessions(file, sessions, text); }
            catch (Exception error) { text.WriteLine(UiText.Get("警告  探索时段读取失败 ") + error.GetType().Name); }
        }
        var overall = new PairedPeak();
        long privatePeak = -1, commitPeak = -1;
        int incomplete = 0;
        string lastStage = "";
        foreach (var line in File.ReadLines(Path.Combine(directory, "ui.jsonl")))
        {
            using var doc = JsonDocument.Parse(line);
            var ui = doc.RootElement;
            var core = ui.GetProperty("core");
            bool both = core.ValueKind == JsonValueKind.Object && Number(core, "working").HasValue;
            var stage = ui.GetProperty("stage").GetString()!;
            lastStage = stage;
            bool Missing(JsonElement row) => Private(row) == null || Number(row.GetProperty("pages"), "queryError") > 0;
            if (Missing(ui) || HeapFailed(ui) || (both && Missing(core)) || Number(ui, "errors") > 0 || Number(ui, "dropped") > 0) incomplete++;
            string Sample() => UiText.Format($"{Time(ui)}  {stage}  界面  {ProcessLine(ui)}  托管堆 {MiB(Number(ui, "gcEstimate"))}") +
                (both ? UiText.Format($"{Environment.NewLine}                         核心  {ProcessLine(core)}") : "");
            if (stage != "sample") text.WriteLine(Sample());
            if (!both) continue;
            var total = Number(ui, "working") + Number(core, "working");
            if (total.HasValue)
            {
                var id = Number(core, "pid");
                var when = Number(ui, "utcMs");
                overall.ObservePair(ui, id, when, total.Value);
                foreach (var session in sessions) session.ObservePair(ui, id, when, total.Value);
            }
            if (Private(ui) + Private(core) is long p) privatePeak = Math.Max(privatePeak, p);
            if (Number(ui, "commit") + Number(core, "commit") is long c) commitPeak = Math.Max(commitPeak, c);
        }
        if (lastStage != "ui-exit" || incomplete > 0) text.WriteLine(UiText.Format($"警告  界面记录不完整，含异常或丢样的记录数 {incomplete}，末阶段 {lastStage}"));
        if (overall.Total >= 0)
            text.WriteLine(UiText.Format($"双进程逐次合计的各自采样峰值   工作集 {MiB(overall.Total)}  私有驻留 {MiB(privatePeak >= 0 ? privatePeak : null)}  私有提交 {MiB(commitPeak >= 0 ? commitPeak : null)}"));
        else text.WriteLine(UiText.Get("没有取得双进程同时运行的样本。"));
        // If a session contains the overall peak, use its bounded match as well.
        var highest = sessions.FirstOrDefault(x => x.IsSamePair(overall)) ?? overall;
        var peaks = new List<PairedPeak>(sessions);
        if (highest == overall) peaks.Add(overall);
        foreach (var file in files)
        {
            try { WriteCore(text, file, peaks); }
            catch (Exception error) { text.WriteLine(UiText.Get("警告  核心记录读取失败 ") + error.GetType().Name); }
        }
        if (highest.Total >= 0) highest.Describe(text, UiText.Get("工作集合计最高时"), directory);
        if (sessions.Count > 0) text.WriteLine(UiText.Get("\n探索按每次启动识别到停止识别划分，包含大地图。"));
        for (int i = 0; i < sessions.Count; ++i)
        {
            var session = sessions[i];
            if (session == highest)
                text.WriteLine(UiText.Format($"第 {i + 1} 段探索  工作集合计峰值 {MiB(session.Total)}  与全程最高时相同，明细见上。"));
            else session.Describe(text, UiText.Format($"第 {i + 1} 段探索"), directory);
        }
    }

    private static void WriteCore(StreamWriter text, string file, List<PairedPeak> peaks)
    {
        text.WriteLine();
        text.WriteLine(UiText.Format($"识别核心  {Path.GetFileNameWithoutExtension(file)}"));
        long maxWorking = -1, processPeak = -1;
        string? peak = null;
        string? last = null;
        int incomplete = 0;
        foreach (var line in File.ReadLines(file))
        {
            using var doc = JsonDocument.Parse(line);
            var row = doc.RootElement;
            var stage = row.GetProperty("stage").GetString();
            last = stage;
            if (Number(row, "pid") is long pid && Number(row, "working").HasValue && Number(row, "utcMs") is long when)
                foreach (var paired in peaks) paired.ObserveCore(pid, when, line);
            if (row.TryGetProperty("profileError", out _) ||
                (row.TryGetProperty("profile", out var detail) &&
                    (Number(detail, "missed") != 0 || Number(detail, "overlaps") != 0 || Number(detail, "queryErrors") != 0)) ||
                HeapFailed(row) || row.TryGetProperty("residencyError", out _) ||
                (row.TryGetProperty("ocr", out var ocr) && ocr.GetProperty("status").GetString() == "error") ||
                Number(row, "dropped") > 0 || Number(row, "trackingFailures") != 0 || Number(row, "mappingErrors") != 0 ||
                Number(row, "working") == null || Number(row, "omittedDetails") > 0) incomplete++;
            if (Number(row, "peakWorking") is long highest) processPeak = Math.Max(processPeak, highest);
            if (Number(row, "working") is long working && working > maxWorking)
            {
                maxWorking = working;
                peak = line;
            }
            if (stage == "sample") continue;
            text.WriteLine(UiText.Format($"{Time(row)}  {stage}  工作集 {MiB(Number(row, "working"))}  私有提交 {MiB(Number(row, "commit"))}  ") +
                UiText.Format($"矩阵 {MiB(Number(row, "matLive"))}  矩阵历史峰值 {MiB(Number(row, "matPeak"))}  ") +
                UiText.Format($"匹配缓存 {MiB(Number(row, "matcherCache"))}  映射描述符 {MiB(Number(row, "mappedDescriptors"))}"));
            if (stage is "recognition-start" or "matcher-trim" or "ocr-ready" or "ocr-first" or "ocr-released" or "resources-ready" or "session-stopped" or "core-exit")
                WriteNativeBreakdown(text, row, false, Path.GetDirectoryName(file)!);
            if (!row.TryGetProperty("owners", out var owners)) continue;
            foreach (var item in owners.EnumerateObject())
            {
                var a = item.Value;
                if (stage != "core-exit" && Number(a, "live") == 0) continue;
                var atPeak = stage == "core-exit" ? UiText.Format($"  全部矩阵同时达峰时 {MiB(Number(a, "atMatPeak"))}") : "";
                text.WriteLine(UiText.Format($"    {item.Name}  留存 {MiB(Number(a, "live"))}  峰值 {MiB(Number(a, "peak"))}  ") +
                    UiText.Format($"累计申请 {MiB(Number(a, "allocated"))} ({Number(a, "created")} 次)  释放 {MiB(Number(a, "freed"))} ({Number(a, "released")} 次){atPeak}"));
            }
        }
        if (peak != null)
        {
            using var doc = JsonDocument.Parse(peak);
            var row = doc.RootElement;
            text.WriteLine(UiText.Format($"系统记录的核心工作集历史峰值 {MiB(processPeak)}  采样最高 {MiB(maxWorking)}  {Time(row)}  阶段 {row.GetProperty("stage").GetString()}"));
            WriteNativeBreakdown(text, row, true, Path.GetDirectoryName(file)!);
        }
        if (last != "core-exit" || incomplete > 0) text.WriteLine(UiText.Format($"警告  核心记录不完整，含异常或丢样的记录数 {incomplete}，末阶段 {last}"));
    }
}
