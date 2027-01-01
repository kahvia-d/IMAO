using IMao_WinUI.Core.Helpers;
using CommunityToolkit.Mvvm.ComponentModel;
using IMao_WinUI.Models;
using IMao_WinUI.Helpers;
#if !GAME_SERVICES
using Microsoft.UI.Dispatching;
#endif
using System.Collections.Concurrent;
using System.Collections.ObjectModel;
using System.Diagnostics;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
using System.Text;
using System.Text.Json;
using IMao_WinUI.Core.Updates;

namespace IMao_WinUI.Services;

/// <summary>「开始探索 / 停止探索」一次切换的结果，供界面决定提示什么。</summary>
public enum ExplorationToggleResult { Started, Stopped, WindowSizeRejected, StartRejected }


public sealed partial class CoreHostService : ObservableObject, IAsyncDisposable
{
    private const int ProtocolVersion = 1;
    private readonly SemaphoreSlim lifecycleLock = new(1, 1);
#if !GAME_SERVICES
    private readonly DispatcherQueue? dispatcherQueue = DispatcherQueue.GetForCurrentThread();
#endif
    private readonly JsonSerializerOptions jsonOptions = new() { PropertyNameCaseInsensitive = true };
    private volatile Session? active;
    private volatile int performancePid;
    internal PerformanceMemoryDiagnostics? MemoryTrace { get; set; }
    internal int? PerformancePid => performancePid is int pid and > 0 ? pid : null;
    internal event Action<string, string, bool>? PerformanceEvent;
    internal event Action<JsonElement>? RecordingChanged;
    internal event Action<JsonElement>? ServiceEvent;
    internal KuroAutoSyncService.Handoff? ResumedSync { get; private set; }
    internal bool ServicesFailed { get; private set; }
    private bool serviceClient;
    internal Action<Action>? ServiceDispatch { get; set; }
    internal Action? EnsureGameTools { get; set; }
    private bool disposed;
    private readonly string hostDirectory;
    private readonly ResourceSnapshotService? resourceSnapshots;
    private bool resourceHealthReported;
    private readonly LocalAccountCatalog? accountLedgers;
    private string desiredMarkerProfile = "local";
    private readonly string markerProfileWarning;
    public event EventHandler<JsonElement>? MarkerEvent;
    public event EventHandler<RoutePlanningState>? RoutePlanningChanged;
    public RoutePlanningState RoutePlanning { get; private set; } = new();

    private readonly RuntimeConfigurationStore configuration;
    private readonly LocalItemFilter filters;
    public RuntimeConfiguration Configuration => configuration.Read();
    public string DesiredOcrProfile => Configuration.OcrProfile == 1 ? "cloud" : "standard";

    public bool SaveOcrProfile(int profile)
    {
        try
        {
            configuration.Update(old => old with { OcrProfile = profile });
            OnUi(() => OnPropertyChanged(nameof(Configuration)));
            return true;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or ArgumentException)
        {
            ReportUserError(UiText.Get("无法保存坐标识别模式：") + error.Message);
            return false;
        }
    }

    public CoreHostService() : this(AppContext.BaseDirectory,
        new RuntimeConfigurationStore(Path.Combine(UserDataPaths.Root, "runtime-preferences.json")), new LocalItemFilter(),
        new LocalAccountCatalog(Path.Combine(UserDataPaths.SavedPoints, "accounts.json"),
            Path.Combine(UserDataPaths.SavedPoints, "profiles"), Path.Combine(UserDataPaths.Root, "kuromap-accounts.json"),
            Path.Combine(UserDataPaths.KuroSync, "credentials"), Path.Combine(UserDataPaths.Root, "SavedRoutes", "Auto")),
        ResourceSessionPaths.Snapshots) { }
    internal CoreHostService(string hostDirectory, RuntimeConfigurationStore configuration, LocalItemFilter filters,
        LocalAccountCatalog? accountCatalog = null, ResourceSnapshotService? resourceSnapshots = null)
    {
        this.hostDirectory = hostDirectory;
        this.resourceSnapshots = resourceSnapshots;
        this.configuration = configuration;
        this.filters = filters;
        accountLedgers = accountCatalog;
        // The ledger list lives beside the progress it names, and reads the older account
        // metadata once while seeding itself. The map starts on whatever the player last
        // selected; nothing switches it afterwards without the player asking.
        desiredMarkerProfile = accountCatalog?.ActiveId ?? "local";
        markerProfileWarning = accountCatalog?.Warning ?? "";
    }

    /// <summary>The player's local progress ledgers, in the order the settings page shows them.</summary>
    public IReadOnlyList<LocalAccount> LocalAccounts => accountLedgers?.Accounts ?? [];
    /// <summary>The ledger the map is showing.</summary>
    public LocalAccount? ActiveLocalAccount => accountLedgers?.Active;
    /// <summary>The ledger list itself, for the settings page that edits it.</summary>
    public LocalAccountCatalog? LedgerCatalog => accountLedgers;

    // A reader belongs to one process and never reads fields of its successor.
    private sealed class Session
    {
        private readonly Queue<string> standardError = new();
        public required Process Process { get; init; }
        public required NamedPipeClientStream Pipe { get; init; }
        public bool Resumed { get; init; }
        public bool Parking { get; set; }
        public StreamReader? Reader { get; set; }
        public StreamWriter? Writer { get; set; }
        public Task? ReaderTask { get; set; }
        public Task? StandardErrorTask { get; set; }
        public CancellationTokenSource Stop { get; } = new();
        public ConcurrentDictionary<string, TaskCompletionSource<bool>> Pending { get; } = new();
        public ConcurrentDictionary<string, TaskCompletionSource<JsonElement>> MarkerPending { get; } = new();
        public ConcurrentDictionary<string, TaskCompletionSource<JsonElement>> RoutePending { get; } = new();

        /// <summary>Keeps the last few stderr lines so an early exit can say why it happened.</summary>
        public void RecordStandardError(string line)
        {
            lock (standardError)
            {
                standardError.Enqueue(line);
                while (standardError.Count > 4) standardError.Dequeue();
            }
        }

        public string StandardErrorTail()
        {
            lock (standardError) return string.Join(" / ", standardError);
        }
    }

    [ObservableProperty] private CoreRuntimeStatus status = new();
    [ObservableProperty] private bool isConnected;
    [ObservableProperty] private string lastFault = string.Empty;
    public ObservableCollection<CoreLogEntry> RecentLogs { get; } = new();
    public event EventHandler<CoreRuntimeStatus>? StatusChanged;
    public string LogDirectory => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "IMao-WinUI", "Logs");
    public string CrashDirectory => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "IMao-WinUI", "CrashReports");
    public string LastDiagnosticCaptureDirectory { get; private set; } = "";

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool GetNamedPipeServerProcessId(SafePipeHandle pipe, out uint processId);

    // Attach before any page can issue EnsureStartedAsync. Never re-send the startup
    // configuration, item filter, profile or Start command to a live session.
    internal Task ResumeAsync(int pid, Guid ticket, CancellationToken ct) => AttachAsync(pid, ticket, false, ct);
    internal Task AttachServicesAsync(int pid, Guid ticket, CancellationToken ct) => AttachAsync(pid, ticket, true, ct);

    private async Task AttachAsync(int pid, Guid ticket, bool services, CancellationToken ct)
    {
        await lifecycleLock.WaitAsync(ct);
        try
        {
            if (active is not null || disposed) throw new InvalidOperationException(UiText.Get("已有核心连接"));
            var guard = Process.GetProcessById(pid);
            string channel = services ? "Services" : "Resume";
            var pipe = new NamedPipeClientStream(".", $"IMao.{channel}.{pid}.{ticket:B}",
                PipeDirection.InOut, PipeOptions.Asynchronous, System.Security.Principal.TokenImpersonationLevel.Identification);
            try
            {
                _ = guard.Handle;
                if (!string.Equals(guard.MainModule?.FileName, Path.Combine(hostDirectory, "IMao-CoreHost.exe"),
                    StringComparison.OrdinalIgnoreCase)) throw new IOException(UiText.Get("后台核心来源不匹配"));
                await pipe.ConnectAsync(5000, ct);
                if (!GetNamedPipeServerProcessId(pipe.SafePipeHandle, out var server) || server != pid || guard.HasExited)
                    throw new IOException(UiText.Get("后台核心身份验证失败"));
            }
            catch { guard.Dispose(); pipe.Dispose(); throw; }
            serviceClient = services;
            var session = new Session { Process = guard, Pipe = pipe, Resumed = true };
            active = session;
            performancePid = pid;
            MemoryTrace?.Attach(session.Process);
            session.Reader = new StreamReader(pipe, new UTF8Encoding(false), false, 64 * 1024, leaveOpen: true);
            session.Writer = new StreamWriter(pipe, new UTF8Encoding(false), 64 * 1024, leaveOpen: true);
            IsConnected = true;
            session.ReaderTask = ReadEventsAsync(session);
            if (!services && !await SendLockedAsync(session, "resume", null, ct)) throw new IOException(UiText.Get("后台核心拒绝恢复"));
        }
        finally { lifecycleLock.Release(); }
    }

    internal async Task RecordPerformanceAsync(string action, int seconds)
    {
        await lifecycleLock.WaitAsync();
        try
        {
            var session = active;
            if (disposed || session is null || !IsConnected ||
                !await SendLockedAsync(session, "recordPerformance", new()
                {
                    ["action"] = action, ["seconds"] = seconds, ["cloud"] = SelectedCaptureTarget is not null
                }, CancellationToken.None))
                throw new IOException(UiText.Get("无法控制性能采集，请确认识别核心已连接"));
        }
        finally { lifecycleLock.Release(); }
    }

    internal async Task SendServiceCommandAsync(string command, Dictionary<string, object?>? fields, CancellationToken ct)
    {
        await lifecycleLock.WaitAsync(ct);
        try
        {
            if (!serviceClient || active is not { } session || !IsConnected ||
                !await SendLockedAsync(session, command, fields, ct))
                throw new IOException(UiText.Get("后台服务命令未完成"));
        }
        finally { lifecycleLock.Release(); }
    }

    // 桌面主程序与轻量后台统一使用同一条通道向核心常驻 NativeGuide 发送攻略/助手/布局指令。
    internal async Task SendGuideCommandAsync(string command, Dictionary<string, object?>? fields, CancellationToken ct)
    {
        await lifecycleLock.WaitAsync(ct);
        try
        {
            if (active is not { } session || !IsConnected ||
                !await SendLockedAsync(session, command, fields, ct))
                throw new IOException(UiText.Get("原生攻略指令未完成"));
        }
        finally { lifecycleLock.Release(); }
    }

    internal async Task<bool> EnterBackgroundAsync(object? services = null, bool routeLoan = false)
    {
        await lifecycleLock.WaitAsync();
        try
        {
            if (disposed || active is not { } session || !IsConnected || !session.Pipe.IsConnected ||
                session.ReaderTask?.IsCompleted != false) return false;
            Dictionary<string, object?> payload = new() { ["key"] = Configuration.ToggleEnabledKey };
            if (services != null) payload["services"] = services;
            if (routeLoan) payload["routeLoan"] = true;
            if (SelectedCaptureTarget is { } target) payload["captureTarget"] = target.ToPayload();
            session.Parking = true;
            try
            {
                if (!await SendLockedAsync(session, "background", payload, CancellationToken.None)) return false;
                disposed = true;
                await CloseLockedAsync(keepAlive: true);
                return true;
            }
            finally { session.Parking = false; }
        }
        finally { lifecycleLock.Release(); }
    }

    public async Task EnsureStartedAsync(CancellationToken cancellationToken = default)
    {
        await lifecycleLock.WaitAsync(cancellationToken);
        try { await EnsureStartedLockedAsync(cancellationToken); }
        finally { lifecycleLock.Release(); }
    }

    private async Task<Session?> EnsureStartedLockedAsync(CancellationToken cancellationToken)
    {
        if (disposed) return null;
        if (active is { } current && !current.Stop.IsCancellationRequested && current.Pipe.IsConnected && current.ReaderTask?.IsCompleted != true)
            return current;
        // The companion borrows this exact session. It never launches a replacement.
        if (serviceClient) return null;
        await CloseLockedAsync();
        SetConnectionState("connecting", UiText.Get("正在启动 CoreHost"));
        string path = Path.Combine(hostDirectory, "IMao-CoreHost.exe");
        if (!File.Exists(path)) { SetFault(UiText.Format($"找不到 CoreHost：{path}")); return null; }
        string pipeName = $"IMao.CoreHost.{Environment.ProcessId}.{Guid.NewGuid():N}";
        var session = new Session
        {
            Process = new Process { StartInfo = new ProcessStartInfo
            {
                FileName = path, WorkingDirectory = hostDirectory,
                UseShellExecute = false, CreateNoWindow = true,
                // Redirected so a host that dies before it can open the pipe leaves a reason behind.
                // A refusal that happens during resource validation is printed and then the process
                // exits, which used to be completely silent.
                RedirectStandardError = true
            } },
            Pipe = new NamedPipeClientStream(".", pipeName, PipeDirection.InOut, PipeOptions.Asynchronous)
        };
        session.Process.StartInfo.ArgumentList.Add("--pipe");
        session.Process.StartInfo.Environment["IMAO_OCR_PROFILE"] = DesiredOcrProfile;
        // Process-wide OpenCV thread tuning is only safe before the host starts its workers.
        if (Configuration.DirectionMode is 2 or 3 or 4)
            session.Process.StartInfo.Environment["IMAO_ANCHOR_WORKER"] = "1";
        else
            session.Process.StartInfo.Environment.Remove("IMAO_ANCHOR_WORKER");
        session.Process.StartInfo.Environment.Remove("IMAO_MEMORY_SESSION");
        MemoryTrace?.ConfigureChild(session.Process.StartInfo);
        session.Process.StartInfo.ArgumentList.Add(pipeName);
        if (resourceSnapshots is not null)
        {
            session.Process.StartInfo.ArgumentList.Add("--resource-snapshot");
            session.Process.StartInfo.ArgumentList.Add(resourceSnapshots.CurrentPath);
        }
        active = session;
        try
        {
            if (!session.Process.Start()) throw new IOException(UiText.Get("无法启动 CoreHost"));
            performancePid = session.Process.Id;
            MemoryTrace?.Attach(session.Process);
            session.StandardErrorTask = DrainStandardErrorAsync(session);
            // A host that refuses its resource snapshot exits without ever opening the pipe. Waiting out the
            // whole connect budget left the interface on "正在启动 CoreHost" for three minutes with nothing to
            // show and no way to tell what happened, so the wait races the process and reports the exit.
            await ConnectOrExitAsync(session, resourceSnapshots is null ? 5000 : 180000, cancellationToken);
            session.Reader = new StreamReader(session.Pipe, new UTF8Encoding(false), false, 64 * 1024, leaveOpen: true);
            session.Writer = new StreamWriter(session.Pipe, new UTF8Encoding(false), 64 * 1024, leaveOpen: true);
            OnSessionUi(session, () => { IsConnected = true; LastFault = string.Empty; ApplyRoutePlanning(new(), reset: true); });
            session.ReaderTask = ReadEventsAsync(session);
            if (!await SendLockedAsync(session, "hello", null, cancellationToken))
                throw new IOException(UiText.Get("核心握手被拒绝"));
            if (!await SendLockedAsync(session, "configure", Configuration.ToPayload(), cancellationToken))
                throw new IOException(UiText.Get("核心无法恢复已保存配置"));
            if (desiredMarkerProfile != "local")
                await SendMarkerLockedAsync(session, "markerSelectProfile", new { profileId = desiredMarkerProfile }, cancellationToken);
            var enabled = filters.GetFilteredItemsDatas().Where(item => item.Status == 1 && !string.IsNullOrWhiteSpace(item.Name))
                .Select(item => item.Name!).ToArray();
            if (!await SendLockedAsync(session, "setItems", new() { ["add"] = enabled }, cancellationToken))
                throw new IOException(UiText.Get("核心无法恢复筛选状态"));
            MemoryTrace?.Mark("core-ready");
            if (configuration.LoadError.Length > 0) ReportUserError(configuration.LoadError);
            if (filters.LastError.Length > 0) ReportUserError(filters.LastError);
            if (markerProfileWarning.Length > 0) ReportUserError(markerProfileWarning);
            return session;
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            await CloseLockedAsync();
            SetConnectionState("stopped", UiText.Get("核心启动已取消"));
            throw;
        }
        catch (Exception exception)
        {
            await CloseLockedAsync();
            SetFault(UiText.Format($"无法启动或连接 CoreHost：{exception.Message}"));
            return null;
        }
    }

    public BrowserCaptureSelection? SelectedCaptureTarget { get; private set; }
    public void SelectCaptureTarget(BrowserCaptureSelection? target)
    {
        if (Status.IsRunning || Status.CoreState is "loading" or "startingOverlay" or "stopping")
            throw new InvalidOperationException(UiText.Get("请先停止探索，再切换游戏窗口。"));
        _ = target?.ToPayload();
        SelectedCaptureTarget = target;
    }
    public Task StartRuntimeAsync(CancellationToken cancellationToken = default) => StartSelectedRuntimeAsync(cancellationToken);
    private async Task<bool> StartSelectedRuntimeAsync(CancellationToken cancellationToken)
    {
        await lifecycleLock.WaitAsync(cancellationToken);
        try
        {
            var session = await EnsureStartedLockedAsync(cancellationToken);
            if (session is null) return false;
            var target = SelectedCaptureTarget;
            return await SendLockedAsync(session, "start", target is null ? null : new() { ["captureTarget"] = target.ToPayload() }, cancellationToken);
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested) { throw; }
        catch (Exception error) { ReportUserError(UiText.Get("无法开始探索：") + error.Message); return false; }
        finally { lifecycleLock.Release(); }
    }
    public Task StopRuntimeAsync(CancellationToken cancellationToken = default) => SendCommandAsync("stop", null, cancellationToken);

    /// <summary>
    /// 首页「开始探索 / 停止探索」按钮的**同一份实现**，供手柄（LB+按下RS）与键盘快捷键复用。
    /// 之所以放在服务里而不是各自抄一遍：快捷键必须与按钮严格等价。
    /// 窗口尺寸检查由调用方在"准备开始"那一步完成并传入 canStart —— 它属于界面层
    /// （GameWindow 只在外壳工程里编译），写在这里会让托管测试工程编不过；这一点已经被测试抓过一次。
    /// </summary>
    public async Task<ExplorationToggleResult> ToggleExplorationAsync(bool canStart = true,
        CancellationToken cancellationToken = default)
    {
        if (Status.IsRunning)
        {
            await StopRuntimeAsync(cancellationToken);
            return ExplorationToggleResult.Stopped;
        }
        if (!canStart && SelectedCaptureTarget is null) return ExplorationToggleResult.WindowSizeRejected;
        return await StartSelectedRuntimeAsync(cancellationToken) ? ExplorationToggleResult.Started : ExplorationToggleResult.StartRejected;
    }

    public async Task<JsonElement> ExecuteMarkerAsync(string operation, object arguments, CancellationToken cancellationToken = default)
    {
        if (!operation.StartsWith("marker", StringComparison.Ordinal)) throw new ArgumentException(UiText.Get("无效点位命令"));
        await lifecycleLock.WaitAsync(cancellationToken);
        try
        {
            var session = await EnsureStartedLockedAsync(cancellationToken)
                ?? throw new IOException(UiText.Get("核心尚未连接"));
            var data = await SendMarkerLockedAsync(session, operation, arguments, cancellationToken);
            if (operation == "markerSelectProfile")
            {
                desiredMarkerProfile = JsonSerializer.SerializeToElement(arguments).GetProperty("profileId").GetString() ?? "local";
                // Selecting a ledger is the player's decision, so it survives a restart.
                accountLedgers?.TrySetActive(desiredMarkerProfile, out _);
            }
            return data;
        }
        finally { lifecycleLock.Release(); }
    }

    /// <summary>
    /// Brings the pre-rewrite record (SavedPoints/account_1.json) into the ledger the map is
    /// showing, queueing those completions for upload. Loading only ever imports that file
    /// into the "local" ledger, so this is the only route an account ledger has to it. The
    /// old file is read and never modified; importing twice imports nothing.
    /// See Docs/LocalAccounts_20260926.md section 5.4.
    /// </summary>
    public Task<JsonElement> ImportLegacyPointsAsync(CancellationToken cancellationToken = default) =>
        ExecuteMarkerAsync("markerImportLegacyProgress", new { profileId = desiredMarkerProfile }, cancellationToken);

    private async Task<JsonElement> SendMarkerLockedAsync(Session session, string operation, object arguments, CancellationToken cancellationToken)    {
        string id = Guid.NewGuid().ToString("N");
        var command = JsonSerializer.Deserialize<Dictionary<string, object?>>(JsonSerializer.Serialize(arguments)) ?? new();
        command["type"] = operation;
        command["version"] = ProtocolVersion;
        command["requestId"] = id;
        var completion = new TaskCompletionSource<JsonElement>(TaskCreationOptions.RunContinuationsAsynchronously);
        session.MarkerPending[id] = completion;
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken, session.Stop.Token);
        timeout.CancelAfter(TimeSpan.FromSeconds(15));
        try
        {
            await session.Writer!.WriteLineAsync(JsonSerializer.Serialize(command).AsMemory(), timeout.Token);
            await session.Writer.FlushAsync(timeout.Token);
            return await completion.Task.WaitAsync(timeout.Token);
        }
        finally { session.MarkerPending.TryRemove(id, out _); }
    }

    public async Task<JsonElement> ExecuteConnectedMarkerAsync(string operation, object arguments,
        CancellationToken cancellationToken = default)
    {
        var expected = active;
        if (expected is null || !IsConnected) throw new IOException(UiText.Get("核心连接已关闭"));
        await lifecycleLock.WaitAsync(cancellationToken);
        try
        {
            if (!ReferenceEquals(active, expected) || expected.Stop.IsCancellationRequested || !expected.Pipe.IsConnected)
                throw new IOException(UiText.Get("核心会话已变化"));
            return await SendMarkerLockedAsync(expected, operation, arguments, cancellationToken);
        }
        finally { lifecycleLock.Release(); }
    }

    public async Task<bool> ConfigureAsync(int? captureWay = null, int? overlayPresentMode = null,
        int? mapUpdateCycle = null, int? minMapUpdateCycle = null,
        bool? mapEnabled = null, bool? minMapEnabled = null, bool? savedPointsEnabled = null,
        bool? statusBarEnabled = null, bool? mapStatusBarEnabled = null, bool? statusBallEnabled = null,
        CancellationToken cancellationToken = default,
        int? nearestCompletionKey = null, int? manualRouteKey = null, int? currentTargetGuideKey = null,
        int? guideSkipKey = null,
        int? guidePreviousImageKey = null, int? guideNextImageKey = null, int? toggleEnabledKey = null,
        bool? gamepadEnabled = null, int? gamepadControllerIndex = null,
        GamepadButtons? gamepadEntryButton = null, bool? autoReplanEnabled = null,
        bool? expectedAutoReplanEnabled = null, string? expectedAutoReplanProfile = null,
        int? completionRangePixels = null, int? guideRangePixels = null, int? farmRangePixels = null,
        int? markerMergeOverlapPercent = null, string? gamepadDeviceId = null,
        GamepadButtonLayout? gamepadButtonLayout = null,
        bool? gapFillModeEnabled = null, bool? expectedGapFillModeEnabled = null,
        int? minimapStatusScalePercent = null,
        int? mapStatusScalePercent = null,
        int? toolsScalePercent = null,
        int? guideScalePercent = null,
        int? hintScalePercent = null,
        int? mapMarkerScalePercent = null,
        int? minimapMarkerScalePercent = null,
        int? handPaletteScalePercent = null,
        int? handNodeScalePercent = null,
        int? statusBallScalePercent = null,
        int? performanceProfile = null,
        int? captureMaxFps = null,
        int? ocrUpdateCycle = null, int? directionMode = null)
    {
        await lifecycleLock.WaitAsync(cancellationToken);
        try
        {
            if ((expectedAutoReplanProfile is not null && expectedAutoReplanProfile != desiredMarkerProfile) ||
                (expectedAutoReplanEnabled.HasValue && expectedAutoReplanEnabled != Configuration.AutoReplanEnabled))
            {
                ReportUserError(UiText.Get("实时规划设置已变化，请重试。"));
                return false;
            }
            if (expectedGapFillModeEnabled.HasValue && expectedGapFillModeEnabled != Configuration.GapFillModeEnabled)
            {
                ReportUserError(UiText.Get("查漏补缺设置已变化，请重试。"));
                return false;
            }
            // Persist the desired state before sending it. A disconnected core restores it on reconnect.
            RuntimeConfiguration next;
            try
            {
                next = configuration.Update(old => old with
                {
                    MinimapStatusScalePercent = minimapStatusScalePercent ?? old.MinimapStatusScalePercent,
                    MapStatusScalePercent = mapStatusScalePercent ?? old.MapStatusScalePercent,
                    ToolsScalePercent = toolsScalePercent ?? old.ToolsScalePercent,
                    GuideScalePercent = guideScalePercent ?? old.GuideScalePercent,
                    HintScalePercent = hintScalePercent ?? old.HintScalePercent,
                    MapMarkerScalePercent = mapMarkerScalePercent ?? old.MapMarkerScalePercent,
                    MinimapMarkerScalePercent = minimapMarkerScalePercent ?? old.MinimapMarkerScalePercent,
                    HandPaletteScalePercent = handPaletteScalePercent ?? old.HandPaletteScalePercent,
                    HandNodeScalePercent = handNodeScalePercent ?? old.HandNodeScalePercent,
                    StatusBallScalePercent = statusBallScalePercent ?? old.StatusBallScalePercent,
                    CaptureWay = captureWay ?? old.CaptureWay,
                    OverlayPresentMode = overlayPresentMode ?? old.OverlayPresentMode,
                    PerformanceProfile = performanceProfile ?? old.PerformanceProfile,
                    CaptureMaxFps = captureMaxFps ?? old.CaptureMaxFps,
                    OcrUpdateCycle = ocrUpdateCycle ?? old.OcrUpdateCycle,
                    MapUpdateCycle = mapUpdateCycle ?? old.MapUpdateCycle,
                    MinMapUpdateCycle = minMapUpdateCycle ?? old.MinMapUpdateCycle,
                    MapEnabled = mapEnabled ?? old.MapEnabled, MinMapEnabled = minMapEnabled ?? old.MinMapEnabled,
                    SavedPointsEnabled = savedPointsEnabled ?? old.SavedPointsEnabled,
                    StatusBarEnabled = statusBarEnabled ?? old.StatusBarEnabled,
                    MapStatusBarEnabled = mapStatusBarEnabled ?? old.MapStatusBarEnabled,
                    StatusBallEnabled = statusBallEnabled ?? old.StatusBallEnabled,
                    DirectionMode = directionMode ?? old.DirectionMode,
                    AutoReplanEnabled = autoReplanEnabled ?? old.AutoReplanEnabled,
                    GapFillModeEnabled = gapFillModeEnabled ?? old.GapFillModeEnabled,
                    NearestCompletionKey = nearestCompletionKey ?? old.NearestCompletionKey,
                    ManualRouteKey = manualRouteKey ?? old.ManualRouteKey,
                    CurrentTargetGuideKey = currentTargetGuideKey ?? old.CurrentTargetGuideKey,
                    GuideSkipKey = guideSkipKey ?? old.GuideSkipKey,
                    GuidePreviousImageKey = guidePreviousImageKey ?? old.GuidePreviousImageKey,
                    GuideNextImageKey = guideNextImageKey ?? old.GuideNextImageKey,
                    ToggleEnabledKey = toggleEnabledKey ?? old.ToggleEnabledKey,
                    GamepadEnabled = gamepadEnabled ?? old.GamepadEnabled,
                    GamepadControllerIndex = gamepadControllerIndex ?? old.GamepadControllerIndex,
                    GamepadDeviceId = gamepadDeviceId ?? (gamepadControllerIndex.HasValue ? "" : old.GamepadDeviceId),
                    GamepadButtonLayout = gamepadButtonLayout ?? old.GamepadButtonLayout,
                    GamepadEntryButton = gamepadEntryButton ?? old.GamepadEntryButton,
                    CompletionRangePixels = completionRangePixels ?? old.CompletionRangePixels,
                    GuideRangePixels = guideRangePixels ?? old.GuideRangePixels,
                    FarmRangePixels = farmRangePixels ?? old.FarmRangePixels,
                    MarkerMergeOverlapPercent = markerMergeOverlapPercent ?? old.MarkerMergeOverlapPercent
                });
                OnUi(() => OnPropertyChanged(nameof(Configuration)));
            }
            catch (Exception exception) when (exception is IOException or UnauthorizedAccessException or ArgumentException)
            {
                ReportUserError(UiText.Get("无法保存运行配置：") + exception.Message);
                return false;
            }
            var session = await EnsureStartedLockedAsync(cancellationToken);
            if (serviceClient)
            {
                // A background click cannot replay stale desktop settings.
                Dictionary<string,object?> switches = new() { ["profileId"] = desiredMarkerProfile };
                if (gapFillModeEnabled.HasValue) switches["gapFillModeEnabled"] = next.GapFillModeEnabled;
                if (autoReplanEnabled.HasValue) switches["autoReplanEnabled"] = next.AutoReplanEnabled;
                return session != null && switches.Count > 1 &&
                    await SendLockedAsync(session,"serviceToggles",switches,cancellationToken);
            }
            return session is not null && await SendLockedAsync(session, "configure", next.ToPayload(), cancellationToken);
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested) { throw; }
        catch (Exception exception)
        {
            await CloseLockedAsync();
            SetFault(UiText.Get("CoreHost 配置同步失败：") + exception.Message);
            return false;
        }
        finally { lifecycleLock.Release(); }
    }

    public Task SetItemEnabledAsync(string itemId, bool enabled, CancellationToken cancellationToken = default) =>
        SetItemsEnabledAsync(new[] { itemId }, enabled, cancellationToken);

    public Task SetItemsEnabledAsync(IEnumerable<string> itemIds, bool enabled, CancellationToken cancellationToken = default) =>
        SendCommandAsync("setItems", new Dictionary<string, object?>
        {
            [enabled ? "add" : "remove"] = itemIds.Distinct(StringComparer.Ordinal).ToArray()
        }, cancellationToken);

    public Task SetItemsAsync(IEnumerable<string> enabledItemIds, CancellationToken cancellationToken = default) =>
        SendCommandAsync("setItems", new Dictionary<string, object?> { ["add"] = enabledItemIds.ToArray() }, cancellationToken);

    // A filter edit is already durable before this call. Never launch a core as
    // a side effect of editing filters, and report the acknowledgement explicitly.
    public async Task<bool> SynchronizeFilterAsync(IReadOnlyDictionary<string, bool> states,
        CancellationToken cancellationToken = default)
    {
        var expected = active;
        if (expected is null || !IsConnected) return false;
        await lifecycleLock.WaitAsync(cancellationToken);
        try
        {
            if (!ReferenceEquals(active, expected) || expected.Stop.IsCancellationRequested || !expected.Pipe.IsConnected)
                return false;
            return await SendLockedAsync(expected, "setItems", new Dictionary<string, object?>
            {
                ["add"] = states.Where(p => p.Value).Select(p => p.Key).ToArray(),
                ["remove"] = states.Where(p => !p.Value).Select(p => p.Key).ToArray()
            }, cancellationToken) && ReferenceEquals(active, expected) && !expected.Stop.IsCancellationRequested;
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested) { throw; }
        catch (Exception exception)
        {
            ReportUserError(UiText.Get("筛选已保存，等待同步：") + exception.Message);
            return false;
        }
        finally { lifecycleLock.Release(); }
    }

    public async Task SetDiagnosticsCaptureAsync(bool enabled, CancellationToken cancellationToken = default)
    {
        await lifecycleLock.WaitAsync(cancellationToken);
        try
        {
            Session? session = active;
            if (session is null || !IsConnected || session.Stop.IsCancellationRequested)
                throw new IOException(UiText.Get("核心未连接，采集暂不可用"));
            if (!await SendLockedAsync(session, "setDiagnosticsCapture",
                new Dictionary<string, object?> { ["enabled"] = enabled }, cancellationToken))
                throw new InvalidOperationException(UiText.Get("采集操作未被接受，请查看实时事件中的说明"));
        }
        finally { lifecycleLock.Release(); }
    }

    /// Diagnostic only. Keeps capture, tracking and drawing running while the overlay window itself
    /// stays hidden, so a frame-rate comparison can show what the visible window costs the game.
    public Task SetOverlayHiddenAsync(bool enabled, CancellationToken cancellationToken = default) =>
        SendCommandAsync("setOverlayHidden", new Dictionary<string, object?> { ["enabled"] = enabled }, cancellationToken);

    /// Diagnostic only. Holds a status-bar-only frame on the compositor for about three seconds at a
    /// time while the window stays visible, which separates the cost of the window's presence from the
    /// cost of presenting into it. Marker frames are never held.
    public Task SetHoldOverlayPresentAsync(bool enabled, CancellationToken cancellationToken = default) =>
        SendCommandAsync("setHoldOverlayPresent", new Dictionary<string, object?> { ["enabled"] = enabled }, cancellationToken);

    /// Diagnostic only. A bitmask that switches off whole pieces of the per-frame work so each one's
    /// cost can be measured on its own. Bit values live in IMao-Core/src/Runtime/IsolationSwitches.h.
    public Task SetIsolationSwitchesAsync(int mask, CancellationToken cancellationToken = default) =>
        SendCommandAsync("setIsolationSwitches", new Dictionary<string, object?> { ["mask"] = mask }, cancellationToken);

    public async Task<RoutePlanningState> ExecuteRoutePlanningAsync(string action, object? arguments = null,
        CancellationToken cancellationToken = default)
    {
        if (string.IsNullOrWhiteSpace(action)) throw new ArgumentException(UiText.Get("缺少路线操作"), nameof(action));
        await lifecycleLock.WaitAsync(cancellationToken);
        try
        {
            var session = await EnsureStartedLockedAsync(cancellationToken) ?? throw new IOException(UiText.Get("核心尚未连接"));
            string id = Guid.NewGuid().ToString("N");
            var command = arguments is null ? new Dictionary<string, object?>() :
                JsonSerializer.Deserialize<Dictionary<string, object?>>(JsonSerializer.Serialize(arguments)) ?? new();
            command["type"] = "routePlanning";
            command["action"] = action;
            command["version"] = ProtocolVersion;
            command["requestId"] = id;
            var completion = new TaskCompletionSource<JsonElement>(TaskCreationOptions.RunContinuationsAsynchronously);
            session.RoutePending[id] = completion;
            using var timeout = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken, session.Stop.Token);
            timeout.CancelAfter(TimeSpan.FromSeconds(15));
            try
            {
                await session.Writer!.WriteLineAsync(JsonSerializer.Serialize(command).AsMemory(), timeout.Token);
                await session.Writer.FlushAsync(timeout.Token);
                var data = await completion.Task.WaitAsync(timeout.Token);
                return RoutePlanningState.FromJson(data);
            }
            finally { session.RoutePending.TryRemove(id, out _); }
        }
        finally { lifecycleLock.Release(); }
    }

    public async Task RestartAsync(CancellationToken cancellationToken = default)
    {
        await lifecycleLock.WaitAsync(cancellationToken);
        try
        {
            await CloseLockedAsync();
            await EnsureStartedLockedAsync(cancellationToken);
        }
        finally { lifecycleLock.Release(); }
    }

    public async Task ShutdownAsync()
    {
        await lifecycleLock.WaitAsync();
        try
        {
            await CloseLockedAsync();
            SetConnectionState("stopped", UiText.Get("核心已停止"));
        }
        finally { lifecycleLock.Release(); }
    }

    private async Task SendCommandAsync(string type, Dictionary<string, object?>? payload, CancellationToken cancellationToken)
    {
        await lifecycleLock.WaitAsync(cancellationToken);
        try
        {
            Session? session = await EnsureStartedLockedAsync(cancellationToken);
            if (session is not null) await SendLockedAsync(session, type, payload, cancellationToken);
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested) { throw; }
        catch (Exception exception)
        {
            await CloseLockedAsync();
            SetFault(UiText.Format($"CoreHost 通信失败：{exception.Message}"));
        }
        finally { lifecycleLock.Release(); }
    }

    private async Task<bool> SendLockedAsync(Session session, string type, Dictionary<string, object?>? payload, CancellationToken cancellationToken)
    {
        string id = Guid.NewGuid().ToString("N");
        var command = payload ?? new Dictionary<string, object?>();
        command["version"] = ProtocolVersion;
        command["type"] = type;
        command["requestId"] = id;
        var completion = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        session.Pending[id] = completion;
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken, session.Stop.Token);
        timeout.CancelAfter(TimeSpan.FromSeconds(10));
        try
        {
            await session.Writer!.WriteLineAsync(JsonSerializer.Serialize(command, jsonOptions).AsMemory(), timeout.Token);
            await session.Writer.FlushAsync(timeout.Token);
            return await completion.Task.WaitAsync(timeout.Token);
        }
        finally { session.Pending.TryRemove(id, out _); }
    }

    private async Task ApplyAutoReplanRequestAsync(Session session, JsonElement request)
    {
        try
        {
            if (!ReferenceEquals(active, session) || session.Stop.IsCancellationRequested) return;
            if (!request.TryGetProperty("profileId", out var profile) || profile.ValueKind != JsonValueKind.String ||
                !request.TryGetProperty("enabled", out var enabled) || enabled.ValueKind is not (JsonValueKind.True or JsonValueKind.False) ||
                !request.TryGetProperty("expectedEnabled", out var expected) || expected.ValueKind is not (JsonValueKind.True or JsonValueKind.False))
                throw new InvalidOperationException(UiText.Get("实时规划设置请求无效"));
            await ConfigureAsync(autoReplanEnabled: enabled.GetBoolean(), expectedAutoReplanEnabled: expected.GetBoolean(),
                expectedAutoReplanProfile: profile.GetString(), cancellationToken: session.Stop.Token);
        }
        catch (OperationCanceledException) when (session.Stop.IsCancellationRequested) { }
        catch (Exception exception) { ReportUserError(UiText.Get("实时规划设置未生效：") + exception.Message); }
    }

    private async Task ApplyGapFillRequestAsync(Session session, JsonElement request)
    {
        try
        {
            if (!ReferenceEquals(active, session) || session.Stop.IsCancellationRequested) return;
            if (!request.TryGetProperty("enabled", out var enabled) || enabled.ValueKind is not (JsonValueKind.True or JsonValueKind.False) ||
                !request.TryGetProperty("expectedEnabled", out var expected) || expected.ValueKind is not (JsonValueKind.True or JsonValueKind.False))
                throw new InvalidOperationException(UiText.Get("查漏补缺设置请求无效"));
            await ConfigureAsync(gapFillModeEnabled: enabled.GetBoolean(), expectedGapFillModeEnabled: expected.GetBoolean(), cancellationToken: session.Stop.Token);
        }
        catch (OperationCanceledException) when (session.Stop.IsCancellationRequested) { }
        catch (Exception exception) { ReportUserError(UiText.Get("查漏补缺设置未生效：") + exception.Message); }
    }

    private async Task ReadEventsAsync(Session session)
    {
        try
        {
            while (!session.Stop.IsCancellationRequested)
            {
                string? line = await session.Reader!.ReadLineAsync(session.Stop.Token).ConfigureAwait(false);
                if (line is null) break;
                if (line.Length > 1024 * 1024) throw new IOException(UiText.Get("核心消息过长"));
                using var document = JsonDocument.Parse(line);
                JsonElement root = document.RootElement;
                if (!root.TryGetProperty("version", out var version) || version.GetInt32() != ProtocolVersion)
                    throw new IOException(UiText.Get("核心协议版本不兼容"));
                string type = root.GetProperty("type").GetString() ?? string.Empty;
                if (!ReferenceEquals(active, session)) return;
                if (type == "resumeTarget" && session.Resumed)
                {
                    var target = root.GetProperty("target");
                    var selection = new BrowserCaptureSelection(
                        ulong.Parse(target.GetProperty("hwnd").GetString()!, System.Globalization.CultureInfo.InvariantCulture),
                        uint.Parse(target.GetProperty("pid").GetString()!, System.Globalization.CultureInfo.InvariantCulture),
                        ulong.Parse(target.GetProperty("processCreatedAt").GetString()!, System.Globalization.CultureInfo.InvariantCulture));
                    OnSessionUi(session, () => SelectedCaptureTarget = selection);
                }
                else if (type == "serviceReturn" && session.Resumed && !serviceClient)
                {
                    ServicesFailed = root.GetProperty("failed").GetBoolean();
                    ResumedSync = root.GetProperty("sync").Deserialize<KuroAutoSyncService.Handoff>();
                }
                else if (serviceClient && type is "serviceSetup" or "serviceBegin" or "serviceStop" or "serviceInput")
                {
                    ServiceEvent?.Invoke(root.Clone());
                }
                else if (type == "recorder")
                {
                    RecordingChanged?.Invoke(root);
                }
                else if (type == "markerResult")
                {
                    string id = root.GetProperty("requestId").GetString() ?? string.Empty;
                    if (session.MarkerPending.TryRemove(id, out var pending))
                    {
                        if (root.GetProperty("accepted").GetBoolean()) pending.TrySetResult(root.GetProperty("data").Clone());
                        else pending.TrySetException(new InvalidOperationException(root.GetProperty("message").GetString() ?? UiText.Get("点位操作失败")));
                    }
                }
                else if (type == "markerGapFillRequested")
                {
                    var value = root.Clone();
                    OnSessionUi(session, () => _ = ApplyGapFillRequestAsync(session, value));
                }
                else if (type == "markerAutoReplanRequested")
                {
                    var value = root.Clone();
                    OnSessionUi(session, () => _ = ApplyAutoReplanRequestAsync(session, value));
                }
                else if (type.StartsWith("marker", StringComparison.Ordinal))
                {
                    var value = root.Clone();
                    OnSessionUi(session, () =>
                    {
                        if (type == "markerMapToolsRequested") EnsureGameTools?.Invoke();
                        MarkerEvent?.Invoke(this, value);
                    });
                }
                else if (type == "ack")
                {
                    bool accepted = root.GetProperty("accepted").GetBoolean();
                    string id = root.GetProperty("requestId").GetString() ?? string.Empty;
                    if (session.RoutePending.TryRemove(id, out var routeCompletion))
                    {
                        if (accepted)
                        {
                            var data = root.GetProperty("data").Clone();
                            var next = RoutePlanningState.FromJson(data);
                            OnSessionUi(session, () => ApplyRoutePlanning(next));
                            routeCompletion.TrySetResult(data);
                        }
                        else routeCompletion.TrySetException(new InvalidOperationException(
                            root.GetProperty("message").GetString() ?? UiText.Get("路线操作失败")));
                    }
                    if (!accepted)
                    {
                        string message = root.GetProperty("message").GetString() ?? UiText.Get("核心拒绝了操作");
                        OnSessionUi(session, () => ReportUserError(message));
                    }
                    if (session.Pending.TryRemove(id, out var completion)) completion.TrySetResult(accepted);
                }
                else if (type == "routePlanningChanged")
                {
                    var next = RoutePlanningState.FromJson(root.GetProperty("data"));
                    OnSessionUi(session, () =>
                    {
                        EnsureGameTools?.Invoke();
                        ApplyRoutePlanning(next);
                    });
                }
                else if (type == "status")
                {
                    var next = JsonSerializer.Deserialize<CoreRuntimeStatus>(line, jsonOptions);
                    if (next is not null) OnSessionUi(session, () => ApplyStatus(next));
                }
                else if (type == "log")
                {
                    var entry = JsonSerializer.Deserialize<CoreLogEntry>(line, jsonOptions);
                    if (entry is not null)
                    {
                        if (ReferenceEquals(session, active))
                            PerformanceEvent?.Invoke(entry.Message, entry.Details, entry.Severity is "error" or "fatal");
                        OnSessionUi(session, () => AppendLog(entry));
                    }
                }
                else if (type == "fault")
                {
                    string message = root.GetProperty("message").GetString() ?? UiText.Get("核心故障");
                    OnSessionUi(session, () => ApplyFault(message));
                }
            }
            if (!session.Stop.IsCancellationRequested && !session.Parking)
                OnSessionUi(session, () => ApplyFault(UiText.Get("CoreHost 已断开，请查看日志后手动重启")));
        }
        catch (Exception exception)
        {
            if (!session.Stop.IsCancellationRequested && !session.Parking)
                OnSessionUi(session, () => ApplyFault(UiText.Format($"CoreHost 通信中断：{exception.Message}")));
        }
        finally
        {
            foreach (var pending in session.Pending.Values) pending.TrySetException(new IOException(UiText.Get("CoreHost 已断开")));
            foreach (var pending in session.MarkerPending.Values) pending.TrySetException(new IOException(UiText.Get("CoreHost 已断开")));
            foreach (var pending in session.RoutePending.Values) pending.TrySetException(new IOException(UiText.Get("CoreHost 已断开")));
            OnSessionUi(session, () => IsConnected = false);
        }
    }

    /// <summary>
    /// Waits for the host to open its pipe, giving up as soon as the process is gone. The exit code is the
    /// only thing a host that fails during resource validation can leave behind, so it is reported with the
    /// stderr tail that was captured alongside it.
    /// </summary>
    private static async Task ConnectOrExitAsync(Session session, int timeoutMs, CancellationToken cancellationToken)
    {
        using var attempt = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        Task connect = session.Pipe.ConnectAsync(timeoutMs, attempt.Token);
        Task exit = session.Process.WaitForExitAsync(CancellationToken.None);
        if (await Task.WhenAny(connect, exit).ConfigureAwait(false) == connect || connect.IsCompletedSuccessfully)
        {
            attempt.Cancel();
            await connect.ConfigureAwait(false);
            return;
        }
        attempt.Cancel();
        // The connect is left cancelled rather than awaited: its rejection is reported by the exit instead,
        // and observing it here keeps it from surfacing as an unobserved task later.
        _ = connect.ContinueWith(task => _ = task.Exception, TaskContinuationOptions.OnlyOnFaulted | TaskContinuationOptions.ExecuteSynchronously);
        int code = -1;
        try { code = session.Process.ExitCode; } catch (InvalidOperationException) { }
        // The reason is printed just before the exit, so give the drain a moment to record it before the
        // message is built; the stream is already closed at this point, so this normally completes at once.
        if (session.StandardErrorTask is { } drain) await Task.WhenAny(drain, Task.Delay(250)).ConfigureAwait(false);
        string reason = session.StandardErrorTail();
        throw new IOException(UiText.Format($"CoreHost 启动后立即退出（退出码 {code}）") + (reason.Length > 0 ? "：" + reason : ""));
    }

    /// <summary>
    /// Keeps the host's stderr drained into a log file. Draining is what makes the redirection safe: an
    /// unread pipe buffer would block the host, and a log kept on disk is the only record of a failure that
    /// happens before the host's own diagnostics are running.
    /// </summary>
    private async Task DrainStandardErrorAsync(Session session)
    {
        try
        {
            string? line;
            while ((line = await session.Process.StandardError.ReadLineAsync().ConfigureAwait(false)) is not null)
            {
                string text = line.Trim();
                if (text.Length == 0) continue;
                session.RecordStandardError(text);
                try
                {
                    Directory.CreateDirectory(LogDirectory);
                    await File.AppendAllTextAsync(Path.Combine(LogDirectory, "corehost-stderr.log"),
                        $"{DateTimeOffset.Now:O} {text}{Environment.NewLine}").ConfigureAwait(false);
                }
                catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
            }
        }
        catch (Exception error) when (error is IOException or ObjectDisposedException or InvalidOperationException) { }
    }

    private async Task CloseLockedAsync(bool keepAlive = false)
    {
        Session? session = active;
        if (session is null) return;
        keepAlive |= serviceClient;
        active = null;
        performancePid = 0;
        session.Stop.Cancel();
        // Closing the pipe cancels blocked reads/writes and makes the host shut down.
        session.Pipe.Dispose();
        if (session.ReaderTask is not null) await session.ReaderTask.ConfigureAwait(false);
        if (!keepAlive && session.StandardErrorTask is { } drain) await Task.WhenAny(drain, Task.Delay(1000)).ConfigureAwait(false);
        try { session.Writer?.Dispose(); } catch (IOException) { } catch (ObjectDisposedException) { }
        session.Reader?.Dispose();
        try
        {
            if (!keepAlive && !session.Process.HasExited)
            {
                using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(3));
                try { await session.Process.WaitForExitAsync(deadline.Token).ConfigureAwait(false); }
                catch (OperationCanceledException)
                {
                    // On restore this UI is a child of the core. Never kill the new shell.
                    session.Process.Kill(entireProcessTree: !session.Resumed);
                    await session.Process.WaitForExitAsync().ConfigureAwait(false);
                }
            }
        }
        catch (InvalidOperationException) { } // Process.Start may have failed.
        finally { MemoryTrace?.Detach(); session.Process.Dispose(); session.Stop.Dispose(); }
        OnUi(() => IsConnected = false);
    }

    public void ReportUserError(string message) => OnUi(() =>
    {
        LastFault = message;
        AppendLog(new CoreLogEntry { Timestamp = DateTimeOffset.Now.ToString("O"), Severity = "error", Category = "ui", Message = message });
    });

    public void ReportGamepadDiagnostic(string message, string details = "")
    {
        var now = DateTimeOffset.Now;
        var entry = new CoreLogEntry { Timestamp = now.ToString("O"), Severity = "info", Category = "gamepad",
            Message = message ?? string.Empty, Details = details ?? string.Empty };
        try { GamepadDiagnosticLog.TryAppend(LogDirectory, entry, now); }
        catch (Exception) { } // Resolving the destination must also remain best-effort.
        try
        {
            OnUi(() =>
            {
                try { AppendLog(entry); }
                catch (Exception) { } // A closing diagnostics page cannot interrupt controller handling.
            });
        }
        catch (Exception) { }
    }

    private void ApplyStatus(CoreRuntimeStatus value)
    {
        if (resourceSnapshots is not null && value.ResourcesReady && value.ResourceSnapshotId != resourceSnapshots.Current.SnapshotId)
        {
            SetFault(UiText.Get("核心与界面使用的地图资源版本不一致，请重新启动软件。"));
            return;
        }
        Status = value;
        if (!string.IsNullOrWhiteSpace(value.DiagnosticCapture?.Directory))
            LastDiagnosticCaptureDirectory = value.DiagnosticCapture.Directory;
        if (value.CoreState == "faulted") LastFault = value.Message;
        if (resourceSnapshots is not null && value.ResourcesReady && value.CoreState != "faulted" && !resourceHealthReported)
        {
            resourceHealthReported = true;
            _ = ConfirmResourceHealthAsync(value.ResourceSnapshotId);
        }
        StatusChanged?.Invoke(this, value);
    }
    private async Task ConfirmResourceHealthAsync(string snapshotId)
    {
        try
        {
            await resourceSnapshots!.ReportHealthyAsync(snapshotId);
            OnUi(() => OnPropertyChanged("ResourceActivation"));
        }
        catch (Exception error)
        {
            resourceHealthReported = false;
            ReportUserError(UiText.Get("无法确认资源版本启用：") + error.Message);
        }
    }
    private void ApplyRoutePlanning(RoutePlanningState value, bool reset = false)
    {
        if (!reset && value.Revision < RoutePlanning.Revision) return;
        RoutePlanning = value;
        OnPropertyChanged(nameof(RoutePlanning));
        RoutePlanningChanged?.Invoke(this, value);
    }
    private void SetConnectionState(string state, string message) => OnUi(() => ApplyStatus(new CoreRuntimeStatus
    { CoreState = state, Message = message, StatusBarEnabled = Status.StatusBarEnabled }));
    private void ApplyFault(string message)
    {
        LastFault = message;
        ApplyStatus(new CoreRuntimeStatus { CoreState = "faulted", Message = message, StatusBarEnabled = Status.StatusBarEnabled });
    }
    private void SetFault(string message) => OnUi(() => ApplyFault(message));
    private void AppendLog(CoreLogEntry entry)
    {
        RecentLogs.Add(entry);
        while (RecentLogs.Count > 200) RecentLogs.RemoveAt(0);
    }
    private void OnSessionUi(Session session, Action action) => OnUi(() =>
    {
        if (ReferenceEquals(active, session) && !session.Stop.IsCancellationRequested) action();
    });
    private void OnUi(Action action)
    {
        if (ServiceDispatch is { } post) post(action);
#if GAME_SERVICES
        else action();
#else
        else if (dispatcherQueue is null || dispatcherQueue.HasThreadAccess) action();
        else dispatcherQueue.TryEnqueue(() => action());
#endif
    }
    public async ValueTask DisposeAsync()
    {
        await lifecycleLock.WaitAsync();
        try { disposed = true; await CloseLockedAsync(); }
        finally { lifecycleLock.Release(); }
    }
}
