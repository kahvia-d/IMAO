using IMao_WinUI.Core.Helpers;
#nullable enable
using System.Globalization;
using System.Net;
using System.Text;
using System.Text.Json;

namespace IMao_WinUI.Services;

internal sealed record PerformanceReport
{
    public string Id { get; init; } = "";
    public string Version { get; init; } = "";
    public DateTimeOffset Started { get; init; }
    public double Seconds { get; init; }
    public string Resolution { get; init; } = "";
    public long Samples { get; init; }
    public long QpcFrequency { get; init; }
    public int LogicalProcessors { get; init; }
    public long UntimedIntervals { get; init; }
    public double? Cpu { get; init; }
    public double? ServicesCpu { get; init; }
    public double? ServicesWorking { get; init; }
    public double? RecorderCpu { get; init; }
    public double? RecorderWorking { get; init; }
    public double? UiCpu { get; init; }
    public double? CoreCpu { get; init; }
    public double? UiGpu { get; init; }
    public double? CoreGpu { get; init; }
    public double? Working { get; init; }
    public double? PeakWorking { get; init; }
    public double? Private { get; init; }
    public double? GameCpu { get; init; }
    public double? GameGpu { get; init; }
    public double? GameFps { get; init; }
    public double? LowFps { get; init; }
    public long Frames { get; init; }
    public double DisplaySeconds { get; init; }
    public long Stutters { get; init; }
    public long SearchStutters { get; init; }
    public double? CaptureFps { get; init; }
    public double? ReadbackMs { get; init; }
    public double? CaptureMs { get; init; }
    public double? OcrAgeMs { get; init; }
    public double? OcrWorkMs { get; init; }
    public double? MapMs { get; init; }
    public double? FirstMapMs { get; init; }
    public double? TrackingMs { get; init; }
    public double? TrackingPercent { get; init; }
    public long TrackCount { get; init; }
    public long StaleOcrCount { get; init; }
    public double? StaleOcrPeakMs { get; init; }
    public long OcrCount { get; init; }
    public long MapCount { get; init; }
    public int Lost { get; init; }
    public int Reacquired { get; init; }
    public int Teleports { get; init; }
    public int Errors { get; init; }
    public string FrameStatus { get; init; } = "";
    public string Warning { get; init; } = "";
    public DiskUsage? Storage { get; init; }

    public override string ToString() => UiText.Format($"{Started:yyyy-MM-dd HH:mm:ss}  ·  {Version}  ·  {Seconds:F0} 秒");

    public static List<PerformanceReport> List(string root, Action<string>? warn = null)
    {
        var result = new List<PerformanceReport>();
        IEnumerable<DirectoryInfo> directories;
        try { directories = new DirectoryInfo(root).EnumerateDirectories("Run-*").OrderByDescending(d => d.Name).Take(100).ToArray(); }
        catch (DirectoryNotFoundException) { return result; }
        foreach (var dir in directories)
        {
            try
            {
                if ((dir.Attributes & FileAttributes.ReparsePoint) != 0) throw new InvalidDataException();
                var file = new FileInfo(Path.Combine(dir.FullName, "summary.json"));
                if (!file.Exists) continue; // Active session or interrupted export.
                if (file.Length > 131072 || (file.Attributes & FileAttributes.ReparsePoint) != 0)
                    throw new InvalidDataException();
                var report = JsonSerializer.Deserialize<PerformanceReport>(File.ReadAllText(file.FullName));
                if (report is null || report.Id != dir.Name || report.Resolution is null) throw new InvalidDataException();
                result.Add(report);
            }
            catch (Exception e) when (warn is not null && e is IOException or UnauthorizedAccessException or JsonException or InvalidDataException)
            {
                warn(UiText.Format($"已跳过无法读取的报告 {dir.Name}（{e.GetType().Name}）"));
            }
        }
        return result.OrderByDescending(r => r.Started).ToList();
    }

    private static readonly (string Label, Func<PerformanceReport, double?> Read)[] Metrics =
    [
        (UiText.Get("游戏平均 FPS"), r => r.GameFps), (UiText.Get("游戏 1% Low"), r => r.LowFps),
        (UiText.Get("超过 50 ms 的帧 / 分钟"), r => r.DisplaySeconds > 0 ? 60 * r.Stutters / r.DisplaySeconds : null),
        (UiText.Get("游戏 CPU %"), r => r.GameCpu), (UiText.Get("游戏 GPU %"), r => r.GameGpu),
        ("IMao CPU %", r => r.Cpu), (UiText.Get("界面 CPU %"), r => r.UiCpu), (UiText.Get("核心 CPU %"), r => r.CoreCpu),
        (UiText.Get("后台服务运行时 CPU %"), r => r.ServicesCpu), (UiText.Get("后台服务工作集 MiB"), r => r.ServicesWorking),
        (UiText.Get("采集器 CPU %"), r => r.RecorderCpu), (UiText.Get("采集器工作集 MiB"), r => r.RecorderWorking),
        (UiText.Get("界面 GPU %"), r => r.UiGpu), (UiText.Get("核心 GPU %"), r => r.CoreGpu),
        (UiText.Get("平均工作集 MiB"), r => r.Working), (UiText.Get("工作集峰值 MiB"), r => r.PeakWorking),
        (UiText.Get("平均私有内存 MiB"), r => r.Private), (UiText.Get("采集 FPS"), r => r.CaptureFps),
        (UiText.Get("采集耗时 ms"), r => r.CaptureMs), (UiText.Get("GPU 回读 ms"), r => r.ReadbackMs),
        (UiText.Get("有效坐标读数送达 ms"), r => r.OcrAgeMs), (UiText.Get("OCR 全部提交到完成 ms"), r => r.OcrWorkMs),
        (UiText.Get("小地图跟踪 ms"), r => r.TrackingMs), (UiText.Get("小地图跟踪成功率 %"), r => r.TrackingPercent),
        (UiText.Get("大地图匹配 ms"), r => r.MapMs), (UiText.Get("开图到首次定位 ms"), r => r.FirstMapMs)
    ];

    public static string Value(double? n) => n?.ToString("0.##", CultureInfo.InvariantCulture) ?? "—";

    public static string Compare(PerformanceReport baseline, PerformanceReport current)
    {
        var text = new StringBuilder(UiText.Get("基线 → 对照    括号内为对照减基线\n"));
        if (baseline.Resolution != current.Resolution || baseline.Resolution.Length == 0)
            text.AppendLine(UiText.Get("分辨率不同或未知，结果仅供参考。"));
        foreach (var (label, read) in Metrics)
        {
            var a = read(baseline);
            var b = read(current);
            var delta = (b - a)?.ToString("+0.##;-0.##;0", CultureInfo.InvariantCulture) ?? "—";
            text.AppendLine($"{label}    {Value(a)}  →  {Value(b)}    ({delta})");
        }
        return text.ToString();
    }

    public string Summary => UiText.Format($"{Version}   ·   {Seconds:F1} 秒   ·   {(Resolution.Length == 0 ? UiText.Get("分辨率未知") : Resolution)}\n") +
        UiText.Format($"游戏 {Value(GameFps)} FPS    1% Low {Value(LowFps)}    显示样本 {Frames} 帧    {FrameStatus}\n") +
        UiText.Format($"IMao CPU {Value(Cpu)}%    工作集 {Value(Working)} MiB    峰值 {Value(PeakWorking)} MiB\n") +
        UiText.Format($"坐标延迟 {Value(OcrAgeMs)} ms    跟踪成功率 {Value(TrackingPercent)}%    大地图匹配 {Value(MapMs)} ms");

    public static string EventLine(PerformancePoint point)
    {
        var e = point.Events;
        if (e.MapOpened == 0 && e.MapClosed == 0 && e.FirstMap.Count == 0 && e.Lost == 0 &&
            e.Reacquired == 0 && e.Teleports == 0 && point.Frames.Stutters == 0 && e.Errors == 0 &&
            point.BusiestCoreThread?.OneCorePercent is not >= 80) return "";
        var items = new List<string>();
        if (e.MapOpened > 0) items.Add(UiText.Get("打开大地图"));
        if (e.FirstMap.Count > 0) items.Add(UiText.Format($"首次定位 {Value(e.FirstMap.Mean)} ms"));
        if (e.MapClosed > 0) items.Add(UiText.Get("关闭大地图"));
        if (e.Teleports > 0) items.Add(UiText.Format($"手动标记传送 ×{e.Teleports}"));
        if (e.Lost > 0) items.Add(UiText.Format($"触发定位恢复 ×{e.Lost}"));
        if (e.Reacquired > 0) items.Add(UiText.Format($"重新定位请求 ×{e.Reacquired}"));
        if (e.Errors > 0) items.Add(UiText.Format($"核心错误 ×{e.Errors}"));
        if (point.BusiestCoreThread is { OneCorePercent: >= 80 } hot)
            items.Add(UiText.Format($"识别核心 {hot.Role}（线程 {hot.Tid}）占单核 {Value(hot.OneCorePercent)}%"));
        if (point.Frames.Stutters > 0)
        {
            items.Add(UiText.Format($"超过 50 ms ×{point.Frames.Stutters}"));
            if (e.GlobalSearches > 0) items.Add(UiText.Format($"全局匹配 ×{e.GlobalSearches}"));
            if (e.OcrAge.Count > 0) items.Add(UiText.Format($"坐标延迟 {Value(e.OcrAge.Mean)} ms"));
            if (e.Tracking.Count > 0) items.Add(UiText.Format($"小地图跟踪 {Value(e.Tracking.Mean)} ms"));
        }
        return UiText.Format($"+{point.Seconds:F1} 秒　") + string.Join(" · ", items);
    }

    public void Save(string directory, IReadOnlyList<PerformancePoint> chart, IReadOnlyList<string> events)
    {
        static string Escape(string text) => WebUtility.HtmlEncode(text);
        var title = UiText.IsEnglish ? "IMao performance report" : "IMao 性能报告";
        var html = new StringBuilder($$"""
            <!doctype html><html lang="{{(UiText.IsEnglish ? "en-US" : "zh-CN")}}"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
            <title>{{title}}</title><style>
            body{max-width:950px;margin:40px auto;padding:0 20px;background:#101923;color:#eaf3fa;font:15px/1.7 'Microsoft YaHei UI',sans-serif}
            h1,h2{margin:24px 0 6px}h2{font-size:18px}p{color:#bcd0df}strong{color:#75e5c3}
            table{width:100%;border-collapse:collapse}td{border-bottom:1px solid #344652;padding:5px 0}td+td{text-align:right;font-variant-numeric:tabular-nums}
            svg{background:#192937;border-radius:8px;width:100%;height:110px}small{color:#a5baca}
            </style><h1>{{title}}</h1>
            """);
        html.Append(UiText.Format($"<small>{Started:yyyy-MM-dd HH:mm:ss zzz} · {Samples} 个采样窗口</small><p>{Escape(Summary).Replace("\n", "<br>")}</p>"));
        if (Warning.Length > 0) html.Append($"<p>{Escape(Warning)}</p>");
        if (Frames > 0) html.Append(UiText.Format($"<p>有效显示时长 {DisplaySeconds:F1} 秒。超过 50 ms 的帧有 <strong>{Stutters}</strong> 个，其中 {SearchStutters} 个所在的采样窗口也收到了全局地图匹配结果。时间重合不能证明因果关系。</p>"));
        void Plot(string name, Func<PerformancePoint, double?> read)
        {
            var peak = chart.Max(read);
            if (!peak.HasValue) return;
            html.Append(UiText.Format($"<h2>{name}</h2><small>0 至 {Value(peak)} · 从开始到 {Seconds:F1} 秒 · 缺测处留空</small>"));
            html.Append("<svg viewBox='0 0 900 110' preserveAspectRatio='none'><path stroke='#75e5c3' stroke-width='2' fill='none' d='");
            bool gap = true;
            foreach (var point in chart)
            {
                if (read(point) is not double n) { gap = true; continue; }
                var x = Math.Round(point.Seconds * 900 / Math.Max(Seconds, .001));
                var y = Math.Round(104 - n * 98 / Math.Max(peak.Value, .001));
                html.Append(FormattableString.Invariant($"{(gap ? "M" : "L")}{x} {y}h0.5 "));
                gap = false;
            }
            html.Append("'/></svg>");
        }
        Plot(UiText.Get("识别核心最忙线程 · 单个逻辑核占用率 %"), x => x.BusiestCoreThread?.OneCorePercent);
        if (QpcFrequency > 0)
        {
            html.Append(UiText.Format($"<p>本次采集按 {LogicalProcessors} 个逻辑核计算进程占用率。threads.jsonl 记录识别核心每秒各线程用时，单线程 100% 表示占满一个逻辑核。新线程首次采样只记基线，采样之间已退出的线程可能漏计。</p>"));
            html.Append(UiText.Format($"<p>frames.csv 记录游戏显示间隔，Included=1 表示计入帧率。DisplayQpc 由提交时刻加显示延迟得到，可与线程窗口的 StartQpc、EndQpc 对齐，每秒 {QpcFrequency} 个计数。前台状态按收到数据的窗口判断。</p>"));
        }
        Plot(UiText.Get("游戏显示帧率 · FPS"), x => x.Frames.Fps);
        Plot(UiText.Get("游戏平均显示帧间隔 · ms"), x => x.Frames.Count == 0 ? null : x.Frames.Milliseconds / x.Frames.Count);
        if (Working.HasValue) Plot(UiText.Get("IMao 工作集 · MiB"), x => x.TotalWorking);
        else Plot(UiText.Get("界面工作集 · MiB"), x => x.Ui?.WorkingMiB);
        if (Cpu.HasValue) Plot("IMao CPU · %", x => x.TotalCpu);
        else Plot(UiText.Get("界面 CPU · %"), x => x.Ui?.Cpu);
        if (events.Count > 0)
        {
            html.Append(UiText.Get("<h2>事件时间线</h2><small>时间为收到事件的采样窗口结束时间，最多显示前 200 个窗口。完整数据见 timeline.jsonl。</small><p>"));
            foreach (var item in events) html.Append(Escape(item)).Append("<br>");
            html.Append("</p>");
        }
        html.Append(UiText.Get("<h2>指标明细</h2><table>"));
        foreach (var (label, read) in Metrics) html.Append($"<tr><td>{label}</td><td>{Value(read(this))}</td></tr>");
        html.Append(UiText.Format($"</table><p>小地图跟踪 {TrackCount} 次，连续失配触发恢复 {Lost} 次，重新定位请求 {Reacquired} 次。OCR 有效送达 {OcrCount} 次，过期 {StaleOcrCount} 次（最长 {Value(StaleOcrPeakMs)} ms）。大地图匹配 {MapCount} 次。手动标记传送 {Teleports} 次，核心错误 {Errors} 条。</p>"));
        html.Append(UiText.Format($"<p>日志 {Value(Storage?.LogsMiB)} MiB · 攻略缓存 {Value(Storage?.GuidesMiB)} MiB · 诊断录像 {Value(Storage?.DiagnosticsMiB)} MiB · 性能目录 {Value(Storage?.PerformanceMiB)} MiB</p>"));
        html.Append(UiText.Get("<small>横线表示没有可用样本。CPU 按逻辑处理器归一化，GPU 取各进程最忙引擎。IMao 合计包含核心、界面、后台服务和独立采集器。后台服务单项取其运行期间的样本。轻量后台的界面读数为零，工作集可能包含共享内存。帧率来自前台采样窗口中显示帧最多的交换链，1% Low 按最慢 1% 显示间隔的均值换算，精度约 0.1 ms。耗时为有效样本均值，开图耗时从收到开图事件算起。逐窗口明细见 timeline.jsonl。</small></html>"));
        File.WriteAllText(Path.Combine(directory, "report.html"), html.ToString());
        // The summary is the last file published. History cannot pick up a half-written report.
        var temp = Path.Combine(directory, "summary.tmp");
        File.WriteAllText(temp, JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
        File.Move(temp, Path.Combine(directory, "summary.json"));
    }
}
