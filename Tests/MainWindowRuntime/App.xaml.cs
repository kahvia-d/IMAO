using IMao_WinUI.Contracts.Services;
using IMao_WinUI.Services;
using IMao_WinUI.ViewModels;
using IMao_WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using System.Reflection;
using Windows.Graphics;
using Windows.Graphics.Imaging;
using Windows.Storage;
using System.Runtime.InteropServices.WindowsRuntime;
using TestApp=IMao_WinUI.App;
using IMao_WinUI.Core.Updates;

namespace MainWindowRuntime;
public partial class App : Application
{
    public App() { InitializeComponent(); UnhandledException += (_,e)=> { File.AppendAllText(Path.Combine(AppContext.BaseDirectory,"ui-tests.log"),"UNHANDLED "+e.Exception+"\n"); }; }
    protected override async void OnLaunched(LaunchActivatedEventArgs args)
    {
        var locale = Environment.GetCommandLineArgs().FirstOrDefault(a => a is "--test-en-US" or "--test-zh-CN")?[7..];
        if (locale is not null) UiLanguage.Apply(locale);
        using var log = new StreamWriter(Path.Combine(AppContext.BaseDirectory,"ui-tests.log"),false) { AutoFlush=true };
        var window=new Window { Title="IMao · 独立界面验收" };
        TestApp.MainWindow=window;
        var core=new CoreHostService();
        var pageService=new PageService();
        var navigation=new NavigationService(pageService);
        var navView=new NavigationViewService(navigation,pageService);
        TestApp.Services[typeof(CoreHostService)]=core;
        TestApp.Services[typeof(FilterSelectionService)]=new FilterSelectionService(core);
        TestApp.Services[typeof(GamepadInputService)]=new GamepadInputService();
        // The settings page constructs these three directly, so the fixture has to provide them. The sync
        // services are the real ones, pointed at a scratch credential root: they only act when asked, so the
        // harness never reaches the network, and the scratch root keeps the player's own credential untouched.
        TestApp.Services[typeof(KuroProgressSyncService)]=new KuroProgressSyncService(core, Path.Combine(AppContext.BaseDirectory, "fixture", "kuro-sync"));
        TestApp.Services[typeof(ILocalSettingsService)]=new FixtureLocalSettingsService();
        TestApp.Services[typeof(KuroAutoSyncService)]=new KuroAutoSyncService(
            TestApp.GetService<KuroProgressSyncService>(), TestApp.GetService<ILocalSettingsService>(), core);
        string updateRoot = Path.Combine(AppContext.BaseDirectory, "fixture", "update-ui-" + Guid.NewGuid().ToString("N"));
        TestApp.Services[typeof(KuroWebDavCredentialSyncService)] = new KuroWebDavCredentialSyncService(updateRoot,
            _ => throw new InvalidOperationException("UI tests are offline"));
        var snapshots = new ResourceSnapshotService(updateRoot, new ResourceSnapshot { SnapshotId = "bundled-ui-fixture", BaselineId = "fixture", BaselineRoot = AppContext.BaseDirectory, MapDataRoot = AppContext.BaseDirectory, Bundled = true }, "2026.9.9.1");
        await snapshots.InitializeAsync();
        var updateEngine = new UpdateService(new BuildInfo { BaselineId = "fixture" }, Array.Empty<TrustedUpdateKey>(), snapshots, new HttpClient(new OfflineUpdatesHandler()));
        // A vault over the fixture root: the page renders the CDK state, and this keeps that off the real
        // user's own credential store.
        var updates = new UpdateUiController(updateEngine, snapshots, new MirrorChyanCredentialVault(updateRoot));
        TestApp.Services[typeof(UpdateUiController)] = updates;
        TestApp.Services[typeof(INavigationService)]=navigation;
        foreach(var type in new[] { typeof(StartViewModel),typeof(FilterViewModel),typeof(FunctionViewModel),typeof(SettingsViewModel),typeof(UsageGuideViewModel),typeof(DiagnosticsViewModel) }) TestApp.Services[type]=Activator.CreateInstance(type)!;
        var shell=new ShellPage(new ShellViewModel(navigation,navView)) { RequestedTheme=ElementTheme.Dark };
        window.Content=shell;window.AppWindow.Resize(new SizeInt32(1120,780));window.Activate();
        int assertions=0;
        void Check(bool valid,string message) { if(!valid) throw new Exception(message); assertions++; log.WriteLine("PASS "+message); }
        try
        {
            if (locale is not null)
            {
                bool en = locale == "en-US";
                for (var attempt = 0; shell.XamlRoot is null && attempt < 100; attempt++) await Task.Delay(20);
                if (shell.XamlRoot is null) throw new TimeoutException("The shell did not attach to a XAML root.");
                var density = shell.XamlRoot.RasterizationScale;
                window.AppWindow.Resize(new SizeInt32((int)(1120 * density), (int)(780 * density)));
                foreach (var (kind, control, label) in new[]
                {
                    (typeof(StartViewModel), "CountryBtn_1", en ? "Huanglong" : "瑝珑"),
                    (typeof(FunctionViewModel), "RouteCollectionNew", en ? "New" : "新建合集"),
                    (typeof(FilterViewModel), "FilterTitle", en ? "Filters" : "点位筛选"),
                    (typeof(SettingsViewModel), "CategoryBtn_Sync", en ? "Profiles & sync" : "记录本与云同步"),
                    (typeof(UsageGuideViewModel), "DocNav_1", en ? "1. Getting started" : "1. 快速上手"),
                    (typeof(DiagnosticsViewModel), "PerformanceEntry", en ? "Performance" : "性能分析")
                })
                {
                    navigation.NavigateTo(kind.FullName!);
                    await Task.Delay(300);
                    shell.UpdateLayout();
                    var page = (Page)navigation.Frame!.Content;
                    var target = page is FilterPage filter ? filter.Filter.FindName(control) : page.FindName(control);
                    var actual = target is TextBlock text ? text.Text : (target as Button)?.Content?.ToString();
                    Check(actual == label, $"{locale} {control} expected {label}, got {actual}");
                    if (page is SettingsPage experiments)
                    {
                        experiments.ApplySettingsCategory("experimental");
                        var modes = (ComboBox)page.FindName("DirectionModeBox");
                        Check(modes.SelectedIndex == 0 && modes.Items.Count == 5, "Navigation cues default to off");
                        foreach (var mode in new[] { 1, 2, 3, 4, 0 })
                        {
                            modes.SelectedIndex = mode;
                            await Task.Delay(60);
                            Check(core.Configuration.DirectionMode == mode && modes.SelectedIndex == mode,
                                $"Navigation mode {mode} applied");
                            if (mode == 4)
                            {
                                shell.UpdateLayout();
                                await Capture(shell, $"{locale}-experiments.png");
                            }
                        }
                        experiments.ApplySettingsCategory("sync");
                        shell.UpdateLayout();
                    }
                    if (page is FunctionPage)
                        Check(((TextBlock)page.FindName("AutoRouteListSummary")).Text.Contains(en ? "No active route" : "没有在走的路线"), "Dynamic route status");
                    if (page is DiagnosticsPage)
                        Check(Microsoft.UI.Xaml.Automation.AutomationProperties.GetName((UIElement)page.FindName("Diagnostics_CaptureProgress")) ==
                            (en ? "Recording progress" : "采集进度"), "Localized accessibility labels");
                    await Capture(shell, $"{locale}-{page.GetType().Name}.png");
                    window.AppWindow.Resize(new SizeInt32((int)(800 * density), (int)(500 * density)));
                    await Task.Delay(300);
                    shell.UpdateLayout();
                    var outer = (ScrollViewer)shell.FindName("PageScrollViewer");
                    Check(page.IsLoaded && outer.ScrollableWidth < 1, $"{locale} {page.GetType().Name} fits at 800x500");
                    var buttons = Descendants(shell).OfType<Button>().Where(b => b.ActualWidth > 0 && b.ActualHeight > 0).ToArray();
                    var language = buttons.Single(b => b.Flyout is MenuFlyout menu &&
                        menu.Items.OfType<RadioMenuFlyoutItem>().Any(item => item.Tag as string == "en-US"));
                    var origin = language.TransformToVisual(shell).TransformPoint(new Windows.Foundation.Point());
                    Check(origin.X >= 0 && origin.X < 100 && origin.Y > shell.ActualHeight / 2 &&
                        origin.Y + language.ActualHeight <= shell.ActualHeight + 1, "Language button reachable at bottom left");
                    await Capture(shell, $"{locale}-800-{page.GetType().Name}.png");
                    if (page is SettingsPage)
                    {
                        var table = (Grid)page.FindName("LocalAccountGrid");
                        var headers = table.Children.OfType<TextBlock>()
                            .Where(t => Grid.GetRow(t) == 0 && t.Text.Length > 0).ToArray();
                        Check(headers.Length == 3 && headers.All(t =>
                        {
                            var labelCopy = new TextBlock { Text = t.Text, FontWeight = t.FontWeight,
                                FontSize = t.FontSize, FontFamily = t.FontFamily };
                            labelCopy.Measure(new Windows.Foundation.Size(double.PositiveInfinity, double.PositiveInfinity));
                            return labelCopy.DesiredSize.Width <= table.ColumnDefinitions[Grid.GetColumn(t)].ActualWidth + 1;
                        }), $"{locale} profile table headers fit at 800x500");
                    }
                    if (en && page is FilterPage narrow)
                    {
                        var items = (GridView)narrow.Filter.FindName("FilterItems");
                        var names = Descendants(items).OfType<TextBlock>().Where(t => t.ActualWidth > 0).ToArray();
                        Check(names.Any(t => t.Text == "Gemberry") && names.Any(t => t.Text.Contains("Starblind Crashsite")),
                            "English filter cards display real game terms");
                        var cut = names.Where(t => t.IsTextTrimmed).Select(t => t.Text).Distinct().ToArray();
                        Check(cut.Length == 0, "English filter labels fit at minimum size " + string.Join(", ", cut));
                    }
                    var clipped = buttons.SelectMany(b => Descendants(b).OfType<TextBlock>())
                        .Where(t => t.IsTextTrimmed && t.ActualWidth > 0).Select(t => t.Text).Distinct().ToArray();
                    Check(clipped.Length == 0, $"{locale} {page.GetType().Name} button labels fit at 800x500 {string.Join(", ", clipped)}");
                    window.AppWindow.Resize(new SizeInt32((int)(1120 * density), (int)(780 * density)));
                    await Task.Delay(200);
                    if (page is SettingsPage)
                        Check(Grid.GetColumn((Border)page.FindName("CloudSyncCard")) == 1,
                            $"{locale} side-by-side profile and sync cards return at 1120x780");
                }
                window.AppWindow.Resize(new SizeInt32((int)(800 * density), (int)(500 * density)));
                await Task.Delay(200);
                var nextLocale = UiLanguage.Resolve(en ? "zh-CN" : "en-US");
                var closeDialog = new WindowCloseDialog();
                foreach (bool autoRestart in new[] { true, false })
                {
                    var prompt = new LanguageRestartDialog(nextLocale, autoRestart) { XamlRoot = shell.XamlRoot };
                    var result = prompt.ShowAsync();
                    try
                    {
                        await Task.Delay(550);
                        var body = (TextBlock)prompt.Content;
                        Check(prompt.Language == nextLocale && prompt.Title?.ToString() == (en ? "切换到简体中文" : "Switch to English") &&
                              body.Text.Contains(en ? "重启" : "Restart") == autoRestart &&
                              body.Text.Contains(en ? "完全退出" : "Quit IMao completely") == !autoRestart &&
                              UiLanguage.Session == locale, $"{locale} prompt uses {nextLocale} without switching the session");
                        Check(prompt.PrimaryButtonText == (autoRestart ? (en ? "立即重启" : "Restart now") : "") &&
                              prompt.CloseButtonText == (autoRestart ? (en ? "稍后" : "Later") : (en ? "知道了" : "OK")),
                              $"{nextLocale} restart actions match availability");
                        Check(prompt.Style == closeDialog.Style && prompt.PrimaryButtonStyle == closeDialog.PrimaryButtonStyle &&
                              prompt.CloseButtonStyle == closeDialog.CloseButtonStyle &&
                              prompt.Background == closeDialog.Background && !body.IsTextTrimmed,
                              $"{nextLocale} dialog matches IMao and its message fits");
                        var panel = Descendants(prompt).OfType<Border>().First(b => b.Name == "BackgroundElement");
                        await Capture(panel, $"{nextLocale}-restart-{(autoRestart ? "now" : "manual")}.png");
                        var focus = Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(shell.XamlRoot) as FrameworkElement;
                        log.WriteLine($"Default={prompt.DefaultButton} Focus={focus?.GetType().Name} {focus?.Name}");
                        Check(prompt.DefaultButton == ContentDialogButton.Close && focus is Button { Name: "CloseButton" },
                              $"{nextLocale} Enter does not restart by default");
                    }
                    finally { prompt.Hide(); }
                    Check(await result == ContentDialogResult.None, $"{nextLocale} dismissal defers restart");
                }
                log.WriteLine($"ALL {assertions} LOCALIZATION ASSERTIONS PASSED");
                Environment.ExitCode = 0;
                return;
            }
            if (Environment.GetCommandLineArgs().Contains("--test-performance"))
            {
                await using var monitor = new PerformanceMonitor(Path.Combine(updateRoot, "Performance"), "fixture",
                    () => new PerformanceTarget(null, true, "gameplay", "tracking"));
                PerformanceMonitor.Current = monitor;
                await Task.Delay(300);
                navigation.NavigateTo(typeof(DiagnosticsViewModel).FullName!);
                await Task.Delay(600);
                var diagnostics = (DiagnosticsPage)navigation.Frame!.Content;
                var panel = (UserControl)diagnostics.FindName("PerformanceView");
                void Click(object target, string handler) => target.GetType().GetMethod(handler,
                    BindingFlags.NonPublic | BindingFlags.Instance)!.Invoke(target, [target, new RoutedEventArgs()]);
                foreach (int width in new[] { 1120, 800 })
                {
                    var density = shell.XamlRoot.RasterizationScale;
                    window.AppWindow.Resize(new SizeInt32((int)(width * density), (int)((width == 800 ? 500 : 780) * density)));
                    await Task.Delay(300);
                    var entry = (Button)diagnostics.FindName("PerformanceEntry");
                    Check(entry.ActualWidth >= 68 && ((ListView)diagnostics.FindName("Diagnostics_LogList")).ActualHeight > 20,
                        $"{width} diagnostic log and performance entry are visible");
                    await Capture(shell, $"{width}-diagnostics-entry.png");
                    Click(diagnostics, "OpenPerformance_Click");
                    await Task.Delay(200);
                    Check(panel.Visibility == Visibility.Visible && ((Button)panel.FindName("Start")).IsEnabled,
                        $"{width} performance panel is available");
                    await Capture(shell, $"{width}-performance.png");
                    Click(panel, "Start_Click");
                    Click(panel, "Marker_Click");
                    Click(panel, "Back_Click");
                    await Task.Delay(1250);
                    Check(monitor.IsRecording && panel.Visibility == Visibility.Collapsed, "background capture survives returning to diagnostics");
                    Click(diagnostics, "OpenPerformance_Click");
                    Click(panel, "Stop_Click");
                    await monitor.Completion.WaitAsync(TimeSpan.FromSeconds(12));
                    await Task.Delay(500);
                    var history = (ComboBox)panel.FindName("CurrentReport");
                    Check(history.SelectedItem is PerformanceReport { Teleports: 1 } && ((Button)panel.FindName("Details")).IsEnabled,
                        "completed report selected with manual marker");
                    if (width == 800)
                    {
                        Click(panel, "Compare_Click");
                        var delta = (TextBlock)panel.FindName("Delta");
                        Check(delta.Text.Contains("基线") && delta.Text.Contains("游戏平均 FPS"), "two reports populate comparison");
                        ((Button)panel.FindName("Compare")).StartBringIntoView(new BringIntoViewOptions { AnimationDesired = false });
                        await Task.Delay(300);
                        await Capture(shell, "800-comparison.png");
                    }
                    Click(panel, "Back_Click");
                }
                PerformanceMonitor.Current = null;
                log.WriteLine("ALL " + assertions + " PERFORMANCE UI ASSERTIONS PASSED");
                Environment.ExitCode = 0;
                return;
            }
            if (Environment.GetCommandLineArgs().Contains("--test-filter-sharing"))
            {
                await FilterSharingTests.RunAsync(window, Check);
                log.WriteLine("ALL " + assertions + " FILTER ASSERTIONS PASSED");
                Environment.ExitCode = 0;
                return;
            }
            var normal=new RectInt32(120,90,900,650);
            var kept=IMao_WinUI.Helpers.MainWindowPlacement.Fit(normal,new(0,0,1920,1040));
            Check(kept.X==120&&kept.Y==90&&kept.Width==900&&kept.Height==650,"restored dimensions and position remain unchanged when visible");
            var fitted=IMao_WinUI.Helpers.MainWindowPlacement.Fit(new(-2400,900,2240,1560),new(-1920,0,1920,1040));
            Check(fitted.X==-1920&&fitted.Y==0&&fitted.Width==1920&&fitted.Height==1040,"200 percent large window fits negative-coordinate monitor work area");
            await Task.Delay(300);
            var nav=(NavigationView)shell.FindName("NavigationViewControl");
            Check(nav.MenuItems.Count==3&&nav.FooterMenuItems.Count==3,"three primary and three secondary destinations");
            var kinds=new[]{typeof(StartViewModel),typeof(FilterViewModel),typeof(FunctionViewModel),typeof(SettingsViewModel),typeof(UsageGuideViewModel),typeof(DiagnosticsViewModel)};
            foreach(var size in new[]{new SizeInt32(1120,780),new SizeInt32(800,500)})
            {
                var scale=shell.XamlRoot.RasterizationScale;
                window.AppWindow.Resize(new SizeInt32((int)(size.Width*scale),(int)(size.Height*scale)));
                await Task.Delay(220);
                foreach(var kind in kinds)
                {
                    navigation.NavigateTo(kind.FullName!);
                    await Task.Delay(650);
                    shell.UpdateLayout();
                    var page=(Page)navigation.Frame!.Content;
                    Check(page.IsLoaded&&page.ActualWidth>450&&page.ActualHeight>100,$"{size.Width}x{size.Height} {page.GetType().Name} is rendered");
                    Check(ReferenceEquals(shell.ViewModel.Selected,navView.GetSelectedItem(page.GetType())),$"{page.GetType().Name} navigation selection matches");
                    var outer=(ScrollViewer)shell.FindName("PageScrollViewer");
                    Check(outer.ScrollableWidth<1,$"{page.GetType().Name} no horizontal page scrolling");
                    if(page is FilterPage filter)
                    {
                        var grid=(GridView)filter.Filter.FindName("FilterItems");
                        Check(grid.Items.Count==600,"all 600 filter rows retained");
                        Check(grid.ActualHeight>70&&double.IsFinite(grid.ActualHeight),"filter viewport remains bounded");
                        int realized=Enumerable.Range(0,600).Count(i=>grid.ContainerFromIndex(i)!=null);
                        Check(realized<200,"filter virtualization retained ("+realized+"/600)");
                        var box=(TextBox)filter.Filter.FindName("SearchBox");box.Text="长的";
                        await Task.Delay(80);
                        Check(grid.Items.Count==150,"search still filters actual catalog rows");
                        box.Text=""; await Task.Delay(100);
                    }
                    if(page is DiagnosticsPage)
                    {
                        var list=(ListView)page.FindName("Diagnostics_LogList");
                        Check(list.ActualHeight>20,"diagnostic log viewport stays visible");
                    }
                    await Capture(shell,$"{size.Width}-{page.GetType().Name}.png");
                    if(size.Width==800)
                    {
                        string? controlName=page switch { FilterPage=>"SelectResults",FunctionPage=>"AutoRouteSwitch",SettingsPage=>"SaveShortcuts",_=>null };
                        if(controlName is not null)
                        {
                            var control=(FrameworkElement)(page is FilterPage filterPage ? filterPage.Filter.FindName(controlName) : page.FindName(controlName));
                            control.StartBringIntoView(new BringIntoViewOptions {AnimationDesired=false});
                            await Task.Delay(200);shell.UpdateLayout();
                            var bounds=control.TransformToVisual(shell).TransformBounds(new Windows.Foundation.Rect(0,0,control.ActualWidth,control.ActualHeight));
                            Check(bounds.Left>=0&&bounds.Right<=shell.ActualWidth+1&&bounds.Top>=0&&bounds.Bottom<=shell.ActualHeight+1,controlName+" is fully reachable at minimum window size");
                            await Capture(shell,$"800-{page.GetType().Name}-action.png");
                        }
                    }
                    log.WriteLine($"METRIC {page.GetType().Name} actual={page.ActualWidth:F0}x{page.ActualHeight:F0}; viewport={outer.ViewportWidth:F0}x{outer.ViewportHeight:F0}; scroll={outer.ScrollableHeight:F0}");
                }
            }
            navigation.NavigateTo(typeof(SettingsViewModel).FullName!);await Task.Delay(120);
            var settings=(SettingsPage)navigation.Frame!.Content;
            Check(((TextBlock)settings.FindName("UpdateVersions")).Text.Contains("bundled-ui-fixture"), "settings displays actual fixed resource snapshot");
            Check(!((Button)settings.FindName("InstallResourcesButton")).IsEnabled, "no resource install offered before verified catalog");
            await updates.CheckAsync();
            Check(updates.Failed && updates.Message.Contains("未完成") && !updates.Message.Contains("已经是最新"), "offline update error is visible and never reported as latest");
            Check(((InfoBar)settings.FindName("ResourceUpdateMessage")).IsOpen, "manual update failure remains available in settings");
            var autoUpdates = (ToggleSwitch)settings.FindName("AutomaticUpdateCheck");
            autoUpdates.IsOn = false; await Task.Delay(100);
            Check(!updateEngine.AutoCheckEnabled, "automatic update preference saved through production engine");
            Check(((Button)settings.FindName("RestartProgramButton")).Visibility == Visibility.Collapsed, "program restart hidden until an update is staged");
            var programFixture = new ProgramUpdateStore(Path.Combine(updateRoot, "program-install"), Array.Empty<TrustedUpdateKey>(), "2026.9.9.1");
            bool restartRequested = false;
            await UpdateStorage.WriteAsync(Path.Combine(programFixture.Root, "state.json"), new ProgramUpdateState { Previous = "" }, default);
            updates.AttachProgramUpdater(programFixture, () => { restartRequested = true; return Task.CompletedTask; });
            Check(((Button)settings.FindName("RollbackProgramButton")).Visibility == Visibility.Visible, "program rollback is independent of resource rollback");
            await updates.RollbackProgramAsync();
            Check(((Button)settings.FindName("RestartProgramButton")).Visibility == Visibility.Visible, "staged program exposes explicit restart action");
            Check(((InfoBar)settings.FindName("ResourceUpdateMessage")).Message.Contains("程序更新"), "program pending message does not claim only map resources changed");
            await updates.RestartProgramAsync();
            Check(restartRequested && programFixture.ReadState().Restart, "restart request persists before invoking graceful application exit");
            await Capture(shell, "updates-settings-program-ready.png");
            var enabled=(ToggleSwitch)settings.FindName("Setting_MapShowItem");
            enabled.IsOn=false;await Task.Delay(80);Check(!core.Configuration.MapEnabled,"moved display toggle updates configuration");
            var automatic=(ToggleSwitch)settings.FindName("AutomaticReplan");
            automatic.IsOn=true;await Task.Delay(80);Check(core.Configuration.AutoReplanEnabled,"settings auto replan toggle updates configuration");
            navigation.NavigateTo(typeof(FunctionViewModel).FullName!);await Task.Delay(120);
            var routes=(FunctionPage)navigation.Frame!.Content;
            // The route page is the operation guide plus the saved-route list now, so what the harness can
            // pin here is that the list is driven by the published snapshot. The shared real-time-planning
            // setting belongs to the settings page and is checked there, where the control lives.
            var stop=new IMao_WinUI.Models.RouteStop { Key="3:point-17",PointId="point-17",Name="测试目标" };
            core.PublishRoute(new() {ProfileId="fixture",Active=new(){Id="route-9",Name="测试路线",Stops=[stop]},CurrentTarget=stop,
                SavedRoutes=[new(){Id="route-9",Name="测试路线",SceneName="瑝珑",StopCount=1}]});
            await Task.Delay(80);
            var savedList=(ListView)routes.FindName("AutoRouteSavedRoutes")!;
            Check(savedList.Items.Count==1,"route list renders the published snapshot");
            Check(((TextBlock)routes.FindName("AutoRouteListSummary")!).Text.Contains("测试路线"),"route list reports the route being followed");
            Check(((IMao_WinUI.Models.SavedAutomaticRoute)savedList.Items[0]!).DisplayLabel.StartsWith("●"),"the row being followed is marked");
            var switchButton=(Button)routes.FindName("AutoRouteSwitch")!;
            savedList.SelectedItem=savedList.Items[0];await Task.Delay(80);
            core.RouteCommands.Clear();
            typeof(FunctionPage).GetMethod("AutoRouteSwitch_Click",BindingFlags.NonPublic|BindingFlags.Instance)!.Invoke(routes,[switchButton,new RoutedEventArgs()]);
            await Task.Delay(80);var command=core.RouteCommands.Last();
            var json=System.Text.Json.JsonSerializer.Serialize(command.Arguments);
            Check(command.Action=="switch"&&json.Contains("route-9")&&json.Contains("fixture")&&json.Contains("\"start\":true"),
                "starting a route from the desktop sends the in-game switch command: "+json);
            navigation.NavigateTo(typeof(StartViewModel).FullName!);await Task.Delay(80);
            var home=(StartPage)navigation.Frame!.Content;
            Check(((TextBlock)home.FindName("OverviewRouteTitle")).Text=="测试路线","overview shows active route");
            Check(((TextBlock)home.FindName("OverviewRouteTarget")).Text.Contains("测试目标"),"overview shows actual current target");
            // The one shared route setting left outside the game is on the settings page: it must follow an
            // external change, and a rejected save must put it back and report the failure.
            navigation.NavigateTo(typeof(SettingsViewModel).FullName!);await Task.Delay(120);
            settings=(SettingsPage)navigation.Frame!.Content;
            var replan=(ToggleSwitch)settings.FindName("AutomaticReplan");
            await core.ConfigureAsync(autoReplanEnabled:true);await Task.Delay(80);
            Check(replan.IsOn,"settings replan toggle follows the shared configuration");
            core.RejectConfigure=true;replan.IsOn=false;await Task.Delay(120);
            Check(replan.IsOn&&((InfoBar)settings.FindName("RuntimeMessage")).IsOpen,"rejected replan save restores the value and reports failure");core.RejectConfigure=false;
            await FilterSharingTests.RunAsync(window, Check);
            log.WriteLine("ALL "+assertions+" ASSERTIONS PASSED");
            Environment.ExitCode=0;
        }
        catch(Exception error) { log.WriteLine("FAIL "+error);Environment.ExitCode=1; }
        finally { window.Close();Exit(); }
    }
    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        for (int i = 0; i < VisualTreeHelper.GetChildrenCount(root); i++)
        {
            var child = VisualTreeHelper.GetChild(root, i);
            yield return child;
            foreach (var nested in Descendants(child)) yield return nested;
        }
    }
    internal static async Task Capture(FrameworkElement root,string name)
    {
        var bitmap=new RenderTargetBitmap();await bitmap.RenderAsync(root);
        var buffer=await bitmap.GetPixelsAsync();
        var folder=await StorageFolder.GetFolderFromPathAsync(AppContext.BaseDirectory);
        var file=await folder.CreateFileAsync(name,CreationCollisionOption.ReplaceExisting);
        using var stream=await file.OpenAsync(FileAccessMode.ReadWrite);
        var encoder=await BitmapEncoder.CreateAsync(BitmapEncoder.PngEncoderId,stream);
        encoder.SetPixelData(BitmapPixelFormat.Bgra8,BitmapAlphaMode.Premultiplied,(uint)bitmap.PixelWidth,(uint)bitmap.PixelHeight,96,96,buffer.ToArray());
        await encoder.FlushAsync();
    }
}

internal sealed class OfflineUpdatesHandler : HttpMessageHandler
{
    protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken) =>
        Task.FromResult(new HttpResponseMessage(System.Net.HttpStatusCode.ServiceUnavailable) { RequestMessage = request });
}
