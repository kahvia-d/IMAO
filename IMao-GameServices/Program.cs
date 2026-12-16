using IMao_WinUI.Core.Updates;
using IMao_WinUI.Helpers;
using IMao_WinUI.Services;

namespace IMao.GameServices;

internal static class Program
{
    [STAThread]
    internal static int Main(string[] args)
    {
        try
        {
            UiLanguage.Initialize(true, StartupLog.Write);
            IMao_WinUI.Core.Helpers.GameText.Diagnostic = StartupLog.Write;
            switch (args.FirstOrDefault())
            {
                case "--background-services": BackgroundServices.Run(args); break;
                case "--session-recorder":
                    PerformanceRecorder.RunAsync(args, Path.Combine(UserDataPaths.Root, "Performance"),
                        typeof(Program).Assembly.GetName().Version?.ToString() ?? (UiLanguage.English ? "Unknown" : "未知")).GetAwaiter().GetResult();
                    break;
                default: return 2;
            }
            return 0;
        }
        catch (Exception error)
        {
            StartupLog.Write("background-services-failed " + error.GetType().Name);
            return 1;
        }
    }
}
