using IMao_WinUI.Core.Helpers;
#nullable enable
using Microsoft.Win32.SafeHandles;
using System.Diagnostics;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;

namespace IMao_WinUI.Services;

// Invoked only for an explicit recording. No App, XAML, web registration,
// resource initialization or second recognition core is created here.
internal static class PerformanceRecorder
{
    [DllImport("kernel32.dll")]
    private static extern bool GetNamedPipeServerProcessId(SafePipeHandle pipe, out uint processId);

    internal static async Task RunAsync(string[] args, string root, string version)
    {
        if (args.Length != 3 || !int.TryParse(args[1], out int pid) || pid <= 0 ||
            !Guid.TryParseExact(args[2], "B", out var id)) throw new IOException(UiText.Get("无效的采集请求"));
        using var core = Process.GetProcessById(pid);
        _ = core.Handle;
        if (!string.Equals(core.MainModule?.FileName, Path.Combine(AppContext.BaseDirectory, "IMao-CoreHost.exe"),
            StringComparison.OrdinalIgnoreCase)) throw new IOException(UiText.Get("采集目标来源不匹配"));
        using var pipe = new NamedPipeClientStream(".", $"IMao.Recorder.{pid}.{id:B}", PipeDirection.InOut,
            PipeOptions.Asynchronous, System.Security.Principal.TokenImpersonationLevel.Identification);
        await pipe.ConnectAsync(5000);
        if (!GetNamedPipeServerProcessId(pipe.SafePipeHandle, out var server) || server != pid || core.HasExited)
            throw new IOException(UiText.Get("采集目标验证失败"));
        using var reader = new StreamReader(pipe, Encoding.UTF8, false, 65536, true);
        using var writer = new StreamWriter(pipe, new UTF8Encoding(false), 65536, true) { AutoFlush = true };
        using var initial = JsonDocument.Parse(await reader.ReadLineAsync().WaitAsync(TimeSpan.FromSeconds(6))
            ?? throw new IOException(UiText.Get("缺少采集目标")));
        var start = initial.RootElement;
        int seconds = start.GetProperty("seconds").GetInt32();
        bool cloud = start.GetProperty("cloud").GetBoolean();
        PerformanceTarget ReadTarget(JsonElement row) => new(pid, cloud,
            row.GetProperty("scene").GetString()!, row.GetProperty("localization").GetString()!, row.GetProperty("ui").GetInt32(),
            row.TryGetProperty("services", out var worker) && worker.GetInt32() > 0 ? worker.GetInt32() : null);
        var target = ReadTarget(start);
        var gate = new object();
        await using var monitor = new PerformanceMonitor(root, version, () => { lock (gate) return target; });
        using var cancel = new CancellationTokenSource();
        async Task ConsumeAsync()
        {
            while (await reader.ReadLineAsync(cancel.Token) is { } line)
            {
                using var document = JsonDocument.Parse(line);
                var value = document.RootElement;
                switch (value.GetProperty("type").GetString())
                {
                    case "target": lock (gate) target = ReadTarget(value); break;
                    case "log":
                        monitor.Record(value.GetProperty("message").GetString()!, value.GetProperty("details").GetString()!,
                            value.GetProperty("severity").GetString() is "error" or "fatal");
                        break;
                    case "mark": monitor.MarkTeleport(); break;
                    case "stop": return;
                }
            }
        }
        monitor.Start(seconds == 0 ? null : TimeSpan.FromSeconds(seconds));
        var input = ConsumeAsync();
        var complete = monitor.Completion;
        PerformancePoint? previous = null;
        try
        {
            while (!complete.IsCompleted && !input.IsCompleted)
            {
                var point = monitor.Snapshot().LastOrDefault();
                if (point != previous)
                {
                    previous = point;
                    await writer.WriteLineAsync(JsonSerializer.Serialize(new { version = 1, type = "recorder",
                        active = true, seconds, point }));
                }
                await Task.WhenAny(complete, input, Task.Delay(250));
            }
            await monitor.StopAsync();
            if (input.IsFaulted) await input;
            await writer.WriteLineAsync(JsonSerializer.Serialize(new { version = 1, type = "recorder",
                active = false, error = monitor.Error, point = monitor.Snapshot().LastOrDefault() }));
        }
        finally
        {
            cancel.Cancel();
            try { await input; } catch (OperationCanceledException) when (cancel.IsCancellationRequested) { }
        }
    }
}
