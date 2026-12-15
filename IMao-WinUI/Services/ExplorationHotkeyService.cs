using IMao_WinUI.Core.Helpers;
using IMao_WinUI.Models;
using Microsoft.UI.Dispatching;
using System.Runtime.InteropServices;

namespace IMao_WinUI.Services;

/// <summary>
/// 键盘侧的「开始探索 / 停止探索」快捷键（默认 F9，可在设置里改；手柄那一半是 LB+按下RS，
/// 由 GamepadInputService 走同一份 CoreHostService.ToggleExplorationAsync）。
///
/// 前台由界面轮询。轻量后台由 CoreHost 的原生托盘接管，探索停止后仍可重新开启。
/// 用 GetAsyncKeyState 的"当前是否按下"位自己做边沿检测：低位的"自上次调用后按过"是按线程算的，
/// 在被别的线程反复调用的进程里不可靠。
/// </summary>
public sealed class ExplorationHotkeyService : IDisposable
{
    private readonly CoreHostService coreHost;
    private readonly DispatcherQueueTimer timer;
    private bool lastPressed;
    private bool toggling;
    private bool disposed;

    public ExplorationHotkeyService(CoreHostService coreHost)
    {
        this.coreHost = coreHost;
        timer = DispatcherQueue.GetForCurrentThread().CreateTimer();
        timer.Interval = TimeSpan.FromMilliseconds(50);
        timer.Tick += OnTick;
        lastPressed = coreHost.Configuration.ToggleEnabledKey is > 0 and var key && (GetAsyncKeyState(key) & 0x8000) != 0;
        timer.Start();
        coreHost.PropertyChanged += OnCoreHostPropertyChanged;
    }

    private void OnCoreHostPropertyChanged(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        // 配置变化（例如玩家改了快捷键）不需要重启计时器：每次 tick 都重新读当前绑定。
        if (e.PropertyName == nameof(CoreHostService.Configuration)) lastPressed = false;
    }

    private async void OnTick(DispatcherQueueTimer sender, object args)
    {
        if (disposed) return;
        try
        {
            var key = coreHost.Configuration.ToggleEnabledKey;
            // 0 表示玩家在设置里把它禁用了。
            var pressed = key > 0 && (GetAsyncKeyState(key) & 0x8000) != 0;
            var fresh = pressed && !lastPressed;
            lastPressed = pressed;
            if (!fresh || toggling) return;
            toggling = true;
            try
            {
                var result = await coreHost.ToggleExplorationAsync(GameWindow.CheckGameWindowSize());
                if (result == ExplorationToggleResult.WindowSizeRejected)
                    coreHost.ReportUserError(UiText.Get("没有找到游戏窗口（可能已最小化或太小），无法开始探索（与首页按钮同样的要求）。"));
            }
            finally { toggling = false; }
        }
        catch (Exception exception) when (exception is IOException or InvalidOperationException or ArgumentException or OperationCanceledException)
        { coreHost.ReportUserError(UiText.Get("快捷键切换探索失败：") + exception.Message); }
    }

    [DllImport("user32.dll")]
    private static extern short GetAsyncKeyState(int vKey);

    internal bool Busy => toggling;
    internal void PauseInput() => timer.Stop();
    internal void ResumeInput() { if (!disposed) timer.Start(); }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        timer.Stop();
        timer.Tick -= OnTick;
        coreHost.PropertyChanged -= OnCoreHostPropertyChanged;
    }
}
