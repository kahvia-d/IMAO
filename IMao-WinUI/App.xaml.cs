using IMao_WinUI.Activation;
using IMao_WinUI.Contracts.Services;
using IMao_WinUI.Core.Contracts.Services;
using IMao_WinUI.Core.Services;
using IMao_WinUI.Helpers;
using IMao_WinUI.Models;
using IMao_WinUI.Services;
using IMao_WinUI.ViewModels;
using IMao_WinUI.Views;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.Hosting;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using System.ComponentModel;
using IMao_WinUI.Core.Updates;
using System.Diagnostics;
using System.Text.Json;

namespace IMao_WinUI;

// To learn more about WinUI 3, see https://docs.microsoft.com/windows/apps/winui/winui3/.
public partial class App : Application
{
    private FileStream? programLease;
    private LauncherMigration? launcherMigration;
    private bool closing, closeApproved;
    private MainWindowTray? tray;
    private bool handlingWindowClose;
    private bool programHealthy = !ProgramLaunchSession.IsManaged || Program.Resume is not null;
    private int trayGeneration;
    private Task? syncStartup;
    private readonly CancellationTokenSource startupCancellation = new();
    // Reading an App static during construction would also create MainWindow before the host is ready.
    private readonly PerformanceMemoryDiagnostics? memoryTrace;
    public static bool ResourcesInitialized { get; private set; }
    public static bool RuntimeServicesInitialized { get; private set; }
    // The .NET Generic Host provides dependency injection, configuration, logging, and other services.
    // https://docs.microsoft.com/dotnet/core/extensions/generic-host
    // https://docs.microsoft.com/dotnet/core/extensions/dependency-injection
    // https://docs.microsoft.com/dotnet/core/extensions/configuration
    // https://docs.microsoft.com/dotnet/core/extensions/logging
    public IHost Host
    {
        get;
    }

    public static T GetService<T>()
        where T : class
    {
        if ((App.Current as App)!.Host.Services.GetService(typeof(T)) is not T service)
        {
            throw new ArgumentException($"{typeof(T)} needs to be registered in ConfigureServices within App.xaml.cs.");
        }

        return service;
    }

    public static WindowEx MainWindow { get; } = new MainWindow();

    public static UIElement? AppTitlebar { get; set; }

    public App()
    {
        // Step markers, not decoration: this constructor runs before the window, before the health report
        // and before anything can be shown, and its failures used to leave no trace at all. Written through
        // StartupLog so that recording a step can never initialize App's own statics and become the failure.
        StartupLog.Write("app-ctor-enter");
        if (Environment.GetEnvironmentVariable("IMAO_MEMORY_DIAGNOSTICS") == "1")
        {
            memoryTrace = PerformanceMemoryDiagnostics.Start("1", Path.Combine(UserDataPaths.Root, "Diagnostics", "Memory"), StartupLog.Write);
            if (memoryTrace != null) StartupLog.Write("memory-started session=" + Path.GetFileName(memoryTrace.DirectoryPath));
        }
        InitializeComponent();
        Host = Microsoft.Extensions.Hosting.Host.
        CreateDefaultBuilder().
        UseContentRoot(AppContext.BaseDirectory).
        ConfigureServices((context, services) =>
        {
            // Default Activation Handler
            services.AddTransient<ActivationHandler<LaunchActivatedEventArgs>, DefaultActivationHandler>();

            // Services
            services.AddSingleton<ILocalSettingsService, LocalSettingsService>();
            services.AddSingleton<IThemeSelectorService, ThemeSelectorService>();
            services.AddSingleton<CoreHostService>();
            services.AddSingleton<KuroWebDavCredentialSyncService>();
            services.AddSingleton<KuroProgressSyncService>();
            services.AddSingleton<KuroAutoSyncService>();
            services.AddSingleton<ResourceSnapshotService>(_ => ResourceUpdateBootstrap.CreateSnapshots());
            services.AddSingleton(_ => new MirrorChyanCredentialVault(UserDataPaths.Root));
            services.AddSingleton<UpdateService>(provider => ResourceUpdateBootstrap.CreateUpdater(
                provider.GetRequiredService<ResourceSnapshotService>(), provider.GetRequiredService<MirrorChyanCredentialVault>()));
            services.AddSingleton<UpdateUiController>();
            services.AddSingleton<MarkerDetailService>();
            services.AddSingleton<MarkerGuideCoordinator>();
            services.AddSingleton<FilterSelectionService>();
            services.AddSingleton<MapToolsController>();
            services.AddSingleton<IMapToolsController>(provider => provider.GetRequiredService<MapToolsController>());
            services.AddSingleton<GamepadInputService>();
            services.AddSingleton<ExplorationHotkeyService>();
            services.AddTransient<INavigationViewService, NavigationViewService>();

            services.AddSingleton<IActivationService, ActivationService>();
            services.AddSingleton<IPageService, PageService>();
            services.AddSingleton<INavigationService, NavigationService>();

            // Core Services
            services.AddSingleton<IFileService, FileService>();

            // Views and ViewModels
            services.AddTransient<SettingsViewModel>();
            services.AddTransient<SettingsPage>();
            services.AddTransient<FilterViewModel>();
            services.AddTransient<FilterPage>();
            services.AddTransient<FunctionViewModel>();
            services.AddTransient<FunctionPage>();
            services.AddTransient<StartViewModel>();
            services.AddTransient<StartPage>();
            services.AddTransient<DiagnosticsViewModel>();
            services.AddTransient<DiagnosticsPage>();
            services.AddTransient<UsageGuideViewModel>();
            services.AddTransient<UsageGuidePage>();
            services.AddTransient<ShellPage>();
            services.AddTransient<ShellViewModel>();

            // Configuration
            services.Configure<LocalSettingsOptions>(context.Configuration.GetSection(nameof(LocalSettingsOptions)));
        }).
        Build();

        StartupLog.Write("app-host-ready");

        UnhandledException += App_UnhandledException;
    }

    private void App_UnhandledException(object sender, Microsoft.UI.Xaml.UnhandledExceptionEventArgs e)
    {
        // An unhandled XAML exception kills the process with 0xc000027b and leaves nothing behind, which is
        // exactly what makes "it just closes" impossible to diagnose. Record it, then let it fail: silently
        // continuing from a broken visual tree is worse than stopping.
        Trace("unhandled-exception " + e.Message + Environment.NewLine + e.Exception);
    }

    protected async override void OnLaunched(LaunchActivatedEventArgs args)
    {
        // The last marker before the first one that can be lost: everything above this line ran without
        // recording anything, so its absence in startup.log is itself the diagnosis.
        StartupLog.Write($"on-launched base={AppContext.BaseDirectory}");
        var installRoot = ProgramUpdateStore.FindInstallRoot(AppContext.BaseDirectory);
        var launcher = Path.Combine(installRoot, "IMao-Launcher.exe");
        if (File.Exists(launcher) && !ProgramLaunchSession.IsManaged)
        {
            try { Process.Start(new ProcessStartInfo(launcher) { UseShellExecute = true, WorkingDirectory = installRoot }); }
            catch (Exception error) { MainWindow.Content = new TextBlock { Text = (UiLanguage.English ? "Could not start the updater. " : "无法启动程序更新器：") + error.Message, Margin = new Thickness(32) }; MainWindow.Activate(); return; }
            MainWindow.Close(); Exit(); return;
        }
        base.OnLaunched(args);

        var startupTimer = Stopwatch.StartNew();
        var preparationView = new StartupPreparationView();
        MainWindow.Content = preparationView;
        preparationView.AttachTitleBar(MainWindow);
        AppTitlebar = preparationView.TitleBar;
        MainWindow.Closed += (_, _) => startupCancellation.Cancel();
        MainWindow.AppWindow.Closing += (_, _) =>
        {
            // Before resources are published there is nothing to shut down. In particular, do not
            // resolve CoreHostService just to close: its constructor captures the resource session.
            if (!RuntimeServicesInitialized) { closing = true; startupCancellation.Cancel(); }
        };
        bool requestedByGame = Program.Resume is { Show: false };
        if (!requestedByGame) MainWindow.Activate();
        Trace($"startup-window-activated elapsedMs={startupTimer.ElapsedMilliseconds}");
        try
        {
            if (ProgramLaunchSession.IsManaged)
            {
                try
                {
                    launcherMigration = await LauncherMigration.PrepareAsync(AppContext.BaseDirectory, startupCancellation.Token);
                    if (launcherMigration != null) MainWindow.Closed += (_, _) => launcherMigration.Dispose();
                }
                catch (Exception error) { Trace("launcher-migration-unavailable " + error); }
                programLease = ProgramLauncher.AcquireChildLease(installRoot);
            }
            var resourceTimer = new Stopwatch();
            var snapshots = await StartupPreparation.RunAsync(async () =>
            {
                if (!requestedByGame) await preparationView.WaitForFirstFrameAsync(startupCancellation.Token);
                Trace($"startup-first-frame elapsedMs={startupTimer.ElapsedMilliseconds}");
            }, async ct =>
            {
                resourceTimer.Start();
                Trace($"resource-init-start root={installRoot}");
                var ready = Host.Services.GetRequiredService<ResourceSnapshotService>();
                if (Program.Resume is { } existing)
                    await ready.ResumeAsync(existing.Snapshot, ct).ConfigureAwait(false);
                else await ready.InitializeAsync(ct).ConfigureAwait(false);
                return ready;
            }, startupCancellation.Token);
            ResourceSessionPaths.Initialize(snapshots);
            ResourcesInitialized = true;
            memoryTrace?.Mark("ui-resources-ready");
            Trace($"resource-init-done elapsedMs={resourceTimer.ElapsedMilliseconds} startupElapsedMs={startupTimer.ElapsedMilliseconds} snapshot={snapshots.Current.SnapshotId} "
                + $"packages={snapshots.CurrentRuntimeSnapshot.Packages.Count} pending={snapshots.HasPending} notice={snapshots.LastNotice}");
        }
        catch (OperationCanceledException) when (startupCancellation.IsCancellationRequested)
        {
            Trace("startup-cancelled-before-resources-ready");
            return;
        }
        catch (Exception error)
        {
            Trace("resource-init-failed " + error);
            if (!startupCancellation.IsCancellationRequested)
            {
                preparationView.ShowFailure(error);
                if (requestedByGame) MainWindow.Activate();
            }
            return;
        }
        try
        {
            // No notification registration here, on purpose. This program never shows one, Microsoft documents
            // app notifications as unsupported for elevated processes - this manifest requires admin - and an
            // unpackaged self-contained app needs the Windows App Runtime Main/Singleton packages for them. On
            // 2026-10-12 a machine that had never held those packages turned the single registration call into
            // a stowed exception that killed the process before any window or log could exist, in every
            // released version. The scaffolding is gone rather than guarded: nothing ever used it.
            _ = GetService<MarkerGuideCoordinator>();
            var mapTools = GetService<MapToolsController>();
            var gamepad = GetService<GamepadInputService>();
            // 键盘侧的启停快捷键必须在**核心已停止**时也活着，所以它住在外壳里（见该服务注释）。
            var explorationHotkey = GetService<ExplorationHotkeyService>();
            var coreHost = GetService<CoreHostService>();
            coreHost.MemoryTrace = memoryTrace;
            var performance = new PerformanceMonitor(Path.Combine(UserDataPaths.Root, "Performance"),
                typeof(App).Assembly.GetName().Version?.ToString() ?? (UiLanguage.English ? "Unknown" : "未知"), () =>
                {
                    var status = coreHost.Status;
                    return new PerformanceTarget(coreHost.PerformancePid, coreHost.SelectedCaptureTarget != null,
                        status.GameState, status.Localization);
                });
            performance.RemoteCommand = coreHost.RecordPerformanceAsync;
            coreHost.RecordingChanged += performance.AcceptRecording;
            coreHost.PropertyChanged += (_, change) =>
            {
                if (change.PropertyName == nameof(CoreHostService.IsConnected) && !coreHost.IsConnected && !closing)
                    performance.DisconnectRecording();
            };
            PerformanceMonitor.Current = performance;
            coreHost.PerformanceEvent += performance.Record;
            MainWindow.Closed += (_, _) => { mapTools.Dispose(); explorationHotkey.Dispose(); gamepad.Dispose(); };
            var updates = GetService<UpdateUiController>();
            MainWindow.AppWindow.Closing += async (_, e) =>
            {
                if (closeApproved) return;
                e.Cancel = true;
                if (closing || handlingWindowClose) return;
                handlingWindowClose = true;
                try { await HandleWindowCloseAsync(); }
                catch (Exception error) { GetService<UpdateUiController>().ShowError(error); }
                finally { handlingWindowClose = false; }
            };
            RuntimeServicesInitialized = true;
            if (ProgramLaunchSession.IsManaged)
            {
                try
                {
                    var keys = JsonSerializer.Deserialize<TrustedUpdateKeys>(File.ReadAllBytes(Path.Combine(installRoot, "Assets", "Updates", "trusted-keys.json")), UpdateJson.Options)!;
                    updates.AttachProgramUpdater(new ProgramUpdateStore(installRoot, keys.Keys, ResourceUpdateBootstrap.ReadBuildInfo().AppVersion), () => CloseCleanlyAsync(skipUpdateWait: true));
                }
                catch (Exception error) { updates.ShowError(error); }
            }
            var sync = GetService<KuroAutoSyncService>();
            coreHost.MarkerEvent += (_, request) =>
            {
                if (request.GetProperty("type").GetString() == "markerBackgroundGamepad")
                    _ = gamepad.ResumeMapActionAsync(request);
            };
            if (Program.Resume is { } resume)
            {
                // Until the service owner has retired it alone polls input.
                gamepad.PauseInput();
                explorationHotkey.PauseInput();
                await coreHost.ResumeAsync(resume.Pid, resume.Ticket, startupCancellation.Token);
                gamepad.ResumeInput();
                explorationHotkey.ResumeInput();
            }
            await GetService<IActivationService>().ActivateAsync(args, startupCancellation.Token);
            startupCancellation.Token.ThrowIfCancellationRequested();
            memoryTrace?.Mark("ui-ready");
            Trace($"startup-shell-ready elapsedMs={startupTimer.ElapsedMilliseconds}");
            tray = new MainWindowTray(MainWindow, () => _ = CloseCleanlyAsync());
            MainWindow.Closed += (_, _) => tray.Dispose();
            GetService<CoreHostService>().PropertyChanged += (_, change) =>
            {
                if (change.PropertyName == "ResourceActivation") updates.Refresh();
            };
            syncStartup = sync.InitializeAsync(coreHost.ResumedSync);
            if (Program.Resume is not null)
            {
                if (requestedByGame && !HideToTray()) MainWindow.Activate();
                return;
            }
            _ = updates.CheckAsync(automatic: true);
            // Players must not have to run a script: keep the Native Messaging host
            // registered for the current user on every start (best effort, per-user only).
            _ = Task.Run(() => { try { KuroBridgeRegistration.EnsureRegistered(); } catch { } });
            // 若玩家启用了可选的 WebDAV 凭证同步，启动时在后台静默检查云端更新
            _ = GetService<KuroWebDavCredentialSyncService>().PullStartupAsync();
            if (ProgramLaunchSession.IsManaged) _ = ConfirmProgramHealthAsync(updates);
        }
        catch (OperationCanceledException) when (startupCancellation.IsCancellationRequested)
        {
            Trace("startup-shell-cancelled-on-close");
        }
        catch (Exception error)
        {
            Trace("startup-shell-failed " + error);
            if (!startupCancellation.IsCancellationRequested)
            {
                preparationView.ShowFailure(error);
                MainWindow.Content = preparationView;
                preparationView.AttachTitleBar(MainWindow);
                if (requestedByGame) MainWindow.Activate();
                AppTitlebar = preparationView.TitleBar;
            }
        }
    }

    private async Task ConfirmProgramHealthAsync(UpdateUiController updates)
    {
        try
        {
            var snapshots = GetService<ResourceSnapshotService>();
            if (Environment.GetEnvironmentVariable("IMAO_LAUNCH_TRIAL") == "1")
            {
                using var timeout = CancellationTokenSource.CreateLinkedTokenSource(startupCancellation.Token);
                timeout.CancelAfter(TimeSpan.FromMinutes(4));
                var core = GetService<CoreHostService>();
                await core.EnsureStartedAsync(timeout.Token);
                while (!core.IsConnected || !core.Status.ResourcesReady || core.Status.CoreState == "faulted" || core.Status.ResourceSnapshotId != snapshots.Current.SnapshotId)
                    await Task.Delay(100, timeout.Token);
                await snapshots.ReportHealthyAsync(snapshots.Current.SnapshotId, timeout.Token);
            }
            startupCancellation.Token.ThrowIfCancellationRequested();
            await ProgramLaunchSession.ReportHealthyAsync(ResourceUpdateBootstrap.ReadBuildInfo().AppVersion, snapshots.Current.SnapshotId, startupCancellation.Token);
            programHealthy = true;
            updates.Refresh();
            if (launcherMigration != null)
            {
                try
                {
                    await launcherMigration.WaitForReadyAsync(startupCancellation.Token);
                    if (!closing && !handlingWindowClose && tray?.Hidden != true && !startupCancellation.IsCancellationRequested)
                        await CloseCleanlyAsync(restartForLauncher: true);
                }
                catch (Exception error) { Trace("launcher-migration-deferred " + error); }
            }
        }
        // The last silent path in startup. On the machine this was written for, nothing else had been
        // recorded yet, so a failure here has to survive the process that hit it.
        catch (OperationCanceledException) when (startupCancellation.IsCancellationRequested) { Trace("program-health-cancelled-on-close"); }
        catch (Exception error) { Trace("program-health-failed " + error); updates.ShowError(error); await CloseCleanlyAsync(); }
    }

    private async Task HandleWindowCloseAsync()
    {
        if (tray is null || MainWindow.Content is not FrameworkElement shell)
        {
            if (tray is null) await CloseCleanlyAsync();
            return;
        }
        var settings = GetService<ILocalSettingsService>();
        var action = await WindowCloseSettings.ReadAsync(settings);
        if (closing) return;
        if (action == WindowCloseAction.Tray && HideToTray()) return;
        if (action == WindowCloseAction.Exit) { await CloseCleanlyAsync(); return; }

        // WinUI allows one modal dialog per XamlRoot. Keep any ongoing edit intact.
        if (Microsoft.UI.Xaml.Media.VisualTreeHelper.GetOpenPopupsForXamlRoot(shell.XamlRoot)
            .Any(p => p.Child is ContentDialog)) return;
        var dialog = new WindowCloseDialog
        {
            XamlRoot = shell.XamlRoot,
            RequestedTheme = shell.ActualTheme
        };
        var result = await dialog.ShowAsync();
        if (closing || result == ContentDialogResult.None) return;
        action = result == ContentDialogResult.Primary ? WindowCloseAction.Tray : WindowCloseAction.Exit;
        if (action == WindowCloseAction.Tray && !tray.CanHide())
            throw new InvalidOperationException((UiLanguage.English ? "Tray icon unavailable. Please try again later." : "托盘图标暂不可用，请稍后再试。"));
        if (dialog.RememberChoice) await WindowCloseSettings.SaveAsync(settings, action);
        if (action == WindowCloseAction.Exit) await CloseCleanlyAsync();
        else if (!HideToTray()) throw new InvalidOperationException((UiLanguage.English ? "Could not minimize to the tray." : "无法缩小到托盘。"));
    }

    private bool HideToTray()
    {
        if (tray is null || !tray.TryHide()) return false;
        _ = ReleaseIdleShellAsync(++trayGeneration);
        return true;
    }

    // Keep a short undo window. A guide, controller session, synchronization or
    // another shell-owned operation must not be interrupted by a tray request.
    private async Task ReleaseIdleShellAsync(int generation)
    {
        try
        {
            var core = GetService<CoreHostService>();
            var updates = GetService<UpdateUiController>();
            var tools = GetService<MapToolsController>();
            var guides = GetService<MarkerGuideCoordinator>();
            var sync = GetService<KuroAutoSyncService>();
            if (syncStartup is not null) await syncStartup;
            if (ProgramLaunchSession.IsManaged &&
                string.IsNullOrEmpty(Environment.GetEnvironmentVariable("IMAO_LAUNCH_SESSION_LEASE")))
            {
                tray?.ExplainRetention((UiLanguage.English ? "Launcher does not support lightweight mode" : "启动器不支持轻量后台"));
                Trace("background-deferred launcher-compatibility");
                return;
            }
            var pad = GetService<GamepadInputService>();
            var hotkey = GetService<ExplorationHotkeyService>();
            string reason = "";
            string WaitingFor() => !core.IsConnected || !core.Status.ResourcesReady ? (UiLanguage.English ? "Waiting for the core" : "等待核心就绪") :
                !programHealthy || updates.Busy || !GetService<ResourceSnapshotService>().CanResume ? (UiLanguage.English ? "Waiting for updates" : "等待更新完成") :
                core.ServicesFailed ? (UiLanguage.English ? "Background service stopped. UI has taken over." : "后台服务中断，已由界面接管") :
                pad.NeedsShell || hotkey.Busy ? (UiLanguage.English ? "Processing input" : "正在处理输入") : sync.Busy ? (UiLanguage.English ? "Syncing markers" : "正在同步点位") :
                tools.NeedsShell || guides.NeedsShell ? (UiLanguage.English ? "A tool window is active" : "辅助窗口正在使用") : "";
            while (true)
            {
                await Task.Delay(TimeSpan.FromSeconds(3), startupCancellation.Token);
                if (closing || generation != trayGeneration || tray?.Hidden != true) return;
                string wait = WaitingFor();
                if (wait.Length > 0)
                {
                    if (wait != reason)
                    {
                        tray.ExplainRetention(wait);
                        Trace("background-deferred " + wait);
                    }
                    reason = wait;
                    continue;
                }
                if (GetService<ILocalSettingsService>() is LocalSettingsService settings) await settings.FlushAsync();
                if (closing || generation != trayGeneration || tray?.Hidden != true) return;
                if (WaitingFor().Length > 0) continue;
                var continuation = await sync.PrepareHandoffAsync();
                if (sync.IsEnabled && continuation is null) continue;
                if (closing || generation != trayGeneration || tray?.Hidden != true || WaitingFor().Length > 0)
                {
                    if (continuation != null) sync.RollbackHandoff();
                    if (closing || generation != trayGeneration || tray?.Hidden != true) return;
                    continue;
                }
                bool parked = false;
                closing = true;
                try
                {
                    pad.PauseInput();
                    hotkey.PauseInput();
                    var config = core.Configuration;
                    var services = config.GamepadEnabled || continuation != null ? new
                    {
                        gamepad = config.GamepadEnabled, device = pad.SelectedId,
                        index = config.GamepadControllerIndex, sync = continuation
                    } : null;
                    parked = await core.EnterBackgroundAsync(services, tools.RouteFilterActive || core.RoutePlanning.Active is not null);
                }
                finally
                {
                    if (!parked)
                    {
                        if (continuation != null) sync.RollbackHandoff();
                        pad.ResumeInput();
                        hotkey.ResumeInput();
                    }
                    closing = false;
                }
                if (!parked)
                {
                    tray.ExplainRetention((UiLanguage.English ? "Background handoff failed. Existing services kept running." : "后台交接未完成，已保留原有服务"));
                    Trace("background-handoff-rejected");
                    return;
                }
                Trace("background-handoff-complete");
                await CloseCleanlyAsync(background: true);
                return;
            }
        }
        catch (OperationCanceledException) when (startupCancellation.IsCancellationRequested) { }
        catch (Exception error)
        {
            Trace("background-handoff-failed " + error);
            GetService<UpdateUiController>().ShowError(error);
            tray?.Restore();
        }
    }

    private async Task CloseCleanlyAsync(bool skipUpdateWait = false, bool background = false, bool restartForLauncher = false)
    {
        if (closing) return;
        closing = true;
        startupCancellation.Cancel();
        try
        {
            if (MainWindow.Content is UIElement content) content.IsHitTestVisible = false;
            if (!skipUpdateWait) await GetService<UpdateUiController>().CancelAndWaitAsync();
            if (!background) await GetService<MapToolsController>().CloseAsync((UiLanguage.English ? "IMao is closing" : "软件正在退出"), false);
            GetService<MapToolsController>().Dispose(); GetService<GamepadInputService>().Dispose();
            if (PerformanceMonitor.Current is { } performance)
            {
                if (!background && performance.IsRecording)
                {
                    try { await performance.StopRecordingAsync(); }
                    catch (Exception error) { Trace("recording-finalize-failed " + error); }
                }
                GetService<CoreHostService>().RecordingChanged -= performance.AcceptRecording;
                GetService<CoreHostService>().PerformanceEvent -= performance.Record;
                await performance.DisposeAsync();
                PerformanceMonitor.Current = null;
                if (performance.Error.Length > 0) GetService<CoreHostService>().ReportUserError(performance.Error);
            }
            memoryTrace?.Mark("closing");
            await GetService<CoreHostService>().DisposeAsync();
            if (GetService<ILocalSettingsService>() is LocalSettingsService settings) await settings.FlushAsync();
            if (memoryTrace != null) await Task.Run(memoryTrace.Dispose);
            if (restartForLauncher) launcherMigration!.RequestRestart();
            closeApproved = true;
            // Keep the program lease until process exit, including any final native shutdown work.
            MainWindow.Close();
            if (background) Exit();
        }
        catch (Exception error)
        {
            if (background)
            {
                Trace("background-shell-cleanup-failed " + error);
                closeApproved = true;
                Exit();
                return;
            }
            closing = false;
            tray?.Restore();
            if (MainWindow.Content is UIElement content) content.IsHitTestVisible = true;
            GetService<UpdateUiController>().ShowError(error);
        }
    }

    /// <summary>
    /// Appends one line to the startup log. Startup work happens before the window is usable, so a slow step
    /// there is only diagnosable from a log; logging never throws into startup.
    /// </summary>
    /// <remarks>
    /// The writing itself lives in <see cref="StartupLog"/>, which depends on nothing else, so the steps that
    /// run before this type is initialized can be recorded too. Calls through this method still initialize
    /// <see cref="App"/> first - that is deliberate: the window field's initializer is a startup step, and
    /// inside the resource-init try it is the one place a broken XAML tree is reported instead of silent.
    /// </remarks>
    private static void Trace(string line) => StartupLog.Write(line);
}
