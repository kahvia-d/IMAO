using IMao_WinUI.Helpers;
using IMao_WinUI.Services;
using System.Diagnostics;
using System.Runtime.InteropServices;

// Explicit desktop-only integration run. Does not start exploration or send a
// key to the desktop. The same process must survive disposing its managed owner.
internal static class BackgroundSessionTests
{
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern nint FindWindow(string name, string title);
    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(nint hwnd, out int processId);
    [DllImport("user32.dll")]
    private static extern bool PostMessage(nint window, uint message, nuint w, nint l);

    internal static async Task RunAsync(string directory, Action<bool, string> check)
    {
        var root = Path.TrimEndingDirectorySeparator(Path.GetFullPath(directory));
        if (!OperatingSystem.IsWindows() || !File.Exists(Path.Combine(root, "maptest-build-receipt.json")))
            throw new InvalidOperationException("Use an isolated no-baseline desktop test tree.");
        nint Tray() => FindWindow("IMao.CoreHost.Background", root);
        if (Tray() != 0) throw new InvalidOperationException("The test tree already has a background session.");
        string local = Path.Combine(Path.GetTempPath(), "IMao-tray-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(local);
        Environment.SetEnvironmentVariable("LOCALAPPDATA", local);
        var preferences = new RuntimeConfigurationStore(Path.Combine(local, "preferences.json"));
        preferences.Update(value => value with { ToggleEnabledKey = 0 });
        var filters = new LocalItemFilter(Path.Combine(local, "filters.json"), Path.Combine(local, "legacy.json"));
        await using var core = new CoreHostService(root, preferences, filters);
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(40));
        await core.EnsureStartedAsync(timeout.Token);
        check(core.IsConnected && core.PerformancePid.HasValue, "test core connected");
        using var process = Process.GetProcessById(core.PerformancePid!.Value);
        while (!core.Status.ResourcesReady) await Task.Delay(100, timeout.Token);
        try
        {
            check(!await core.EnterBackgroundAsync(new { gamepad = false, sync = (object?)null }) &&
                  core.IsConnected && !process.HasExited && Tray() == 0,
                "an invalid companion request cannot detach the UI or leave a native tray");
            check(await core.EnterBackgroundAsync(), "native tray confirmed handoff before disconnect");
            await core.DisposeAsync();
            await Task.Delay(750, timeout.Token);
            var hwnd = Tray();
            GetWindowThreadProcessId(hwnd, out int owner);
            check(!process.HasExited && !core.IsConnected && hwnd != 0 && owner == process.Id,
                "same core owns the tray after the shell releases the connection");
            await core.EnsureStartedAsync(timeout.Token);
            check(!core.IsConnected && !core.PerformancePid.HasValue, "retired shell cannot launch a second core");
            check(PostMessage(hwnd, 0x10, 0, 0), "request full exit through native tray");
            await process.WaitForExitAsync(timeout.Token);
            check(process.ExitCode == 0 && Tray() == 0, "full exit leaves no tray or core");
        }
        finally
        {
            if (!process.HasExited) process.Kill();
        }
    }
}
