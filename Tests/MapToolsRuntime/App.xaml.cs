using CommunityToolkit.WinUI.Controls;
using IMao_WinUI.Models;
using IMao_WinUI.Services;
using IMao_WinUI.Views;
using IMao_WinUI.Views.Controls;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Automation.Provider;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using System.Reflection;
using System.Runtime.InteropServices.WindowsRuntime;
using Windows.Graphics;
using Windows.Graphics.Imaging;

namespace MapToolsRuntime;

public partial class App : Application
{
    private Window? keeper;
    private static readonly BindingFlags Private = BindingFlags.Instance | BindingFlags.NonPublic;
    public App()
    {
        InitializeComponent();
        UnhandledException += (_, args) => File.AppendAllText(Path.Combine(AppContext.BaseDirectory, "unhandled.log"), args.Exception + "\n");
    }
    protected override async void OnLaunched(LaunchActivatedEventArgs args)
    {
        var arguments = Environment.GetCommandLineArgs();
        if (arguments.Contains("--enemy-filter")) { await RunEnemyFilterAsync(arguments.Last()); return; }
        if(arguments.Contains("--filter-bulk")){await RunFilterBulkAsync();return;}
        if(arguments.Contains("--route-controls")){await RunRouteControlsAsync();return;}
        int source = Array.IndexOf(arguments, "--source");
        if (source >= 0) { SourceFixture.RunChild(arguments[source + 1], int.Parse(arguments[source + 2]), int.Parse(arguments[source + 3])); return; }
        keeper = new Window { Content = new Grid { Background = new SolidColorBrush(Microsoft.UI.Colors.Black),
            Children = { new TextBlock { Text = "IMao · 工具台测试正在准备", Margin = new Thickness(20), Foreground = new SolidColorBrush(Microsoft.UI.Colors.White) } } },
            Title = "IMao tools test coordinator" };
        keeper.AppWindow.Resize(new SizeInt32(440, 120));
        string folder = Path.Combine(AppContext.BaseDirectory, "evidence-" + DateTime.Now.ToString("yyyyMMdd-HHmmss"));
        Directory.CreateDirectory(folder);
        using var log = new StreamWriter(Path.Combine(folder, "results.log")) { AutoFlush = true };
        int checks = 0;
        void Check(bool condition, string message)
        { if (!condition) throw new InvalidOperationException(message); ++checks; log.WriteLine("PASS " + message); }
        try
        {
            var initialFocus = await GamepadWindowActivation.TryActivateAsync(keeper, Native.Foreground);
            log.WriteLine("BOOTSTRAP " + initialFocus);
            Check(initialFocus.Success, "test coordinator obtains explicit foreground before launching owned source");
            string catalogFolder = Path.Combine(folder, "fixture-catalog");
            Directory.CreateDirectory(Path.Combine(catalogFolder, "catalogs"));
            File.WriteAllText(Path.Combine(catalogFolder, "catalogs", "catalog-8.json"), """
              [{"id":"1","name":"角色","children":[{"id":"hero","name":"测试角色","children":[{"id":"a"},{"id":"b"}]}]},
               {"id":"2","name":"武器","children":[{"id":"weapon","name":"测试武器","children":[{"id":"b"},{"id":"c"}]}]},
               {"id":"3","name":"收集物","children":[{"id":"a","name":"声匣"},{"id":"b","name":"养成材料"},{"id":"c","name":"宝箱"}]}]
              """);
            var catalog = MapFilterCatalog.Load(new[] { new MapFilterSourceItem("a", "声匣", "collect"), new("b", "养成材料", "collect"), new("c", "宝箱", "collect") }
                .Concat(Enumerable.Range(0, 240).Select(i => new MapFilterSourceItem("item" + i, "地图测试点 " + i, "extra"))), catalogFolder);
            var saved = catalog.Items.ToDictionary(item => item.Id, _ => false);
            using var selection = new FilterSelectionService(catalog, saved,
                (ids, enabled) => { foreach (var id in ids) saved[id] = enabled; return (true, ""); },
                (_, _) => Task.FromResult(true));
            selection.SetConnected(true);
            IMao_WinUI.App.Services[typeof(FilterSelectionService)] = selection;
            await using var game = await SourceFixture.StartAsync(folder, 1280, 720);
            var core = new CoreHostService { Game = game.Handle };
            using var controller = new MapToolsController(core, new MarkerGuideCoordinator(), selection);
            controller.StatusChanged += message => log.WriteLine("STATUS " + message);
            controller.Ended += () => log.WriteLine("ENDED");
            Check(GamepadWindowIdentity.Capture(game.Handle).ProcessId != Environment.ProcessId, "simulated game uses a real independent process");

            for (int sizeIndex = 0; sizeIndex < 2; ++sizeIndex)
            {
                int width = sizeIndex == 0 ? 1280 : 800, height = sizeIndex == 0 ? 720 : 500;
                await game.ResizeAsync(width, height);
                await game.ActivateAsync();
                int beforeCommands = core.Commands.Count;
                var opening = controller.OpenAsync(core.Context);
                await Until(() => GetWindow(controller)?.IsAnimating == true || opening.IsCompleted, "tools starts real expansion");
                var expanding = GetWindow(controller);
                Check(expanding is not null, "real tools window constructed");
                if (expanding!.IsAnimating)
                {
                    Check(!expanding.CanInteract, "expansion disables input");
                    controller.Feed(new(false, -1, GamepadButtons.None), Environment.TickCount64);
                }
                await opening;
                var window = GetWindow(controller) ?? throw new InvalidOperationException("tools unexpectedly closed while opening");
                Check(controller.IsOpen && window.CanInteract && Native.Foreground == window.Handle, "tools is rendered and actually foreground");
                Check(core.Commands.Skip(beforeCommands).Any(c => c.Type == "markerMapToolsUpdate" && !c.Data.GetProperty("interactive").GetBoolean()), "native occlusion registration disables animation interaction");
                Check(!core.Commands.Skip(beforeCommands).Any(c => c.Type.StartsWith("route:")), "animation input does not trigger a route action");
                var bounds = Native.Bounds(window.Handle); var gameBounds = Native.ClientBounds(game.Handle);
                Check(bounds.Left >= gameBounds.Left && bounds.Right <= gameBounds.Right && bounds.Top >= gameBounds.Top && bounds.Bottom <= gameBounds.Bottom,
                    $"{width}x{height} physical tools bounds stay inside game client");
                Check(Math.Abs(gameBounds.Bottom - bounds.Bottom - 24 * Native.Dpi(game.Handle) / 96.0) <= 2, "tools shares launcher bottom anchor in physical pixels");
                await Capture(folder, $"{width}-home", window, game.Handle, Check);
                if (sizeIndex == 0)
                {
                    int inputCount = core.Commands.Count(c => c.Type == "markerMapToolsInput");
                    await Task.Delay(1600);
                    Check(controller.IsOpen && Native.Foreground == window.Handle && core.Commands.Count(c => c.Type == "markerMapToolsInput") == inputCount,
                        "mouse-only tools remain open beyond input and activation timeouts with zero controller samples");
                }
                await Click(window, "page:route"); await Until(() => window.Page == "route", "route page");
                Check(window.Page == "route", "mouse opens route subtool in same window");
                if (!core.RoutePlanning.Enabled) { await Click(window, "new"); await Until(() => core.RoutePlanning.Enabled, "new route"); }
                await Task.Delay(150);
                Check(Descendants((DependencyObject)window.Content).OfType<Button>().Count(b => b.Tag is string key &&
                    key is not ("back" or "close") && b.Visibility == Visibility.Visible) >= 18, "active route and editing expose all eighteen real route actions");
                await Capture(folder, $"{width}-route", window, game.Handle, Check);
                var routeScroll = GetField<ScrollViewer>(window, "routeScroll")!;
                var routeActions = Descendants((DependencyObject)window.Content).OfType<Button>().Where(b => b.Tag is string key &&
                    key is not ("back" or "close") && b.Visibility == Visibility.Visible).ToArray();
                await Click(window, "routes");
                await Until(() => window.Page == "routes", "saved routes page");
                var originalRouteState=core.RoutePlanning;
                core.Seed(originalRouteState with { Active=originalRouteState.Active! with { Stops=[new() {
                    Key="8:free-route:route-fixture:free:1", StateId=8,PointId="free:1",StopKind="free",RouteId="route-fixture",Completed=true,Order=1
                }] } });
                await Until(()=>GetField<RoutePlanningState>(window,"state")?.Active?.Stops.Any(p=>p.IsFree&&p.Completed)==true,
                    "completed free point is displayed in the route snapshot");
                Check(!Descendants((DependencyObject)window.Content).OfType<Button>().Any(b=>b.Tag is string key&&key.StartsWith("freeUndo:",StringComparison.Ordinal)),
                    "route library has no separate per-free-point undo buttons");
                core.Seed(originalRouteState);
                await Until(()=>ReferenceEquals(GetField<RoutePlanningState>(window,"state"),originalRouteState),"original route snapshot restored");
                var handEntries = Descendants((DependencyObject)window.Content).OfType<Button>().ToArray();
                Check(originalRouteState.HandDrawnActive ? handEntries.Any(b=>Equals(b.Tag,"handFinish")) :
                    originalRouteState.HandDrawnPending ? handEntries.Any(b=>Equals(b.Tag,"handStart")&&Equals(b.Content,"继续绘制")) :
                    handEntries.Any(b=>Equals(b.Tag,"handStart:collectible")&&Equals(b.Content,"绘制收集物路线"))&&
                    handEntries.Any(b=>Equals(b.Tag,"handStart:daily")&&Equals(b.Content,"绘制非收集物路线")),
                    "hand drawing preserves retained draft controls or offers both typed new-route entries");
                await Click(window, "page:route");await Until(() => window.Page == "route", "return route page");
                // State updates rebuild these buttons; use the live tree after returning from the library.
                routeActions=Descendants((DependencyObject)window.Content).OfType<Button>().Where(b=>b.Tag is string key&&
                    key is not ("back" or "close")&&b.Visibility==Visibility.Visible).ToArray();
                Check(routeActions.Any(button => Equals(button.Tag, "tool:point") && Equals(button.Content, "单点选择")),
                    "the route toolbox exposes a separately selectable single-point mode for controller input");
                foreach (var button in routeActions)
                {
                    button.StartBringIntoView(new BringIntoViewOptions { AnimationDesired = false });
                    await Until(() => InsideViewport(button, routeScroll), $"{width} route action {button.Tag} finishes scrolling");
                    Check(InsideViewport(button, routeScroll), $"{width} route action {button.Tag} can scroll fully into its real viewport");
                }
                await Capture(folder, $"{width}-route-bottom", window, game.Handle, Check);
                await Click(window, "tool:point"); await Until(() => window.CanvasTool == "point", "single-point canvas");
                Check(core.RoutePlanning.Tool == "point" && core.Commands.Last(c => c.Type == "markerMapToolsUpdate").Data.GetProperty("canvasTool").GetString() == "point",
                    "single-point selection tool reaches route state and the native controller canvas");
                core.FinishCanvas(); await Until(() => window.CanvasTool == "pan", "single-point canvas exit");
                await Click(window, "tool:box"); await Until(() => window.CanvasTool == "box" && window.CanInteract, "box canvas");
                Check(core.Commands.Last(c => c.Type == "markerMapToolsUpdate").Data.GetProperty("canvasTool").GetString() == "box", "canvas mode reaches native protocol");
                for (int idle = 0; idle < 8; ++idle)
                { controller.Feed(new(false, -1, GamepadButtons.None), Environment.TickCount64); await Task.Delay(60); }
                Check(window.CanvasTool == "box" && controller.IsOpen, "disconnected samples without controller drawing preserve mouse canvas");
                core.FinishCanvas(); await Until(() => window.CanvasTool == "pan", "native completion returns to route tools");
                Check(window.Page == "route" && core.RoutePlanning.Enabled && core.RoutePlanning.SelectedCount == 3, "drawing completion keeps confirmed selection and route page");
                if (sizeIndex == 0)
                {
                    var routeDelay = new ReplyGate(); var enableDelay = new ReplyGate();
                    core.RouteDelay = routeDelay; core.CanvasEnableDelay = enableDelay;
                    int beforeInput = core.Commands.Count(c => c.Type == "markerMapToolsInput");
                    await Click(window, "tool:box"); await routeDelay.Entered;
                    await Task.Delay(280);
                    controller.Feed(new(true, 0, GamepadButtons.A), Environment.TickCount64);
                    Check(!window.CanInteract && core.Commands.Count(c => c.Type == "markerMapToolsInput") == beforeInput,
                        "delayed route command remains busy across timer ticks and rejects controller input");
                    routeDelay.Release(); await enableDelay.Entered;
                    await Task.Delay(280);
                    controller.Feed(new(true, 0, GamepadButtons.A), Environment.TickCount64);
                    Check(!window.CanInteract && core.Commands.Count(c => c.Type == "markerMapToolsInput") == beforeInput,
                        "canvas permission reply must complete before input becomes enabled");
                    int enabledAt = core.Commands.FindLastIndex(c => c.Type == "markerMapToolsUpdate" && c.Data.GetProperty("interactive").GetBoolean());
                    enableDelay.Release(); await Until(() => window.CanInteract, "canvas enabled after delayed reply");
                    await Task.Delay(240);
                    Check(!core.Commands.Skip(enabledAt + 1).Any(c => c.Type == "markerMapToolsUpdate" && !c.Data.GetProperty("interactive").GetBoolean()),
                        "no stale busy timer update disables an acknowledged canvas");
                    controller.Feed(new(true, 0, GamepadButtons.None), Environment.TickCount64); await Task.Delay(40);
                    controller.Feed(new(true, 0, GamepadButtons.A), Environment.TickCount64); await Task.Delay(40);
                    controller.Feed(new(true, 0, GamepadButtons.None), Environment.TickCount64);
                    await Until(() => window.CanvasTool == "pan", "A release after delayed canvas activation");
                    Check(core.Commands.Skip(enabledAt).Count(c => c.Type == "markerMapToolsInput") >= 3,
                        "neutral, A down and A release reach native after delayed activation");
                }
                // The collection bar is the one thing the in-game list gained: which collection the
                // player is in decides where the next save lands, so it has to be visible and
                // switchable right there.
                core.Seed(core.RoutePlanning with
                {
                    CurrentCollection = "default",
                    Collections = [ new RouteCollection { Id = "default", Name = "默认合集", RouteCount = 2, Current = true, System = true },
                                    new RouteCollection { Id = "chest", Name = "宝箱路线", RouteCount = 1 } ],
                    SavedRoutes = [ new SavedAutomaticRoute { Id = "r-1", Name = "北岸", SceneName = "瑝珑", StopCount = 3, Collection = "default" },
                                    new SavedAutomaticRoute { Id = "r-2", Name = "南岸", SceneName = "瑝珑", StopCount = 4, Collection = "default", HandDrawn = true },
                                    new SavedAutomaticRoute { Id = "r-3", Name = "宝箱巡游", SceneName = "瑝珑", StopCount = 5, Collection = "chest" } ],
                    HandDrawnPending = true, HandDrawnCount = 3, HandCanCommit = true
                });
                await Click(window, "routes"); await Until(() => window.Page == "routes", "routes page");
                await Task.Delay(150);
                var listButtons = Descendants((DependencyObject)window.Content).OfType<Button>().ToArray();
                Check(Descendants((DependencyObject)window.Content).OfType<CheckBox>().Any(b=>Equals(b.Tag,"autoRotate")),"game route list exposes collection auto rotation checkbox");
                Check(listButtons.Any(b => Equals(b.Tag, "collection:default") && Equals(b.Tag, "collection:chest") == false),
                    "the in-game list offers the default collection");
                Check(listButtons.Any(b => Equals(b.Tag, "collection:chest") && ((string)b.Content).Contains("宝箱路线")),
                    "every collection is offered by name, with its route count");
                Check(listButtons.Any(b => Equals(b.Tag, "switch:r-1")) && listButtons.Any(b => Equals(b.Tag, "switch:r-2")),
                    "the rows the current collection holds are the rows listed");
                Check(!listButtons.Any(b => Equals(b.Tag, "switch:r-3")),
                    "a route from another collection is not in this list, because saving goes to the current one");
                Check(listButtons.Any(b => b.Content is string text && text.Contains("保存到「默认合集」")),
                    "the hand-drawing save button says which collection it will save into");
                Check(listButtons.Count(b => Equals(b.Content,"修改路线"))==1&&listButtons.Single(b=>Equals(b.Content,"修改路线")).IsEnabled==false,
                    "one header editor remains disabled without a selected saved hand route");
                await (Task)typeof(MapToolsController).GetMethod("CommandAsync",Private)!.Invoke(controller,new object[]{"autoRotate"})!;
                Check(core.Commands.Any(c=>c.Type=="route:collectionAutoRotate"&&c.Data.GetProperty("collectionId").GetString()=="default"&&c.Data.GetProperty("enabled").GetBoolean()),"checkbox writes rotation preference for the displayed collection");
                await Capture(folder, $"{width}-routes-collections", window, game.Handle, Check);
                core.Commands.Clear();
                await Click(window, "collection:chest"); await Until(() => core.RoutePlanning.CurrentCollection == "chest", "collection switch");
                Check(core.Commands.Any(c => c.Type == "route:collectionCurrent" &&
                    c.Data.GetProperty("collectionId").GetString() == "chest"),
                    "picking a collection in the game is the same command the desktop page sends");
                await Task.Delay(150);
                var switched = Descendants((DependencyObject)window.Content).OfType<Button>().ToArray();
                Check(switched.Any(b => Equals(b.Tag, "switch:r-3")) && !switched.Any(b => Equals(b.Tag, "switch:r-1")),
                    "switching collections switches which routes the list shows");
                await Click(window, "page:route"); await Until(() => window.Page == "route", "back from routes");
                await Back(controller); await Until(() => window.Page == "home", "B route to home");
                Check(controller.IsOpen && window.Page == "home", "B returns route subtool to home without closing");
                await Click(window, "page:filter"); await Until(() => window.Page == "filter", "filter page");
                var filter = GetField<FilterControl>(window, "filter")!;
                ((TextBox)filter.FindName("SearchBox")).Text = "养成材料";
                await Task.Delay(100);
                Check(((GridView)filter.FindName("FilterItems")).Items.Count == 1, "Chinese search uses production TextBox and catalog");
                ((TextBox)filter.FindName("SearchBox")).Text = "";
                selection.SetEnabled(["b"], true); await Task.Delay(80);
                Check(saved["b"] && filter.Selection.Rows.Single(r => r.Id == "b").IsEnabled, "filter changes immediately share canonical selection");
                await Capture(folder, $"{width}-filter", window, game.Handle, Check);
                var bulkButton = (Button)filter.FindName("ClearResults");
                var filterScroll = (ScrollViewer)filter.FindName("FilterToolbarScroll");
                bulkButton.StartBringIntoView(new BringIntoViewOptions { AnimationDesired = false });
                await Until(() => InsideViewport(bulkButton, filterScroll), $"{width} filter toolbar finishes scrolling");
                Check(InsideViewport(bulkButton, filterScroll), $"{width} clipped filter toolbar actions scroll fully into view");
                await Capture(folder, $"{width}-filter-toolbar", window, game.Handle, Check);
                // Leave any active inner filter focus first, then B must reach home.
                for (int i = 0; i < 4 && window.Page != "home"; ++i) await Back(controller);
                await Until(() => window.Page == "home", "B filter to home");
                Check(controller.IsOpen, "B from filter retains the toolbox home");
                await Back(controller);
                await Until(() => !controller.IsOpen, "B home closes tools");
                Check(Native.Foreground == game.Handle, "B from home confirms real cross-process foreground return");
                Check(core.Commands.Any(c => c.Type == "markerMapToolsUnregister"), "closed tools unregister native input window");
            }
            // A delayed committed Register reply must not steal foreground from
            // a different test-owned surface selected while registration waited.
            await game.ActivateAsync();
            var registrationDelay = new ReplyGate(); core.RegisterDelay = registrationDelay;
            var delayedOpen = controller.OpenAsync(core.Context); await registrationDelay.Entered;
            ulong abandonedSession = core.Session;
            // The fake source is topmost; keep the independent target exposed so
            // activation is not (correctly) rejected as a covered-window fixture.
            var sourceBounds = Native.Bounds(game.Handle);
            keeper.AppWindow.Move(new PointInt32(sourceBounds.Right + 16, sourceBounds.Top));
            var moved = await GamepadWindowActivation.TryActivateAsync(keeper, game.Handle);
            log.WriteLine("THIRD-WINDOW " + moved);
            if (!moved.Success) registrationDelay.Release();
            Check(moved.Success, "test-owned third window receives foreground during registration delay");
            registrationDelay.Release(); await delayedOpen;
            await Until(() => !controller.IsOpen && core.Session == 0, "abandoned registered session is retired");
            Check(Native.Foreground == WinRT.Interop.WindowNative.GetWindowHandle(keeper) &&
                core.Commands.Any(c => c.Type == "markerMapToolsUnregister" && c.Data.GetProperty("sessionId").GetUInt64() == abandonedSession),
                "late registration unregisters its session without stealing third-window focus");

            // Hold an old unregister reply until a new tools window has an active
            // command, then prove old cleanup cannot clear the new busy state.
            await game.ActivateAsync(); await controller.OpenAsync(core.Context);
            var unregisterDelay = new ReplyGate(); core.UnregisterDelay = unregisterDelay;
            ulong oldSession = core.Session;
            var oldClose = controller.CloseAsync("test delayed unregister", false); await unregisterDelay.Entered;
            await game.ActivateAsync(); await controller.OpenAsync(core.Context);
            var newWindow = GetWindow(controller)!; ulong replacementSession = core.Session;
            await Click(newWindow, "page:route");
            var newCommandDelay = new ReplyGate(); core.RouteDelay = newCommandDelay;
            await Click(newWindow, "tool:box"); await newCommandDelay.Entered;
            unregisterDelay.Release(); await oldClose;
            Check(replacementSession > oldSession && core.Session == replacementSession && ReferenceEquals(GetWindow(controller), newWindow) && !newWindow.CanInteract,
                "old unregister reply preserves replacement session and its pending-command busy state");
            newCommandDelay.Release(); await Until(() => newWindow.CanInteract && newWindow.CanvasTool == "box", "new command survives retired reply");
            await controller.CloseAsync("race cleanup", true);

            await game.ActivateAsync(); await controller.OpenAsync(core.Context);
            Check(controller.IsOpen, "tools can reopen after close without restarting process");
            core.SetConnected(false);
            await Until(() => !controller.IsOpen, "core stop closes tools");
            Check(Native.Foreground == game.Handle, "core stop returns focus to game");
            core.SetConnected(true); await game.ActivateAsync(); await controller.OpenAsync(core.Context);
            Check(controller.IsOpen && GetWindow(controller)!.CanInteract, "stop/start opens a fresh tools session");
            var handoffWindow = GetWindow(controller)!;
            using (var lease = controller.AcquireHandoff(handoffWindow.Handle))
            {
                Check(lease is not null, "tools provides a verified guide handoff lease");
                await Task.Delay(5200);
                Check(controller.IsOpen && Native.Foreground == handoffWindow.Handle, "guide handoff source survives beyond five seconds until acknowledged");
            }
            await Until(() => !controller.IsOpen, "cancelled guide handoff returns game");
            Check(Native.Foreground == game.Handle, "final teardown confirms foreground return");
            log.WriteLine($"ALL {checks} CHECKS PASSED");
            File.WriteAllText(Path.Combine(AppContext.BaseDirectory, "latest-results.txt"), folder);
            Environment.ExitCode = 0;
        }
        catch (Exception error) { log.WriteLine("FAIL " + error); Environment.ExitCode = 1; }
        finally { keeper.Close(); Exit(); }
    }
    private async Task RunEnemyFilterAsync(string mapRoot)
    {
        string folder = Path.Combine(AppContext.BaseDirectory, "enemy-filter");
        Directory.CreateDirectory(folder);
        using var log = new StreamWriter(Path.Combine(folder,"results.log")) { AutoFlush=true };
        void Check(bool ok,string label)
        {
            if (!ok) throw new InvalidOperationException(label);
            log.WriteLine("PASS " + label);
        }
        Window? window=null;
        try
        {
            using var raw=System.Text.Json.JsonDocument.Parse(File.ReadAllText(Path.Combine(mapRoot,"filter-items.json")));
            var available=raw.RootElement.EnumerateObject().SelectMany(c=>c.Value.EnumerateObject()
                .Select(i=>new MapFilterSourceItem(i.Name,i.Name,c.Name))).ToArray();
            var catalog=MapFilterCatalog.Load(available,mapRoot,mapRoot);
            HashSet<string> saved=[];
            using var filters=new FilterSelectionService(catalog,new Dictionary<string,bool>(),(ids,enable)=>{
                if (enable) saved.UnionWith(ids); else saved.ExceptWith(ids);
                return (true,"");
            },(_,_)=>Task.FromResult(true));
            var control=new FilterControl(filters);
            window=new Window { Content=control };
            window.AppWindow.Resize(new SizeInt32(1150,780));
            window.Activate();
            await Task.Delay(400);
            T Named<T>(string key) where T:class => (T)control.FindName(key);
            var picker=Named<ComboBox>("CategoryPicker");
            var entry=Named<Button>("EnemyEntry");
            var grid=Named<GridView>("FilterItems");
            var overlay=Named<Grid>("EnemyOverlay");
            var buttons=GetField<List<Microsoft.UI.Xaml.Controls.Primitives.ToggleButton>>(control,"enemyButtons")!;
            void Click(string key) => ((IInvokeProvider)new ButtonAutomationPeer(Named<Button>(key))
                .GetPattern(PatternInterface.Invoke)).Invoke();
            void Toggle(string key)
            {
                var button=buttons.Single(b=>((EnemyOption)b.Tag).Key==key);
                typeof(FilterControl).GetMethod("ToggleEnemy",Private)!.Invoke(control,[button]);
            }
            void Pick(string key)=>picker.SelectedItem=picker.Items.Cast<FilterControl.CategoryChoice>().Single(c=>c.Key==key);
            Check(entry.Visibility==Visibility.Collapsed,"entry initially hidden");
            Pick(EnemyFilter.CategoryKey);
            await Task.Delay(120);
            int total=grid.Items.Count;
            Check(total>0 && entry.Visibility==Visibility.Visible,"entry in enemy category");
            Click("EnemyEntry");
            await Task.Delay(300);
            Check(overlay.Visibility==Visibility.Visible && buttons.Count==catalog.EnemyOptions.Count,"open desktop panel");
            int FirstRowSize() => buttons.TakeWhile(b=>Math.Abs(b.TransformToVisual(buttons[0]).TransformPoint(default).Y)<1).Count();
            Check(FirstRowSize()==3,"desktop first row displays three options");
            Toggle("Set:1"); Toggle("Cost:3"); Toggle("Material:41100024");
            await Task.Delay(180);
            async Task CaptureControl(string name)
            {
                var bitmap=new Microsoft.UI.Xaml.Media.Imaging.RenderTargetBitmap();
                await bitmap.RenderAsync(control);
                byte[] pixels=(await bitmap.GetPixelsAsync()).ToArray();
                using var file=File.Create(Path.Combine(folder,name+".png"));
                using var stream=file.AsRandomAccessStream();
                var encoder=await BitmapEncoder.CreateAsync(BitmapEncoder.PngEncoderId,stream);
                encoder.SetPixelData(BitmapPixelFormat.Bgra8,BitmapAlphaMode.Premultiplied,
                    (uint)bitmap.PixelWidth,(uint)bitmap.PixelHeight,96,96,pixels);
                await encoder.FlushAsync();
            }
            await CaptureControl("desktop");
            Click("EnemyApply");
            await Task.Delay(150);
            int count=grid.Items.Count;
            Check(count>0 && count<total && saved.Count==0 && overlay.Visibility==Visibility.Collapsed,"apply intersects without saving");
            Click("SelectResults");
            await Task.Delay(100);
            Check(saved.Count==count && grid.Items.Cast<FilterSelectionRow>().All(r=>saved.Contains(r.Id)),"bulk selects just the filtered items");
            Pick("all");
            Check(grid.Items.Count>total && entry.Visibility==Visibility.Collapsed,"other categories ignore enemy filters");
            Pick(EnemyFilter.CategoryKey);
            Check(grid.Items.Count==count,"restore applied filters");
            control.CompactMode=true;
            control.Width=300;
            await Task.Delay(150);
            Click("EnemyEntry");
            await Task.Delay(200);
            var panel=Named<Border>("EnemyPanel");
            Check(panel.ActualWidth is >260 and <=300 && buttons.All(b=>b.ActualWidth>0 && b.ActualWidth<=135),"compact panel uses two columns");
            Check(FirstRowSize()==2,"compact first row displays two options");
            await CaptureControl("compact");
            Click("EnemyReset"); await Task.Delay(80);
            Check(control.HandleGamepad(GamepadAction.Back) && grid.Items.Count==count,"back abandons draft reset");
            Click("EnemyEntry"); await Task.Delay(80);
            Click("EnemyReset"); await Task.Delay(80);
            Click("EnemyApply"); await Task.Delay(80);
            Check(grid.Items.Count==total && saved.Count==count,"reset preserves saved enemy types");
            control.FormatGamepadButtons = s=>GamepadLabels.Format(s,GamepadButtonLayout.PlayStation);
            Click("EnemyEntry"); await Task.Delay(150);
            Check(Named<TextBlock>("ResetGlyph").Text=="□" && Named<TextBlock>("ApplyGlyph").Text=="△",
                "PS shortcut badges use square and triangle");
            Toggle("Cost:3");
            control.SetEnemyPadFeedback(new(EnemyPadPhase.HoldingReset,0.55));
            await Task.Delay(100);
            Check(Named<Grid>("ResetTrack").Visibility==Visibility.Visible &&
                Math.Abs(Named<ScaleTransform>("ResetScale").ScaleX-0.55)<0.001, "reset track follows the controller hold");
            await CaptureControl("compact-ps-hold");
            Check(control.HandleGamepad(GamepadAction.ResetEnemyFilters) && control.EditingEnemy &&
                GetField<EnemyFilter>(control,"enemyDraft")!.Count==0 && saved.Count==count,
                "reset from the first option clears only the open draft");
            control.SetEnemyPadFeedback(new(EnemyPadPhase.ResetDone));
            Check(Named<TextBlock>("ResetGlyph").Text=="✓","reset completion gets a checkmark");
            Toggle("Cost:1");
            control.SetEnemyPadFeedback(new(EnemyPadPhase.PressingApply));
            Check(control.HandleGamepad(GamepadAction.ApplyEnemyFilters) && !control.EditingEnemy &&
                grid.Items.Count>0 && grid.Items.Count<total && saved.Count==count, "apply shortcut returns to results without changing map selection");
            control.SetEnemyPadFeedback(new(EnemyPadPhase.Applied));
            Check(Named<TextBlock>("EnemyLabel").Text=="已应用","the entry acknowledges apply");
            control.SetEnemyPadFeedback(default);
            control.FormatGamepadButtons = s=>s;
            control.Width=850;
            await Task.Delay(100);
            Click("EnemyEntry"); await Task.Delay(150);
            Check(Named<TextBlock>("ResetGlyph").Text=="X" && Named<TextBlock>("ApplyGlyph").Text=="Y",
                "X and Y badges return after switching to Xbox");
            control.SetEnemyPadFeedback(new(EnemyPadPhase.HoldingReset,0.64));
            await Task.Delay(100);
            await CaptureControl("xbox-hold");
            Environment.ExitCode=0;
        }
        catch(Exception error) { log.WriteLine("FAIL "+error); Environment.ExitCode=1; }
        finally { window?.Close(); Exit(); }
    }
    private async Task RunFilterBulkAsync()
    {
        string folder=Path.Combine(AppContext.BaseDirectory,"filter-bulk-"+DateTime.Now.ToString("yyyyMMdd-HHmmss"));Directory.CreateDirectory(folder);
        using var log=new StreamWriter(Path.Combine(folder,"results.log")){AutoFlush=true};Window? view=null;
        void Check(bool ok,string message){if(!ok)throw new Exception(message);log.WriteLine("PASS "+message);}
        try {
            var catalog=MapFilterCatalog.Load(new[]{new MapFilterSourceItem("a","A","collect"),new("b","B","collect"),new("c","C","collect")},folder);
            var saved=new Dictionary<string,bool>{{"a",true},{"b",true},{"c",false}};bool reject=false;
            using var filters=new FilterSelectionService(catalog,saved,(ids,enabled)=>{if(reject)return(false,"fixture failure");foreach(var id in ids)saved[id]=enabled;return (true,"");},(_,_)=>Task.FromResult(true));filters.SetConnected(true);
            var control=new FilterControl(filters){CompactMode=true};view=new Window{Content=control};view.AppWindow.Resize(new SizeInt32(1000,520));view.Activate();await Task.Delay(500);
            Check(Boxes().Count==3,"three realized filter checkboxes");
            // A pointer click runs Item_Click even when the saved value already agrees.
            foreach(var box in Boxes()) typeof(FilterControl).GetMethod("Item_Click",Private)!.Invoke(control,[box,new RoutedEventArgs()]);
            Invoke("取消当前结果");await Task.Delay(100);
            Check(saved.Values.All(v=>!v),"clear results persists deselection");
            Check(Boxes().All(b=>b.IsChecked==false),"clear results unchecks realized boxes without changing rows");
            Invoke("全选当前结果");await Task.Delay(100);
            Check(Boxes().All(b=>b.IsChecked==true),"select results checks realized boxes");
            reject=true;Invoke("取消当前结果");await Task.Delay(100);
            Check(Boxes().All(b=>b.IsChecked==true)&&saved.Values.All(v=>v),"failed save preserves checked boxes and persisted selection");
            reject=false;filters.SetEnabled(["a"],false);await Task.Delay(100);
            Check(Boxes().Single(b=>((FilterSelectionRow)b.Tag).Id=="a").IsChecked==false,"external selection change updates realized checkbox");
            // Constrain the production control in DIPs, independently of the desktop DPI.
            foreach (double width in new[] { 160d, 300d, 390d, 480d, 519d, 520d, 900d })
            {
                control.Width = width;
                control.HorizontalAlignment = HorizontalAlignment.Left;
                await Task.Delay(120);
                foreach (string name in new[] { "SearchBox", "CategoryPicker", "PresetPicker", "SelectedOnly" })
                {
                    var element = (FrameworkElement)control.FindName(name);
                    // The preset is normally shown after selecting a character/weapon category.
                    if (name == "PresetPicker") { element.Visibility = Visibility.Visible; await Task.Delay(80); }
                    var bounds = element.TransformToVisual(control).TransformBounds(new Windows.Foundation.Rect(0, 0, element.ActualWidth, element.ActualHeight));
                    Check(bounds.Left >= -1 && bounds.Right <= control.ActualWidth + 1,
                        $"{width} DIP: {name} remains horizontally reachable ({bounds.Left:F0}..{bounds.Right:F0})");
                }
            }
            log.WriteLine("ALL FILTER BULK CHECKS PASSED");Environment.ExitCode=0;
            List<CheckBox> Boxes()=>Descendants(control).OfType<CheckBox>().Where(b=>b.Tag is FilterSelectionRow).ToList();
            void Invoke(string label){var button=Descendants(control).OfType<Button>().Single(b=>Equals(b.Content,label));((IInvokeProvider)new ButtonAutomationPeer(button).GetPattern(PatternInterface.Invoke)).Invoke();}
        }catch(Exception ex){log.WriteLine("FAIL "+ex);Environment.ExitCode=1;}finally{view?.Close();Exit();}
    }
    private async Task RunRouteControlsAsync()
    {
        string folder=Path.Combine(AppContext.BaseDirectory,"route-controls-"+DateTime.Now.ToString("yyyyMMdd-HHmmss"));Directory.CreateDirectory(folder);
        using var log=new StreamWriter(Path.Combine(folder,"results.log")){AutoFlush=true};int checks=0;MapToolsWindow? view=null;
        void Check(bool condition,string message){if(!condition)throw new Exception(message);++checks;log.WriteLine("PASS "+message);}
        try {
            RouteFilterSnapshot.Path=Path.Combine(folder,"loan.json");
            var catalog=MapFilterCatalog.Load(new[]{new MapFilterSourceItem("a","A","collect"),new("b","B","collect"),new("c","C","collect")},folder);
            var saved=new Dictionary<string,bool>{{"a",true},{"b",false},{"c",true}};
            using var filters=new FilterSelectionService(catalog,saved,(ids,enabled)=>{foreach(var id in ids)saved[id]=enabled;return (true,"");},(_,_)=>Task.FromResult(true));filters.SetConnected(true);
            var core=new CoreHostService();using var controller=new MapToolsController(core,new MarkerGuideCoordinator(),filters);
            var state=new RoutePlanningState { ProfileId="fixture",NavigationStatus="navigating",Active=new(){Id="a-route",Name="A",Stops=[new(){NameId="a"}]} };
            core.Seed(state);Check(saved["a"]&&!saved["b"]&&!saved["c"],"route event narrows filters without opening game tools");
            core.Seed(state with { Active=state.Active! with {Id="b-route",Stops=[new(){NameId="b"}]} });
            Check(!saved["a"]&&saved["b"]&&!saved["c"],"rotation event updates route filter");
            Check(RouteFilterSnapshot.Load() is { } loan&&loan.RouteId=="b-route"&&loan.Enabled["a"]&&loan.Enabled["c"]&&!loan.Enabled["b"],"rotation preserves original filter snapshot and updates ownership");
            core.Seed(state with { Active=state.Active! with {Id="free-route",Stops=[new(){StopKind="free"}]} });
            Check(saved["a"]&&!saved["b"]&&saved["c"]&&controller.RouteFilterActive,"free-only successor restores original map while retaining session snapshot");
            core.Seed(state with { Active=state.Active! with {Id="unfiltered-route",FilterByRoute=false} });
            Check(saved["a"]&&!saved["b"]&&saved["c"],"route filter setting is respected during rotation");
            core.Seed(state with {NavigationStatus="finished"});Check(RouteFilterSnapshot.Load() is null&&!controller.RouteFilterActive&&saved["a"]&&saved["c"],"natural route end restores and retires original filter loan");
            var commands=new List<string>();view=new MapToolsWindow(filters,core,key=>{commands.Add(key);return Task.CompletedTask;},"routes");view.AppWindow.Resize(new SizeInt32(800,900));view.Activate();
            state=new() {ProfileId="fixture",CurrentCollection="default",Collections=[new(){Id="default",Current=true,AutoRotate=true}],SavedRoutes=[new(){Id="hand",HandDrawn=true},new(){Id="auto"}]};
            view.RenderRoutes(state);await Task.Delay(150);
            var buttons=Descendants((DependencyObject)view.Content).OfType<Button>().ToArray();
            var edit=buttons.Single(b=>Equals(b.Content,"修改路线"));
            Check(!edit.IsEnabled,"header editor is disabled without a selected route");
            var header=GetField<WrapPanel>(view,"routesHeader")!;
            Check(header.Children.Contains(edit)&&header.Children.IndexOf(edit)==header.Children.IndexOf(header.Children.OfType<Button>().Single(b=>Equals(b.Tag,"page:route")))+1,"editor sits immediately after return-to-planning in the header");
            view.RenderRoutes(state with {CurrentRoute=new(){Id="auto"}});
            Check(!Descendants((DependencyObject)view.Content).OfType<Button>().Single(b=>Equals(b.Content,"修改路线")).IsEnabled,"selected automatic route cannot be edited");
            view.RenderRoutes(state with {CurrentRoute=new(){Id="mixed",RefreshableCount=2},CurrentRouteIsPreview=false});
            Check(Descendants((DependencyObject)view.Content).OfType<Button>().Single(b=>Equals(b.Content,"重置完成状态")).IsEnabled,"mixed automatic route enables daily reset");
            view.RenderRoutes(state with {CurrentRoute=new(){Id="collectible",RefreshableCount=0},CurrentRouteIsPreview=false});
            Check(!Descendants((DependencyObject)view.Content).OfType<Button>().Single(b=>Equals(b.Content,"重置完成状态")).IsEnabled,"collectible-only route disables daily reset");
            view.RenderRoutes(state with {CurrentRoute=new(){Id="preview",RefreshableCount=2},CurrentRouteIsPreview=true});
            Check(!Descendants((DependencyObject)view.Content).OfType<Button>().Single(b=>Equals(b.Content,"重置完成状态")).IsEnabled,"unsaved preview cannot reset completion");
            view.RenderRoutes(state with {CurrentRoute=new(){Id="hand"},CurrentRouteIsPreview=true});
            Check(!Descendants((DependencyObject)view.Content).OfType<Button>().Single(b=>Equals(b.Content,"修改路线")).IsEnabled,"preview route cannot be edited");
            state=state with {CurrentRoute=new(){Id="hand"}};
            view.RenderRoutes(state);await Task.Delay(50);
            edit=Descendants((DependencyObject)view.Content).OfType<Button>().Single(b=>Equals(b.Content,"修改路线"));
            Check(edit.IsEnabled&&Equals(edit.Tag,"edit:hand"),"selected saved hand route enables header editor");
            Check(GetField<WrapPanel>(view,"routesHeader")!.Children.Contains(edit)&&GetField<List<(Button Row,SavedAutomaticRoute Route)>>(view,"savedRows")!.Count==2,"saved rows contain no individual edit buttons");
            ((IInvokeProvider)new ButtonAutomationPeer(edit).GetPattern(PatternInterface.Invoke)).Invoke();await Task.Delay(50);
            Check(commands.Contains("edit:hand"),"header editor invokes the selected route action");
            view.RenderRoutes(state with {CurrentRoute=new(){Id="other-hand"},SavedRoutes=[..state.SavedRoutes,new(){Id="other-hand",HandDrawn=true}]});
            edit=Descendants((DependencyObject)view.Content).OfType<Button>().Single(b=>Equals(b.Content,"修改路线"));
            ((IInvokeProvider)new ButtonAutomationPeer(edit).GetPattern(PatternInterface.Invoke)).Invoke();await Task.Delay(50);
            Check(commands.Contains("edit:other-hand"),"header editor follows changes to the current route");
            view.RenderRoutes(state with {SavedRoutes=[new(){Id="hand",HandDrawn=true,Corrupt=true}]});
            Check(!Descendants((DependencyObject)view.Content).OfType<Button>().Single(b=>Equals(b.Content,"修改路线")).IsEnabled,"corrupt current route cannot be edited");
            var rotate=Descendants((DependencyObject)view.Content).OfType<CheckBox>().Single(b=>Equals(b.Tag,"autoRotate"));Check(rotate.IsChecked==true,"auto rotation checkbox renders persisted collection setting");
            view.RenderRoutes(state with {HandDrawnPending=true,HandEditingRouteId="hand",HandEditingRouteName="Original",HandCanCommit=false});
            buttons=Descendants((DependencyObject)view.Content).OfType<Button>().ToArray();Check(buttons.Single(b=>Equals(b.Tag,"handCommit")).IsEnabled==false,"disconnected editor cannot save from route list");
            Check(buttons.Single(b=>Equals(b.Tag,"edit:hand")).IsEnabled==false,"existing draft prevents overwriting with another editor");
            Check(GetField<TextBox>(view,"routesName") is {IsReadOnly:true,Text:"Original"},"editing preserves original saved route name");
            view.RenderRoutes(state with {HandDrawnActive=true,HandCanUndo=true,HandDrawnCount=0});
            Check(Descendants((DependencyObject)view.Content).OfType<Button>().Single(b=>Equals(b.Tag,"handUndo")).IsEnabled,"undo remains available after removing the last canvas node");
            var farmDialog=view.CreateHandFarmDialog();
            Check(farmDialog.Title is string prompt&&prompt.Contains("此路线")&&farmDialog.PrimaryButtonText=="开启并绘制"&&
                farmDialog.SecondaryButtonText=="不开启并绘制"&&farmDialog.CloseButtonText=="取消","daily hand route asks for an explicit per-route farm choice");
            Check(farmDialog.Content is TextBlock explanation&&explanation.FontSize==14&&explanation.Text.Contains("当前目标")&&
                explanation.Text.Contains("不会代替游戏内"),"farm prompt explains automatic completion and its gameplay limit in small text");
            view.SetBusy(true);
            foreach(var expected in new[]{ContentDialogResult.Primary,ContentDialogResult.Secondary,ContentDialogResult.None}) {
                var pendingChoice=view.ShowHandFarmDialogAsync();await Task.Delay(150);
                Check(view.HandFarmDialogOpen,"farm confirmation owns input while the route command is busy");
                if(expected==ContentDialogResult.None)view.HandleHandFarmGamepad(GamepadAction.Back);
                else {
                    if(expected==ContentDialogResult.Secondary)view.HandleHandFarmGamepad(GamepadAction.Right);
                    view.HandleHandFarmGamepad(GamepadAction.Accept);
                }
                Check(await Task.WhenAny(pendingChoice,Task.Delay(2000))==pendingChoice&&await pendingChoice==expected,
                    "gamepad can select farm dialog result "+expected);
            }
            foreach(var accept in new[]{false,true}) {
                var pendingReset=view.ShowResetDailyDialogAsync(new(){Id="mixed",Name="Mixed",RefreshableCount=7,ResetGroups=[new(){Name="先锋幼岩",Count=2},new(){Name="1C",Count=1},new(){Name="3C",Count=1},new(){Name="怪",Count=1},new(){Name="其它",Count=2}]});await Task.Delay(150);
                Check(view.HandFarmDialogOpen,"daily reset confirmation owns input");
                var resetDialog=GetField<ContentDialog>(view,"handFarmDialog");
                Check(resetDialog.Title is string resetTitle&&resetTitle=="重置点位完成状态？"&&resetDialog.Content is TextBlock resetText&&
                    resetText.Text.Contains("范围包含当前路线中的：2 个先锋幼岩、1 个1C、1 个3C、1 个怪、2 个其它。")&&
                    !resetText.Text.Contains("收集物")&&!resetText.Text.Contains("共用"),"reset prompt shows grouped scope without category or shared-route explanation");
                if(accept)view.HandleHandFarmGamepad(GamepadAction.Left);
                view.HandleHandFarmGamepad(GamepadAction.Accept);
                Check(await Task.WhenAny(pendingReset,Task.Delay(2000))==pendingReset&&await pendingReset==(accept?ContentDialogResult.Primary:ContentDialogResult.None),
                    "daily reset defaults to cancel and gamepad explicitly confirms: "+accept);
            }
            view.SetBusy(false);
            view.FocusCurrent();Check(true,"checkbox participates in navigation without button casts");
            log.WriteLine($"ALL {checks} ROUTE CONTROL CHECKS PASSED");Environment.ExitCode=0;
        }catch(Exception error){log.WriteLine("FAIL "+error);Environment.ExitCode=1;}
        finally{view?.Close();Exit();}
    }
    private static MapToolsWindow? GetWindow(MapToolsController controller) => GetField<MapToolsWindow>(controller, "window");
    private static T? GetField<T>(object source, string name) where T : class => source.GetType().GetField(name, Private)?.GetValue(source) as T;
    private static bool InsideViewport(FrameworkElement element, ScrollViewer viewport)
    {
        var position = element.TransformToVisual(viewport).TransformPoint(new(0, 0));
        return element.ActualHeight > 0 && position.Y >= -2 && position.Y + element.ActualHeight <= viewport.ActualHeight + 2;
    }
    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        yield return root;
        for (int i = 0; i < VisualTreeHelper.GetChildrenCount(root); ++i)
            foreach (var child in Descendants(VisualTreeHelper.GetChild(root, i))) yield return child;
    }
    private static async Task Click(MapToolsWindow window, string key)
    {
        await Until(() => window.CanInteract, "window interaction ready");
        var button = Descendants((DependencyObject)window.Content).OfType<Button>().First(b => b.Tag as string == key && b.IsEnabled);
        button.StartBringIntoView(); await Task.Delay(30);
        ((IInvokeProvider)new ButtonAutomationPeer(button).GetPattern(PatternInterface.Invoke)).Invoke();
        await Task.Delay(90);
    }
    private static async Task Back(MapToolsController controller)
    {
        controller.Feed(new(true, 0, GamepadButtons.None), Environment.TickCount64); await Task.Delay(25);
        controller.Feed(new(true, 0, GamepadButtons.B), Environment.TickCount64); await Task.Delay(25);
        controller.Feed(new(true, 0, GamepadButtons.None), Environment.TickCount64); await Task.Delay(120);
    }
    internal static async Task Until(Func<bool> condition, string message)
    {
        long began = Environment.TickCount64;
        while (!condition()) { if (Environment.TickCount64 - began > 7000) throw new TimeoutException(message); await Task.Delay(20); }
    }
    private static async Task Capture(string folder, string name, MapToolsWindow window, nint game, Action<bool, string> check)
    {
        await Task.Delay(180);
        var pixels = await Native.CaptureAsync(window.Handle, Path.Combine(folder, name + "-tools.png"));
        var bounds = Native.Bounds(window.Handle);
        int bright = 0, count = 0, width = bounds.Right - bounds.Left;
        for (int y = 0; y < Math.Min(3, bounds.Bottom - bounds.Top); ++y)
            for (int x = 30; x < width - 30; ++x) { int p = (y * width + x) * 4; ++count; if (pixels[p] > 235 && pixels[p + 1] > 235 && pixels[p + 2] > 235) ++bright; }
        check(count > 0 && bright < count * .2, name + " has no white native title/resize strip");
        await Native.CaptureAsync(game, Path.Combine(folder, name + "-game.png"));
    }
}
