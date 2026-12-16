using IMao_WinUI.Core.Helpers;
#nullable enable
using System.Diagnostics;
using IMao_WinUI.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using static IMao_WinUI.Services.PerformanceReport;

namespace IMao_WinUI.Views.Controls;

public sealed partial class PerformancePanel : UserControl
{
    private readonly DispatcherTimer timer = new() { Interval = TimeSpan.FromSeconds(1) };
    private bool running, stopping;
    private int refresh;
    public event Action? Back;
    private static PerformanceMonitor Monitor => PerformanceMonitor.Current ?? throw new InvalidOperationException(UiText.Get("性能服务尚未启动"));

    public PerformancePanel()
    {
        InitializeComponent();
        timer.Tick += (_, _) => Update();
        Loaded += (_, _) =>
        {
            DesktopPageActivity.Changed += OnActivityChanged;
            if (Visibility == Visibility.Visible) Activate();
        };
        Unloaded += (_, _) =>
        {
            DesktopPageActivity.Changed -= OnActivityChanged;
            timer.Stop();
        };
    }

    internal void Activate()
    {
        if (PerformanceMonitor.Current is null) { ShowError(UiText.Get("性能服务尚未启动")); return; }
        var component = Path.Combine(Monitor.Root, "Components", PerformanceTrace.Tool);
        ToolStatus.Text = File.Exists(component) || File.Exists(Path.Combine(AppContext.BaseDirectory, PerformanceTrace.Tool))
            ? UiText.Get("已找到 PresentMon。开始采集本地游戏时会校验组件。")
            : UiText.Get("尚未找到 PresentMon。可在下方查看添加方法，其他指标仍可采集。");
        OnActivityChanged();
        LoadReports();
    }

    private void OnActivityChanged()
    {
        if (!DesktopPageActivity.Active || Visibility != Visibility.Visible) { timer.Stop(); return; }
        Update();
        if (PerformanceMonitor.Current != null) timer.Start();
    }

    private void Back_Click(object sender, RoutedEventArgs args)
    {
        timer.Stop();
        Back?.Invoke();
    }

    private void Update()
    {
        if (PerformanceMonitor.Current is not { } monitor) { timer.Stop(); return; }
        bool previous = running;
        running = monitor.IsRecording;
        bool finished = previous && !running;
        Duration.IsEnabled = Start.IsEnabled = !running && !stopping;
        Stop.IsEnabled = Marker.IsEnabled = running && !stopping;
        Progress.Visibility = running ? Visibility.Visible : Visibility.Collapsed;
        Progress.IsIndeterminate = running && monitor.Limit is null;
        Mode.Text = running ? UiText.Get("正在采集") : UiText.Get("日常监控");
        if (finished)
        {
            Notice.Text = monitor.Error.Length == 0 ? UiText.Get("采集已结束，报告已保存到本机。") : "";
            LoadReports();
        }
        if (monitor.Error.Length > 0) ShowError(monitor.Error);
        var samples = monitor.Snapshot();
        var point = samples.LastOrDefault();
        if (point is null) return;
        var seconds = running && point.FrameStatus.Length > 0 ? point.Seconds : 0;
        if (running && monitor.Limit is { } limit)
            Progress.Value = Math.Min(100, 100 * seconds / limit.TotalSeconds);
        Elapsed.Text = running ? $"{(int)seconds / 60:D2}:{(int)seconds % 60:D2}" : UiText.Get("每 5 秒更新 · 仅保留最近 120 次");
        Cpu.Text = point.TotalCpu.HasValue ? Value(point.TotalCpu) + "%" : "—";
        Working.Text = Value(point.TotalWorking);
        var e = new PerformanceWindow();
        foreach (var sample in samples.Reverse())
        {
            if (point.At - sample.At > TimeSpan.FromSeconds(4) || sample.Seconds > point.Seconds ||
                (sample.FrameStatus.Length > 0) != running) break;
            e.Merge(sample.Events);
        }
        Fps.Text = Value(e.CaptureFps.Mean);
        GameFps.Text = running ? Value(point.Frames.Fps) : "—";
        Live.Text = UiText.Format($"界面 {Value(point.Ui?.Cpu)}% / {Value(point.Ui?.WorkingMiB)} MiB    核心 {Value(point.Core?.Cpu)}% / {Value(point.Core?.WorkingMiB)} MiB\n") +
            UiText.Format($"私有内存 {Value(point.TotalPrivate)} MiB    近期工作集峰值 {Value(samples.Max(x => x.TotalWorking))} MiB\n") +
            UiText.Format($"坐标延迟 {Value(e.OcrAge.Mean)} ms    跟踪成功率 {Value(e.TrackingPercent)}%    大地图匹配 {Value(e.Map.Mean)} ms");
        if (running && point.Recorder is { } recorder)
            Live.Text += UiText.Format($"\n独立采集器 {Value(recorder.Cpu)}% / {Value(recorder.WorkingMiB)} MiB（已计入合计）");
        if (running) Live.Text += UiText.Format($"\n游戏 CPU {Value(point.Game?.Cpu)}%    游戏 GPU {Value(point.Game?.Gpu)}%    核心 GPU {Value(point.Core?.Gpu)}%");
        Disk.Text = point.Storage is { } d
            ? UiText.Format($"日志 {Value(d.LogsMiB)} MiB    攻略缓存 {Value(d.GuidesMiB)} MiB    诊断录像 {Value(d.DiagnosticsMiB)} MiB    性能目录 {Value(d.PerformanceMiB)} MiB") : UiText.Get("正在等待存储统计");
        Availability.Text = string.Join(" · ", new[] { running ? point.FrameStatus : UiText.Get("游戏帧率仅在性能采集期间统计"), point.Warning }
            .Where(x => x.Length != 0));
    }

    private async void Start_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            Problem.IsOpen = false;
            await Monitor.StartRecordingAsync(Duration.SelectedIndex switch
            {
                0 => TimeSpan.FromMinutes(5), 1 => TimeSpan.FromMinutes(15),
                2 => TimeSpan.FromMinutes(30), _ => null
            });
            Notice.Text = UiText.Get("采集中。可返回游戏，或在传送时手动添加标记。");
            Update();
        }
        catch (Exception ex) { ShowError(ex.Message); }
    }

    private async void Stop_Click(object sender, RoutedEventArgs e)
    {
        stopping = true;
        try
        {
            Notice.Text = UiText.Get("正在生成报告…");
            Update();
            await Monitor.StopRecordingAsync();
        }
        catch (Exception ex) { ShowError(ex.Message); }
        finally { stopping = false; Update(); }
    }

    private async void Marker_Click(object sender, RoutedEventArgs e)
    {
        try { await Monitor.MarkRecordingAsync(); }
        catch (Exception ex) { ShowError(ex.Message); return; }
        Notice.Text = UiText.Format($"已在 {DateTime.Now:HH:mm:ss} 标记传送。");
    }

    private async void LoadReports()
    {
        var request = ++refresh;
        try
        {
            var root = Monitor.Root;
            string? warning = null;
            var reports = await Task.Run(() => List(root, message => warning = message));
            if (request != refresh) return;
            if (warning is not null) ShowError(warning);
            Comparison.Visibility = Visibility.Collapsed;
            CurrentReport.ItemsSource = reports;
            Baseline.ItemsSource = reports;
            CurrentReport.SelectedIndex = reports.Count > 0 ? 0 : -1;
            Baseline.SelectedIndex = reports.Count > 1 ? 1 : -1;
            Details.IsEnabled = reports.Count > 0;
            Compare.IsEnabled = reports.Count > 1;
            Summary.Text = reports.Count == 0 ? UiText.Get("完成一次性能采集后，可在这里查看和对比报告。") : reports[0].Summary;
        }
        catch (Exception ex) { ShowError(UiText.Get("无法读取本机报告，") + ex.Message); }
    }

    private void Report_Changed(object sender, SelectionChangedEventArgs e)
    {
        if (CurrentReport.SelectedItem is not PerformanceReport current) return;
        Summary.Text = current.Summary;
        if (Baseline?.SelectedItem is PerformanceReport baseline)
            Delta.Text = baseline.Id == current.Id ? UiText.Get("请选择另一份基线报告。") : PerformanceReport.Compare(baseline, current);
    }

    private void Compare_Click(object sender, RoutedEventArgs e) =>
        Comparison.Visibility = Comparison.Visibility == Visibility.Visible ? Visibility.Collapsed : Visibility.Visible;
    private void Details_Click(object sender, RoutedEventArgs e)
    {
        if (CurrentReport.SelectedItem is PerformanceReport report) Open(Path.Combine(Monitor.Root, report.Id, "report.html"), false);
    }
    private void OpenFolder_Click(object sender, RoutedEventArgs e) => Open(Monitor.Root, true);
    private void OpenComponents_Click(object sender, RoutedEventArgs e) => Open(Path.Combine(Monitor.Root, "Components"), true);
    private void Open(string path, bool directory)
    {
        try
        {
            if (directory) Directory.CreateDirectory(path);
            Process.Start(new ProcessStartInfo(path) { UseShellExecute = true });
        }
        catch (Exception ex) { ShowError(UiText.Get("无法打开文件或目录，") + ex.Message); }
    }
    private void ShowError(string message) { Problem.Title = message; Problem.IsOpen = true; }
}
