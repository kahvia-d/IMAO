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
            switch (args.FirstOrDefault())
            {
                case "--background-services": BackgroundServices.Run(args); break;
                case "--session-recorder":
                    PerformanceRecorder.RunAsync(args, Path.Combine(UserDataPaths.Root, "Performance"),
                        typeof(Program).Assembly.GetName().Version?.ToString() ?? "未知").GetAwaiter().GetResult();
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
