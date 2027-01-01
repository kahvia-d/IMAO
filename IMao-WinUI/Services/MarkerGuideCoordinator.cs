#nullable enable
using IMao_WinUI.Models;
using System.ComponentModel;

namespace IMao_WinUI.Services;

/// <summary>
/// 攻略、放大图、点位助手与多候选选择窗的薄适配层。
/// 局内所有攻略类浮窗已统一交由 CoreHost 进程内常驻的 C++ NativeGuide 接管，
/// 桌面主程序不再创建任何 WinUI 局内弹窗；本服务仅保留手柄键位格式化同步与依赖注入兼容。
/// </summary>
public sealed class MarkerGuideCoordinator : IDisposable
{
    private readonly CoreHostService core;
    private bool disposed;
    private bool? desiredPlayStation;
    private bool? ackedPlayStation;
    private bool pushing;
    private long retryAfterAt;

    internal Func<string, string> FormatGamepadButtons { get; set; } = text => text;

    // 原生攻略由 CoreHost 独立常驻线程托管，主程序缩入轻量后台无需等待其关闭。
    internal bool NeedsShell => false;

    public MarkerGuideCoordinator(CoreHostService core, MarkerDetailService details)
    {
        this.core = core;
        _ = details;
        core.PropertyChanged += OnCorePropertyChanged;
    }

    private void OnCorePropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (disposed || e.PropertyName != nameof(CoreHostService.IsConnected)) return;
        if (!core.IsConnected) { ackedPlayStation = null; return; }
        if (desiredPlayStation is { } ps)
            _ = SyncPadLayoutAsync(ps);
    }

    internal async Task SyncPadLayoutAsync(bool playStation)
    {
        if (disposed) return;
        desiredPlayStation = playStation;
        if (!core.IsConnected || pushing) return;
        if (ackedPlayStation == playStation) return;
        long now = Environment.TickCount64;
        if (now < retryAfterAt) return;
        pushing = true;
        try
        {
            while (!disposed && core.IsConnected && desiredPlayStation is { } target && ackedPlayStation != target)
            {
                await core.SendGuideCommandAsync("servicePadLayout", new() { ["playStation"] = target }, CancellationToken.None);
                ackedPlayStation = target;
                retryAfterAt = 0;
            }
        }
        catch (Exception ex) when (ex is IOException or InvalidOperationException or OperationCanceledException)
        {
            // 仅在送达成功后才记为已确认，失败后按退避窗口重试。
            retryAfterAt = Environment.TickCount64 + 1500;
            core.ReportGamepadDiagnostic("native-guide-layout-sync", ex.Message);
        }
        finally { pushing = false; }
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        core.PropertyChanged -= OnCorePropertyChanged;
    }
}
