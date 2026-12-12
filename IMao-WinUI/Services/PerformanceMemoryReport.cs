#nullable enable
using System;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.Json;

namespace IMao_WinUI.Services;

internal static class PerformanceMemoryReport
{
    private static long? Number(JsonElement row, string key) =>
        row.ValueKind == JsonValueKind.Object && row.TryGetProperty(key, out var value) &&
        value.ValueKind == JsonValueKind.Number && value.TryGetInt64(out var n) ? n : null;
    private static string MiB(long? value) => (value / 1048576d)?.ToString("F1", CultureInfo.InvariantCulture) ?? "?";
    private static string Time(JsonElement row) => DateTimeOffset.FromUnixTimeMilliseconds(row.GetProperty("utcMs").GetInt64())
        .ToLocalTime().ToString("HH:mm:ss.fff", CultureInfo.InvariantCulture);
    private static long? Private(JsonElement row) =>
        row.TryGetProperty("pages", out var pages) ? Number(pages, "private") : null;
    private static string ProcessLine(JsonElement row)
    {
        row.TryGetProperty("pages", out var pages);
        return $"工作集 {MiB(Number(row, "working"))}  私有驻留 {MiB(Private(row))}  私有提交 {MiB(Number(row, "commit"))}  " +
            $"可共享 {MiB(Number(pages, "shareable"))}  映像 {MiB(Number(pages, "image"))}  映射 {MiB(Number(pages, "mapped"))}  " +
            $"其中描述符驻留 {MiB(Number(pages, "descriptorResident"))}  无法识别文件的映射 {MiB(Number(pages, "unnamedMapped"))}  " +
            $"私有区域 {MiB(Number(pages, "heapAndStacks"))}  未分类 {MiB(Number(pages, "unknown"))}";
    }

    public static void Write(string directory, int launches)
    {
        using var text = new StreamWriter(Path.Combine(directory, "report.txt"));
        text.WriteLine("IMao 内存诊断   单位 MiB   本地时间   ? 表示未取得");
        text.WriteLine("工作集含可共享页，两个进程相加可能重复计算。私有驻留按不可共享页估算，私有提交含未驻留部分。");
        text.WriteLine("映像、映射、私有区域是对同一批驻留页的另一种分类。各项分次读取，可能有时间差。");
        text.WriteLine("托管堆为估算，含诊断本身。OpenCV 统计自有二维矩阵 ≥64 KiB 和受跟踪的小帧，忽略浅拷贝。");
        text.WriteLine("累计申请含已释放的内存。匹配缓存可能包含矩阵，映射描述符为逻辑大小，均不能与工作集相加。");
        long peak = -1, privatePeak = -1, commitPeak = -1;
        int incomplete = 0;
        string peakSample = "";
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
            if (Missing(ui) || (both && Missing(core)) || Number(ui, "errors") > 0 || Number(ui, "dropped") > 0) incomplete++;
            string Sample() => $"{Time(ui)}  {stage}  界面  {ProcessLine(ui)}  托管堆 {MiB(Number(ui, "gcEstimate"))}" +
                (both ? $"{Environment.NewLine}                         核心  {ProcessLine(core)}" : "");
            if (stage != "sample") text.WriteLine(Sample());
            if (!both) continue;
            var total = Number(ui, "working") + Number(core, "working");
            if (total > peak) { peak = total.Value; peakSample = Sample(); }
            if (Private(ui) + Private(core) is long p) privatePeak = Math.Max(privatePeak, p);
            if (Number(ui, "commit") + Number(core, "commit") is long c) commitPeak = Math.Max(commitPeak, c);
        }
        if (lastStage != "ui-exit" || incomplete > 0) text.WriteLine($"警告  界面记录不完整，含异常或丢样的记录数 {incomplete}，末阶段 {lastStage}");
        if (peak >= 0)
        {
            text.WriteLine();
            text.WriteLine($"双进程逐次合计的各自采样峰值   工作集 {MiB(peak)}  私有驻留 {MiB(privatePeak >= 0 ? privatePeak : null)}  私有提交 {MiB(commitPeak >= 0 ? commitPeak : null)}");
            text.WriteLine("工作集合计最高时");
            text.WriteLine(peakSample);
        }
        else text.WriteLine("没有取得双进程同时运行的样本。");
        var files = Directory.GetFiles(directory, "core-*.jsonl");
        if (files.Length != launches) text.WriteLine($"警告  核心启动 {launches} 次，收到 {files.Length} 份记录。");
        foreach (var file in files.OrderBy(File.GetCreationTimeUtc))
        {
            try { WriteCore(text, file); }
            catch (Exception error) { text.WriteLine("警告  核心记录读取失败 " + error.GetType().Name); }
        }
    }

    private static void WriteCore(StreamWriter text, string file)
    {
        text.WriteLine();
        text.WriteLine($"识别核心  {Path.GetFileNameWithoutExtension(file)}");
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
            if (Number(row, "dropped") > 0 || Number(row, "trackingFailures") != 0 || Number(row, "mappingErrors") != 0 ||
                Number(row, "working") == null || Number(row, "omittedDetails") > 0) incomplete++;
            if (Number(row, "peakWorking") is long highest) processPeak = Math.Max(processPeak, highest);
            if (Number(row, "working") is long working && working > maxWorking)
            {
                maxWorking = working;
                peak = line;
            }
            if (stage == "sample") continue;
            text.WriteLine($"{Time(row)}  {stage}  工作集 {MiB(Number(row, "working"))}  私有提交 {MiB(Number(row, "commit"))}  " +
                $"矩阵 {MiB(Number(row, "matLive"))}  矩阵历史峰值 {MiB(Number(row, "matPeak"))}  " +
                $"匹配缓存 {MiB(Number(row, "matcherCache"))}  映射描述符 {MiB(Number(row, "mappedDescriptors"))}");
            if (!row.TryGetProperty("owners", out var owners)) continue;
            foreach (var item in owners.EnumerateObject())
            {
                var a = item.Value;
                if (stage != "core-exit" && Number(a, "live") == 0) continue;
                var atPeak = stage == "core-exit" ? $"  全部矩阵同时达峰时 {MiB(Number(a, "atMatPeak"))}" : "";
                text.WriteLine($"    {item.Name}  留存 {MiB(Number(a, "live"))}  峰值 {MiB(Number(a, "peak"))}  " +
                    $"累计申请 {MiB(Number(a, "allocated"))} ({Number(a, "created")} 次)  释放 {MiB(Number(a, "freed"))} ({Number(a, "released")} 次){atPeak}");
            }
        }
        if (peak != null)
        {
            using var doc = JsonDocument.Parse(peak);
            var row = doc.RootElement;
            text.WriteLine($"系统记录的核心工作集历史峰值 {MiB(processPeak)}  采样最高 {MiB(maxWorking)}  {Time(row)}  阶段 {row.GetProperty("stage").GetString()}");
            if (row.TryGetProperty("owners", out var owners))
                foreach (var owner in owners.EnumerateObject().OrderByDescending(x => Number(x.Value, "live")))
                    if (Number(owner.Value, "live") > 0) text.WriteLine($"    {owner.Name}  当时留存 {MiB(Number(owner.Value, "live"))}");
        }
        if (last != "core-exit" || incomplete > 0) text.WriteLine($"警告  核心记录不完整，含异常或丢样的记录数 {incomplete}，末阶段 {last}");
    }
}
