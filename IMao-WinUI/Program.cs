using System.Diagnostics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using IMao_WinUI.Core.Updates;
using IMao_WinUI.Helpers;

namespace IMao_WinUI;

public static class Program
{
    internal sealed record Session(int Pid, Guid Ticket, bool Show, string Snapshot);
    internal static Session? Resume { get; private set; }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern nint FindWindow(string name, string title);
    [DllImport("user32.dll")]
    private static extern bool PostMessage(nint window, uint message, nuint w, nint l);

    [STAThread]
    public static void Main(string[] args)
    {
        if (args.FirstOrDefault() is "--background-services" or "--session-recorder") return;
        StartupLog.Write("entry-start");
        UiLanguage.Initialize(args.FirstOrDefault() == "--resume-core", StartupLog.Write);
        Core.Helpers.GameText.Diagnostic = StartupLog.Write;
        try
        {
            if (args.Length > 0 && args[0] == "--resume-core")
            {
                if (args.Length != 5 || !int.TryParse(args[1], out var pid) || pid <= 0 ||
                    !Guid.TryParseExact(args[2], "B", out var ticket) || args[3] is not ("show" or "event") ||
                    string.IsNullOrWhiteSpace(args[4]) || args[4] != Path.GetFileName(args[4]))
                    throw new IOException((UiLanguage.English ? "Invalid background session." : "无效的后台会话。"));
                Resume = new(pid, ticket, args[3] == "show", args[4]);
            }
            else
            {
                var parked = FindWindow("IMao.CoreHost.Background", Path.TrimEndingDirectorySeparator(AppContext.BaseDirectory));
                if (parked != 0 && PostMessage(parked, 0x8001, 0, 0)) return;
            }
            if (ProgramEntryRedirect.TryRedirect(AppContext.BaseDirectory, ProgramLaunchSession.IsManaged,
                File.Exists, launcher =>
                {
                    using var process = Process.Start(new ProcessStartInfo(launcher)
                    {
                        UseShellExecute = true, WorkingDirectory = Path.GetDirectoryName(launcher)!
                    });
                    if (process is null) throw new IOException((UiLanguage.English ? "Could not start the updater." : "无法启动程序更新器。"));
                }))
            {
                StartupLog.Write("entry-launcher-handoff");
                return;
            }
        }
        catch (Exception error)
        {
            StartupLog.Write("entry-launcher-failed " + error);
            MessageBox(IntPtr.Zero, (UiLanguage.English ? "Could not start the updater. " : "无法启动程序更新器：") + error.Message, (UiLanguage.English ? "IMao could not start" : "IMao 启动失败"), 0x10);
            return;
        }
        StartApplication();
    }

    // Keep the handoff path free from XAML initialization and JIT loading of its entry method.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void StartApplication()
    {
        WinRT.ComWrappersSupport.InitializeComWrappers();
        Microsoft.UI.Xaml.Application.Start(parameters =>
        {
            SynchronizationContext.SetSynchronizationContext(
                new Microsoft.UI.Dispatching.DispatcherQueueSynchronizationContext(
                    Microsoft.UI.Dispatching.DispatcherQueue.GetForCurrentThread()));
            try { Microsoft.Windows.Globalization.ApplicationLanguages.PrimaryLanguageOverride = UiLanguage.Session; }
            catch (Exception error) { StartupLog.Write("language-platform-override-failed " + error.GetType().Name); }
            _ = new App();
        });
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int MessageBox(IntPtr owner, string text, string caption, uint type);
}
