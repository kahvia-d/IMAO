using System.Diagnostics;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text.Json;
using IMao_WinUI.Models;
using IMao_WinUI.Services;
using IMao_WinUI.Views;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.Graphics;

namespace GuideWindowRuntime;

// The actual production card and picture window. Only the response and image paths are injected.
// No App shell, game, profile, background services, remote requests or completion writes.
internal static class GuideBenchmark
{
    private sealed record Entry(int StateId, string PointId, string Name, string Description, string[] Pictures);

    [DllImport("user32.dll")]
    private static extern uint GetGuiResources(nint process, uint flags);

    private static T Field<T>(object owner, string field) where T : class =>
        owner.GetType().GetField(field, BindingFlags.NonPublic | BindingFlags.Instance)?.GetValue(owner) as T
            ?? throw new InvalidOperationException("Missing guide field " + field);

    // Reference runs are separate from timings. Render the real production visual tree
    // without taking a screenshot of the user's desktop.
    private static async Task ReferenceAsync(Microsoft.UI.Xaml.Window window, string path)
    {
        var bitmap = new Microsoft.UI.Xaml.Media.Imaging.RenderTargetBitmap();
        await Task.Delay(200);
        await bitmap.RenderAsync(window.Content);
        using var output = new Windows.Storage.Streams.InMemoryRandomAccessStream();
        var encoder = await Windows.Graphics.Imaging.BitmapEncoder.CreateAsync(
            Windows.Graphics.Imaging.BitmapEncoder.PngEncoderId, output);
        var pixels = await bitmap.GetPixelsAsync();
        using var reader = Windows.Storage.Streams.DataReader.FromBuffer(pixels);
        var buffer = new byte[pixels.Length];
        reader.ReadBytes(buffer);
        encoder.SetPixelData(Windows.Graphics.Imaging.BitmapPixelFormat.Bgra8,
            Windows.Graphics.Imaging.BitmapAlphaMode.Premultiplied, (uint)bitmap.PixelWidth,
            (uint)bitmap.PixelHeight, 96, 96, buffer);
        await encoder.FlushAsync();
        output.Seek(0);
        using var file = File.Create(path);
        await output.AsStreamForRead().CopyToAsync(file);
    }

    public static async Task RunAsync(string directory)
    {
        directory = Path.GetFullPath(directory);
        var entries = JsonSerializer.Deserialize<Entry[]>(File.ReadAllBytes(Path.Combine(directory, "guides.json")))!;
        if (entries.Length != 100 || entries[0].Pictures.Length == 0) throw new InvalidDataException("Incomplete workload");
        bool reference = Environment.GetCommandLineArgs().Contains("--reference");
        using var log = new StreamWriter(Path.Combine(directory, reference ? "reference.csv" : "winui.csv"), false) { AutoFlush = true };
        log.WriteLine("cycle,index,stage,ms,working,commit,handles,gdi,user,tick_ms");
        using var process = Process.GetCurrentProcess();
        void Sample(int cycle, int index, string stage, long start = 0)
        {
            double elapsed = start == 0 ? 0 : Stopwatch.GetElapsedTime(start).TotalMilliseconds;
            process.Refresh();
            log.WriteLine(FormattableString.Invariant(
                $"{cycle},{index},{stage},{elapsed:F3},{process.WorkingSet64},{process.PrivateMemorySize64},{process.HandleCount},{GetGuiResources(process.Handle, 0)},{GetGuiResources(process.Handle, 1)},{Stopwatch.GetTimestamp()*1000.0/Stopwatch.Frequency:F3}"));
        }
        var details = new MarkerDetailService { BenchmarkDirectory = directory };
        Sample(0, -1, "ready");
        long begin = Stopwatch.GetTimestamp();
        var guide = new MarkerGuideWindow(details, (_, _, _) => Task.FromResult(false),
            (_, _) => Task.FromResult(false), _ => { });
        var enlarge = Field<Button>(guide, "enlarge");
        var picture = Field<Image>(guide, "picture");
        var screens = new RectInt32(0, 0, 2560, 1440);
        long generation = 0;
        try
        {
            for (int cycle = 1; cycle <= 2; cycle++)
            {
                for (int i = 0; i < entries.Length; i++)
                {
                    Entry row = entries[i];
                    var selection = new MarkerSelection { PointId = row.PointId, StateId = row.StateId, Scene = "World" };
                    details.Pictures = row.Pictures;
                    var local = new TaskCompletionSource<MarkerDetail>();
                    local.SetResult(new MarkerDetail { PointId = row.PointId, StateId = row.StateId, Name = row.Name,
                        Description = row.Description, PictureUrls = row.Pictures });
                    details.LocalReplies.Enqueue(local);
                    if (generation != 0) begin = Stopwatch.GetTimestamp();
                    await guide.ShowMarkerAsync(selection, ++generation, screens, activate: false);
                    guide.AppWindow.Move(new PointInt32(-16000, -16000));
                    if (row.Pictures.Length > 0)
                    {
                        var source = (BitmapImage)picture.Source;
                        await WaitForImageAsync(source, () => enlarge.IsEnabled);
                    }
                    if (!guide.IsGuideVisible || guide.Selection?.PointId != row.PointId ||
                        Field<TextBlock>(guide, "name").Text != row.Name)
                        throw new InvalidOperationException("Wrong guide");
                    Sample(cycle, i, row.Pictures.Length > 0 ? "photo" : "text", begin);
                    await Task.Delay(40);
                    if (i == 0)
                    {
                        if (reference) await ReferenceAsync(guide, Path.Combine(directory, "original.png"));
                        if (row.Pictures.Length > 1)
                        {
                            begin = Stopwatch.GetTimestamp();
                            await guide.ChangePictureAsync(1);
                            await WaitForImageAsync((BitmapImage)picture.Source, () => enlarge.IsEnabled);
                            Sample(cycle, i, "page", begin);
                        }
                        guide.SetGamepadMode(true);
                        begin = Stopwatch.GetTimestamp();
                        guide.HandleGamepadViewAction(GamepadAction.ExpandImage);
                        var window = Field<GuideImageWindow>(guide, "imageWindow");
                        window.AppWindow.Move(new PointInt32(-16000, -16000));
                        await WaitForImageAsync(Field<BitmapImage>(window, "currentBitmap"), () => true);
                        Sample(cycle, i, "large", begin);
                        if (reference)
                        {
                            await ReferenceAsync(window, Path.Combine(directory, "original-large.png"));
                            return;
                        }
                        await Task.Delay(160);
                        guide.CloseGamepadImage();
                        guide.SetGamepadMode(false);
                        Sample(cycle, i, "return");
                    }
                }
                guide.HideGuide();
                Sample(cycle, -1, "hidden");
                await Task.Delay(1000);
                Sample(cycle, -1, "idle");
            }
        }
        finally { guide.Close(); }
        await Task.Delay(1000);
        Sample(2, -1, "closed");
    }

    private static async Task WaitForImageAsync(BitmapImage image, Func<bool> ready)
    {
        if (image.PixelWidth > 0 && ready()) return;
        var pending = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        void Opened(object sender, Microsoft.UI.Xaml.RoutedEventArgs args) => pending.TrySetResult();
        void Failed(object sender, Microsoft.UI.Xaml.ExceptionRoutedEventArgs args) =>
            pending.TrySetException(new InvalidDataException("Image failed: " + args.ErrorMessage));
        image.ImageOpened += Opened;
        image.ImageFailed += Failed;
        try { await pending.Task.WaitAsync(TimeSpan.FromSeconds(8)); }
        finally { image.ImageOpened -= Opened; image.ImageFailed -= Failed; }
        if (image.PixelWidth == 0 || !ready()) throw new InvalidDataException("Image not ready");
    }
}
