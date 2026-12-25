using System.Globalization;
using IMao_WinUI.Core.Helpers;
using IMao_WinUI.Core.Services;
using IMao_WinUI.Helpers;
using IMao_WinUI.Models;
using IMao_WinUI.Services;
using Microsoft.Extensions.Options;
using System.Diagnostics;
using System.IO.Pipes;
using System.Text;
using System.Text.Json;

static void Check(bool passed, string message)
{
    if (!passed) throw new Exception(message);
    Console.WriteLine("PASS " + message);
}

if (args.FirstOrDefault() == "--background-session")
{
    await BackgroundSessionTests.RunAsync(args[1], Check);
    return;
}

if (args.FirstOrDefault() == "cloud-preview")
{
    await CloudPreviewIpcTests.RunAsync(Path.GetFullPath(args[1]), int.Parse(args[2]));
    return;
}

// The legacy fixtures assert Chinese UI strings, including recovered ledger names.
CultureInfo.CurrentUICulture = CultureInfo.GetCultureInfo("zh-CN");
LaunchEntryTests.Run(Check);

// 坐标识别模式默认为 0（默认通用），支持持久化 1（云游戏增强）
Check(new RuntimeConfiguration().OcrProfile == 0, "坐标识别模式默认为 0（默认通用）");
Check(JsonSerializer.Deserialize<RuntimeConfiguration>(JsonSerializer.Serialize(new RuntimeConfiguration { OcrProfile = 1 }))!.OcrProfile == 1, "坐标识别模式可正确持久化");
var ocrStatus = JsonSerializer.Deserialize<CoreRuntimeStatus>("""
    {"ocrBackend":{"requested":"cloud","backend":"cpu","adapter":0,"fallback":""}}
    """)!;
Check(ocrStatus.OcrBackend is { Requested: "cloud", Backend: "cpu", Adapter: 0, Fallback: "" },
    "OCR IPC 保留 requested/backend/adapter/fallback 字段");
Check(ocrStatus.OcrBackend!.DisplayText.Contains("云游戏增强") && ocrStatus.OcrBackend.DisplayText.Contains("就绪"),
    "云游戏增强档位在就绪时正确展示");
var defaultOcrStatus = JsonSerializer.Deserialize<OcrBackendStatus>("""
    {"requested":"default","backend":"cpu","adapter":0,"fallback":""}
    """)!;
Check(defaultOcrStatus.DisplayText.Contains("默认通用") && defaultOcrStatus.DisplayText.Contains("就绪"),
    "默认通用档位在就绪时正确展示");
Check(new OcrBackendStatus().DisplayText.Contains("等待初始化") &&
    JsonSerializer.Deserialize<CoreRuntimeStatus>("{}")!.OcrBackend is null,
    "OCR status waits for initialization and tolerates older hosts");
var failedOcr = JsonSerializer.Deserialize<OcrBackendStatus>("""
    {"requested":"default","backend":"failed","adapter":0,"fallback":"model missing"}
    """)!;
Check(failedOcr.DisplayText.Contains("不可用") && failedOcr.DisplayText.Contains("model missing"),
    "OCR 不可用状态正确展示失败原因");

var originalUiCulture = CultureInfo.CurrentUICulture;
try
{
    CultureInfo.CurrentUICulture = CultureInfo.GetCultureInfo("en-US");
    Check(ocrStatus.OcrBackend.DisplayText == "Cloud OCR ready", "Cloud OCR ready in English");
    Check(defaultOcrStatus.DisplayText == "Standard OCR ready", "Standard OCR ready in English");
    Check(new OcrBackendStatus().DisplayText == "Coordinate OCR initializing", "OCR initialization in English");
    Check(failedOcr.DisplayText == "Coordinate OCR unavailable · model missing", "OCR failure reason in English");
}
finally
{
    CultureInfo.CurrentUICulture = originalUiCulture;
}

// Memory audit: start the real host through the real service, hold the session open, and sample what it
// costs. OCR preload is deferred until the application reports ready, so a host started by hand - or sampled
// without a session - never shows the recognizer's share at all.
if (args.FirstOrDefault() == "hold")
{
    string assetRoot = Path.GetFullPath(args[1]);
    int holdSeconds = args.Length > 2 ? int.Parse(args[2]) : 180;
    string label = args.Length > 3 ? args[3] : "hold";
    string holdRoot = Path.Combine(assetRoot, "mem-audit-" + Guid.NewGuid().ToString("N"));
    Directory.CreateDirectory(holdRoot);
    var samples = new List<object>();
    await using var service = new CoreHostService(assetRoot,
        new RuntimeConfigurationStore(Path.Combine(holdRoot, "runtime.json")),
        new LocalItemFilter(Path.Combine(holdRoot, "host-filters.json"), Path.Combine(holdRoot, "legacy.json")));
    var started = Stopwatch.StartNew();
    await service.EnsureStartedAsync();
    Console.WriteLine($"connected={service.IsConnected} fault={service.LastFault}");
    var process = Process.GetProcessesByName("IMao-CoreHost").OrderByDescending(p => p.StartTime).FirstOrDefault();
    if (process is null) throw new Exception("CoreHost is not running after EnsureStartedAsync.");
    Console.WriteLine($"corehost pid={process.Id}");
    for (int index = 0; index < holdSeconds * 4; index++)
    {
        await Task.Delay(250);
        process.Refresh();
        samples.Add(new
        {
            seconds = Math.Round(started.Elapsed.TotalSeconds, 2),
            workingSetMB = Math.Round(process.WorkingSet64 / 1048576.0, 1),
            privateMB = Math.Round(process.PrivateMemorySize64 / 1048576.0, 1),
            pagedMB = Math.Round(process.PagedMemorySize64 / 1048576.0, 1),
            threads = process.Threads.Count,
            handles = process.HandleCount
        });
    }
    await service.ShutdownAsync();
    await File.WriteAllTextAsync(Path.Combine(assetRoot, "mem-audit-" + label + ".json"),
        JsonSerializer.Serialize(samples, new JsonSerializerOptions { WriteIndented = true }));
    Console.WriteLine($"samples={samples.Count}");
    return;
}

string root = Path.Combine(Path.GetTempPath(), "imao-managed-test-" + Guid.NewGuid().ToString("N"));
Directory.CreateDirectory(root);
try
{
    await OverlayUiScaleTests.RunAsync(root, Check);
    if (args.Contains("--overlay-scale")) return;
    RegionalProgressTests.Run(root, Check);
    if (args.Contains("--regional-progress")) return;
    MapFilterCatalogTests.Run(root, Check);
    EnemyFilterTests.Run(root, Check);
    if (args.Contains("--enemy-filter")) return;
    LocalMarkerProfileTests.Run(root, Check);
    LocalAccountCatalogTests.Run(root, Check);
    LegacyRecoveryTests.Run(root, Check);
    KuroSyncTests.Run(root, Check);
    await KuroWebDavTests.RunAsync(root, Check);
    RoutePlanningTests.Run(Check);
    RouteFilterPlanTests.Run(Check);
    PlayStationInputTests.Run(Check);
    GamepadInputTests.Run(root, Check);
    BackgroundPadTests.Run(Check);
    GameToolPagesTests.Run(Check);
    GuideSkipHoldGestureTests.Run(Check);
    GuideFocusLatchTests.Run(Check);
    GuideFocusHandoffTests.Run(Check);
    GuidePictureAndFocusTests.Run(Check);
    GamepadDirectionSelectionTests.Run(Check);
    GamepadNavigationListTests.Run(Check);
    GuideSkipKeyConfigurationTests.Run(root, Check);
    GapFillConfigurationTests.Run(root, Check);
    GamepadDiagnosticTests.Run(root, Check);
    GuidePlacementTests.Run(Check);
    await KuroAutoSyncTests.RunAsync(root, Check);
    await MarkerGuideSessionTests.RunAsync(Check);
    await MarkerDetailTests.RunAsync(root, Check);
    var options = Options.Create(new LocalSettingsOptions { ApplicationDataFolder = root, LocalSettingsFile = "settings.json" });
    var settings = new LocalSettingsService(new FileService(), options);
    Check(await WindowCloseSettings.ReadAsync(settings) == WindowCloseAction.Ask, "An existing installation starts by asking on close");
    foreach (var choice in new[] { WindowCloseAction.Tray, WindowCloseAction.Exit, WindowCloseAction.Ask })
    {
        await WindowCloseSettings.SaveAsync(settings, choice);
        Check(await WindowCloseSettings.ReadAsync(new LocalSettingsService(new FileService(), options)) == choice,
            $"Window close choice {choice} survives reopening settings");
    }
    await Task.WhenAll(Enumerable.Range(0, 64).Select(i => settings.SaveSettingAsync("key" + i, i)));
    var reopened = new LocalSettingsService(new FileService(), options);
    for (int i = 0; i < 64; ++i) Check(await reopened.ReadSettingAsync<int>("key" + i) == i, "concurrent setting " + i);

    string path = Path.Combine(root, "atomic.json");
    AtomicFile.WriteAllText(path, "old");
    bool failed = false;
    using (var held = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read))
        try { AtomicFile.WriteAllText(path, "new"); } catch (Exception exception) when (exception is IOException or UnauthorizedAccessException) { failed = true; }
    Check(failed && File.ReadAllText(path) == "old", "failed commit preserves prior bytes");
    AtomicFile.WriteAllText(path, "new");
    Check(File.ReadAllText(path) == "new", "successful atomic commit");

    string legacy = Path.Combine(root, "legacy.json");
    string filters = Path.Combine(root, "filters.json");
    File.WriteAllText(legacy, "{\"Status\":{\"sx\":0,\"legacy\":1}}");
    var first = new LocalItemFilter(filters, legacy);
    var second = new LocalItemFilter(filters, legacy);
    Check(first.GetFilteredItemsDatas().Single(x => x.Name == "sx").Status == 0, "legacy deselection overrides default");
    Check(first.SetItmeFilterStatus("one", 1) && second.SetItmeFilterStatus("two", 1), "independent filter instances save");
    var names = first.GetFilteredItemsDatas().Select(x => x.Name).ToHashSet();
    Check(names.Contains("one") && names.Contains("two") && names.Contains("legacy"), "filter instances do not overwrite each other");
    // The first-run default is a hardcoded list while the categories come from the shipped data, so nothing
    // stopped the two from drifting apart - the old list mixed collectibles, gatherables and enemies. This
    // pins the list to the collectible category of the data actually shipped: a new category member has to
    // be added deliberately, and a category the player did not ask for cannot creep back in. The data lives
    // in the repository rather than in the run root, and a run without a host has no run root to read.
    {
        var shippedDefaults = new LocalItemFilter(Path.Combine(root, "fresh.json"), Path.Combine(root, "fresh-legacy.json"))
            .GetFilteredItemsDatas().Where(item => item.Status == 1).Select(item => item.Name!).ToHashSet(StringComparer.Ordinal);
        string? filterItems = null;
        // The gate runs this from the repository root, while the fixture root may sit under the system temp
        // directory - so look both ways before giving up on the cross-check.
        foreach (var start in new[] { new DirectoryInfo(Directory.GetCurrentDirectory()), new DirectoryInfo(root) })
        {
            for (var directory = start; directory is not null; directory = directory.Parent)
            {
                string candidate = Path.Combine(directory.FullName, "Assets", "KuroMap", "filter-items.json");
                if (File.Exists(candidate)) { filterItems = candidate; break; }
            }
            if (filterItems is not null) break;
        }
        if (filterItems is null)
        {
            Check(shippedDefaults.Count > 0, "first-run default enables something even without the shipped data");
        }
        else
        {
            using JsonDocument document = JsonDocument.Parse(File.ReadAllText(filterItems));
            HashSet<string> collectibles = document.RootElement.EnumerateObject()
                .Where(category => category.Name.EndsWith("收集道具", StringComparison.Ordinal))
                .SelectMany(category => category.Value.EnumerateObject().Select(entry => entry.Name))
                .ToHashSet(StringComparer.Ordinal);
            Check(collectibles.Count > 0 && shippedDefaults.SetEquals(collectibles),
                $"first-run default is exactly the collectible category ({shippedDefaults.Count} of {collectibles.Count} match)");
        }
    }
    Check(File.ReadAllText(legacy).Contains("legacy"), "legacy file is retained");
    Check(first.SetItemsStatus(new[] { "one", "two", "one" }, 0), "batch filter removal saves atomically");
    var afterBatch = second.GetFilteredItemsDatas().ToDictionary(item => item.Name!, item => item.Status);
    Check(afterBatch["one"] == 0 && afterBatch["two"] == 0 && afterBatch["legacy"] == 1 && afterBatch["sx"] == 0,
        "batch filter edit preserves unrelated choices and legacy deselection");
    var beforeFailedBatch = File.ReadAllText(filters);
    using (var heldFilters = new FileStream(filters, FileMode.Open, FileAccess.Read, FileShare.Read))
        Check(!first.SetItemsStatus(new[] { "one", "two" }, 1), "locked batch filter edit reports failure");
    Check(File.ReadAllText(filters) == beforeFailedBatch, "failed batch filter edit leaves all choices unchanged");
    File.WriteAllText(filters, "damaged");
    Check(!first.SetItmeFilterStatus("three", 1) && File.ReadAllText(filters) == "damaged" && first.LastError.Length > 0,
        "corrupt filters are reported and preserved");
    File.WriteAllText(Path.Combine(root, "settings.json"), "damaged");
    var recovered = new LocalSettingsService(new FileService(), options);
    Check(await recovered.ReadSettingAsync<string>("theme") is null && Directory.GetFiles(root, "*.corrupt-*").Length == 1,
        "corrupt settings are archived before default recovery");

    Check(BitBltRegistryHelper.DisableSwapEffectUpgrade("OtherFlag=1;SwapEffectUpgradeEnable=1;ThirdFlag=2;") ==
        "OtherFlag=1;ThirdFlag=2;SwapEffectUpgradeEnable=0;", "graphics compatibility edit preserves unrelated Windows preferences");
    Check(BitBltRegistryHelper.DisableSwapEffectUpgrade("SwapEffectUpgradeEnable=0;") == "SwapEffectUpgradeEnable=0;",
        "graphics compatibility edit is idempotent");
    Check(BitBltRegistryHelper.RestoreSwapEffectUpgrade("OtherFlag=1;SwapEffectUpgradeEnable=0;ThirdFlag=2;") == "OtherFlag=1;ThirdFlag=2;",
        "restoring graphics defaults keeps unrelated Windows preferences");
    Check(BitBltRegistryHelper.RestoreSwapEffectUpgrade("SwapEffectUpgradeEnable=0;") == string.Empty &&
        BitBltRegistryHelper.RestoreSwapEffectUpgrade(null) == string.Empty,
        "restoring graphics defaults clears the override so it can be deleted");
    string configPath = Path.Combine(root, "runtime-migration.json");
    // 旧配置中的 GpuAcceleration / OcrGpuAcceleration 字段在纯 CPU CTC 引擎下应被安全忽略，OcrProfile 保持默认并可正常更新持久化
    File.WriteAllText(configPath, """{"OcrGpuAcceleration":false,"MinimapGpuAcceleration":true,"GpuAcceleration":true}""");
    var profileStore = new RuntimeConfigurationStore(configPath);
    Check(new RuntimeConfiguration().DirectionMode == 0 && profileStore.Read().DirectionMode == 0,
        "新安装和旧配置默认关闭导航提示");
    foreach (var mode in new[] { 1, 2, 3, 4, 0 })
    {
        profileStore.Update(old => old with { DirectionMode = mode });
        var saved = new RuntimeConfigurationStore(configPath).Read();
        Check(saved.DirectionMode == mode && Equals(saved.ToPayload()["directionMode"], mode),
            $"导航提示模式 {mode} 持久化并同步到核心");
    }
    foreach (var invalid in new[] { -1, 5 })
    {
        bool rejected = false;
        try { new RuntimeConfiguration { DirectionMode = invalid }.Validate(); }
        catch (ArgumentException) { rejected = true; }
        Check(rejected, "拒绝无效导航提示模式");
    }
    Check(profileStore.Read().OcrProfile == 0, "旧 GPU 加速配置字段被安全忽略且 OcrProfile 默认为 0");
    profileStore.Update(old => old with { OcrProfile = 1 });
    Check(new RuntimeConfigurationStore(configPath).Read().OcrProfile == 1, "切换坐标识别模式后可正确持久化");
    File.WriteAllText(configPath, "{\"StatusBarEnabled\":false}");
    var config = new RuntimeConfigurationStore(configPath);
    Check(!config.Read().StatusBarEnabled && config.Read().MapUpdateCycle == 80, "legacy runtime preferences migrate with default new fields");
    Check(!config.Read().AutoReplanEnabled, "existing navigation remains manual after preference migration");
    Check(config.Read().CaptureWay == 1,
        "a configuration written before the schema change moves to the Windows Graphics Capture default");
    File.WriteAllText(configPath, "{\"ConfigVersion\":2,\"CaptureWay\":0,\"StatusBarEnabled\":false}");
    Check(new RuntimeConfigurationStore(configPath).Read().CaptureWay == 0,
        "a capture method chosen after the schema change stays BitBlt");
    // 版本 8 将默认叠加层呈现方式切换为 DirectComposition（1），旧版本配置一次性迁至 1；
    // 升级至版本 8 后若玩家显式选回分层窗口（0），则持久化保留不再迁回。
    Check(new RuntimeConfigurationStore(configPath).Read().OverlayPresentMode == 1,
        "版本 8 之前写入的配置默认迁移到 DirectComposition");
    Check(new RuntimeConfigurationStore(configPath).Read().CaptureWay == 0,
        "changing the presentation default does not re-promote a capture method chosen afterwards");
    File.WriteAllText(configPath, "{\"ConfigVersion\":7,\"OverlayPresentMode\":0,\"StatusBarEnabled\":false}");
    Check(new RuntimeConfigurationStore(configPath).Read().OverlayPresentMode == 1,
        "版本 7 默认分层窗口配置在版本 8 迁移为 DirectComposition");
    File.WriteAllText(configPath, "{\"ConfigVersion\":8,\"OverlayPresentMode\":0,\"StatusBarEnabled\":false}");
    Check(new RuntimeConfigurationStore(configPath).Read().OverlayPresentMode == 0,
        "版本 8 显式选择的分层窗口在重读后应保持不变");
    // 版本 6/7 迁移：未改过刷新间隔的旧配置迁至均衡（1），手改过刷新间隔的旧配置迁至自定义（2），旧 v6 低占用迁均衡、自定义迁 2
    File.WriteAllText(configPath, "{\"ConfigVersion\":5,\"MapUpdateCycle\":80,\"MinMapUpdateCycle\":80}");
    Check(new RuntimeConfigurationStore(configPath).Read().PerformanceProfile == 1,
        "未改过刷新间隔的旧配置迁移到默认均衡档位");
    File.WriteAllText(configPath, "{\"ConfigVersion\":5,\"MapUpdateCycle\":120,\"MinMapUpdateCycle\":80}");
    var customMigrated = new RuntimeConfigurationStore(configPath).Read();
    Check(customMigrated.PerformanceProfile == 2 && customMigrated.MapUpdateCycle == 120,
        "手改过刷新间隔的旧配置迁移到自定义档位并保留原值");
    File.WriteAllText(configPath, "{\"ConfigVersion\":6,\"PerformanceProfile\":2}");
    Check(new RuntimeConfigurationStore(configPath).Read().PerformanceProfile == 1,
        "旧版本 6 的低占用档位迁移到均衡档位");
    File.WriteAllText(configPath, "{\"ConfigVersion\":6,\"PerformanceProfile\":3,\"CaptureMaxFps\":15,\"OcrUpdateCycle\":220}");
    var v6Custom = new RuntimeConfigurationStore(configPath).Read();
    Check(v6Custom.PerformanceProfile == 2 && v6Custom.CaptureMaxFps == 15 && v6Custom.OcrUpdateCycle == 220,
        "旧版本 6 的自定义档位迁移到新自定义索引 2 并保留自定义参数");
    File.WriteAllText(configPath, "{\"ConfigVersion\":7,\"PerformanceProfile\":2,\"CaptureMaxFps\":15,\"OcrUpdateCycle\":220}");
    var v7Config = new RuntimeConfigurationStore(configPath).Read();
    Check(v7Config.PerformanceProfile == 2 && v7Config.CaptureMaxFps == 15 && v7Config.OcrUpdateCycle == 220,
        "版本 7 显式选择的性能档位与自定义参数应完整保留");
    // 回归验证：旧版配置迁移后重新选择均衡档位并持久化，重启读取后版本号已升至最新，不会再被旧迁移覆写成自定义
    File.WriteAllText(configPath, "{\"ConfigVersion\":2,\"MapUpdateCycle\":500,\"MinMapUpdateCycle\":150}");
    var upgradedStore = new RuntimeConfigurationStore(configPath);
    Check(upgradedStore.Read().ConfigVersion == RuntimeConfiguration.CurrentSchemaVersion &&
        upgradedStore.Read().PerformanceProfile == 2,
        "版本 2 手改刷新间隔配置首次读取迁移为自定义且内存版本号升至当前版本");
    upgradedStore.Update(old => old with { PerformanceProfile = 1 });
    var reloadedAfterUpgrade = new RuntimeConfigurationStore(configPath).Read();
    Check(reloadedAfterUpgrade.ConfigVersion == RuntimeConfiguration.CurrentSchemaVersion &&
        reloadedAfterUpgrade.PerformanceProfile == 1,
        "旧配置切回均衡档位并落盘后，重新读取应保持均衡档位而非退回自定义");
    // 回归验证：受历史未升版本 Bug 影响已写入 PerformanceProfile 的旧版本号文件，重启直接保留用户所选档位
    File.WriteAllText(configPath, "{\"ConfigVersion\":2,\"PerformanceProfile\":1,\"MapUpdateCycle\":500,\"MinMapUpdateCycle\":150}");
    var legacyWithProfile = new RuntimeConfigurationStore(configPath).Read();
    Check(legacyWithProfile.ConfigVersion == RuntimeConfiguration.CurrentSchemaVersion &&
        legacyWithProfile.PerformanceProfile == 1,
        "已含 PerformanceProfile 字段的旧版本号配置应保留用户已选档位并升级版本号");
    Check(config.Update(old => old with { OverlayPresentMode = 0 }).OverlayPresentMode == 0 &&
        config.Read().OverlayPresentMode == 0,
        "版本 8 手动切回分层窗口后应持久化保留，不会被迁回默认 DirectComposition");
    File.WriteAllText(configPath, "{\"StatusBarEnabled\":false,\"CaptureWay\":1}");
    var freshDefault = new RuntimeConfigurationStore(configPath).Read();
    Check(freshDefault.OverlayPresentMode == 1 && freshDefault.CaptureWay == 1,
        "无版本号的旧配置按最旧版本迁移：采集方式升至 WGC，叠加层呈现方式升至 DirectComposition");
    Check(File.ReadAllText(configPath).Contains("StatusBarEnabled"), "reading a configuration never rewrites it");
    Check(config.Update(old => old with { CaptureWay = 0 }).CaptureWay == 0 && config.Read().CaptureWay == 0,
        "choosing BitBlt persists instead of being migrated back to the new default");
    config.Update(old => old with { AutoReplanEnabled = true });
    Check(new RuntimeConfigurationStore(configPath).Read().AutoReplanEnabled &&
        config.Read().ToPayload()["autoReplanEnabled"] is true,
        "real-time route preference survives reload and uses the shared core configuration field");
    await Task.WhenAll(Task.Run(() => config.Update(old => old with { MapEnabled = false })),
        Task.Run(() => config.Update(old => old with { MapUpdateCycle = 95 })));
    var savedConfig = new RuntimeConfigurationStore(configPath).Read();
    Check(!savedConfig.MapEnabled && savedConfig.MapUpdateCycle == 95 && !savedConfig.StatusBarEnabled, "concurrent runtime updates merge and persist");
    bool configFailed = false;
    using (var heldConfig = new FileStream(configPath, FileMode.Open, FileAccess.Read, FileShare.Read))
        try { config.Update(old => old with { MapUpdateCycle = 100 }); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { configFailed = true; }
    Check(configFailed && config.Read() == savedConfig, "failed runtime commit preserves memory and disk");
    try { config.Update(old => old with { MapUpdateCycle = 0 }); } catch (ArgumentException) { }
    Check(config.Read() == savedConfig, "invalid runtime values cannot change configuration");

    // Version 5 introduces the guide skip key. A file written before it has no such field, so the
    // deserializer supplies our default (G=71) rather than the player's choice — and if they had bound
    // G to something else, the duplicate check used to fail and the whole file was backed up as
    // corrupt. Every setting reset because we added a key is not an acceptable way to ship a feature.
    string skipKeyPath = Path.Combine(root, "runtime-skip-key.json");
    File.WriteAllText(skipKeyPath, "{\"ConfigVersion\":4,\"NearestCompletionKey\":71,\"StatusBarEnabled\":false}");
    var skipKeyConfig = new RuntimeConfigurationStore(skipKeyPath).Read();
    Check(skipKeyConfig.GuideSkipKey == 0 && skipKeyConfig.NearestCompletionKey == 71 && !skipKeyConfig.StatusBarEnabled,
        "a file written before the skip key disables the new default instead of resetting every setting");
    Check(Directory.GetFiles(root, "runtime-skip-key.json.corrupt-*").Length == 0,
        "the colliding new default is not mistaken for a corrupt configuration");
    Check(skipKeyConfig.CaptureWay == 1 && skipKeyConfig.OverlayPresentMode == 1,
        "an older file still receives the other schema migrations alongside the new-key one");
    // A file that already carries the current version was written with the field present, so a
    // collision there really is a bad file and must stay an error.
    File.WriteAllText(skipKeyPath, "{\"ConfigVersion\":5,\"NearestCompletionKey\":71,\"GuideSkipKey\":71}");
    var stored = new RuntimeConfigurationStore(skipKeyPath).Read();
    Check(stored.GuideSkipKey == 71 && stored.NearestCompletionKey == 90,
        "a file at the current version with a real duplicate falls back to defaults instead of being migrated");
    Check(Directory.GetFiles(root, "runtime-skip-key.json.corrupt-*").Length == 1,
        "a genuine duplicate at the current version is still treated as a corrupt file");
    // No collision: the new default stays.
    File.WriteAllText(skipKeyPath, "{\"ConfigVersion\":4,\"NearestCompletionKey\":90}");
    Check(new RuntimeConfigurationStore(skipKeyPath).Read().GuideSkipKey == 71,
        "a file written before the skip key keeps the new default when nothing collides with it");
    Check(RuntimeConfiguration.HotkeyFields(new RuntimeConfiguration()).Length == 7,
        "the shared hotkey field list covers every binding, so validation and migration cannot drift apart");

    if (args.Length > 0)
    {
        await MarkerIpcTests.RunAsync(Path.GetFullPath(args[0]), root, Check);
        await RoutePlanningTests.RunIpcAsync(Path.GetFullPath(args[0]), root, Check);
        await using var core = new CoreHostService(Path.GetFullPath(args[0]), new RuntimeConfigurationStore(Path.Combine(root, "runtime.json")), new LocalItemFilter(Path.Combine(root, "host-filters.json"), legacy));
        await Task.WhenAll(Enumerable.Range(0, 5).Select(_ => core.EnsureStartedAsync()));
        Check(core.IsConnected, "concurrent startup connects one session");
        foreach (var mode in new[] { 1, 2, 3, 4, 0 })
        {
            Check(await core.ConfigureAsync(directionMode: mode), $"core accepts navigation mode {mode}");
            for (var i = 0; i < 60 && core.Status.DirectionMode != mode; ++i) await Task.Delay(50);
            Check(core.Status.DirectionMode == mode && core.Configuration.DirectionMode == mode,
                $"core and preferences agree on navigation mode {mode}");
        }
        Check(await core.ConfigureAsync(markerMergeOverlapPercent: 75) && core.Configuration.MarkerMergeOverlapPercent == 75,
            "merge threshold is acknowledged by the native core and saved by the service");
        Check(!await core.ConfigureAsync(markerMergeOverlapPercent: 0) && core.Configuration.MarkerMergeOverlapPercent == 75,
            "service rejects invalid overlap without losing the persisted preference");
        await core.ConfigureAsync(mapUpdateCycle: 0);
        Check(core.LastFault.Length > 0 && core.Status.CoreState != "faulted", "rejected command is visible without faulting runtime");
        await core.ConfigureAsync(mapUpdateCycle: 95, mapEnabled: false, statusBarEnabled: false);
        Check(core.Configuration.MapUpdateCycle == 95 && !core.Configuration.MapEnabled, "service owns persisted runtime configuration");
        Check(await core.ConfigureAsync(autoReplanEnabled: true), "real-time planning configuration is acknowledged by the native core");
        Check((await core.ExecuteRoutePlanningAsync("state")).AutoReplanEnabled && core.Configuration.AutoReplanEnabled,
            "native route state and durable frontend preference agree after enabling real-time planning");
        Check(!await core.ConfigureAsync(autoReplanEnabled: false, expectedAutoReplanEnabled: false) && core.Configuration.AutoReplanEnabled,
            "stale toolbar toggle cannot overwrite a newer real-time planning setting");
        Check(!await core.ConfigureAsync(autoReplanEnabled: false, expectedAutoReplanProfile: "another-profile") && core.Configuration.AutoReplanEnabled,
            "toolbar request from a previous profile cannot change the active preference");
        Check(await core.ConfigureAsync(gapFillModeEnabled:true), "gap-fill configuration acknowledged by native host");
        Check((await core.ExecuteRoutePlanningAsync("state")).GapFillModeEnabled, "gap-fill native snapshot agrees with persisted preference");
        Check(!await core.ConfigureAsync(gapFillModeEnabled:false,expectedGapFillModeEnabled:false), "stale gap-fill click rejected");
        await core.StopRuntimeAsync();
        Check((await core.ExecuteRoutePlanningAsync("state")).GapFillModeEnabled, "stopping navigation/runtime does not clear gap-fill preference");
        await core.ConfigureAsync(gapFillModeEnabled:false);
        Check(core.IsConnected, "stop while idle retains the connection");
        // The hand-drawn route surface used to be three one-way commands of its own; it is now a
        // kind of route inside the shared store, so a hostile identifier goes through the same
        // fence as any other route operation. A refused route command both surfaces a fault and
        // throws, which is the contract the toolbar relies on.
        core.LastFault = string.Empty;
        string traversalRefusal = "";
        try { await core.ExecuteRoutePlanningAsync("load", new { routeId = "../escape", profileId = "local" }); }
        catch (InvalidOperationException error) { traversalRefusal = error.Message; }
        Check(traversalRefusal.Length > 0 && core.LastFault.Length > 0,
            "route traversal is refused by the native host and surfaced to the caller");
        core.LastFault = string.Empty;
        string missingRefusal = "";
        try
        {
            await core.ExecuteRoutePlanningAsync("load", new { routeId = "no-such-route-" + Guid.NewGuid().ToString("N"), profileId = "local" });
        }
        catch (InvalidOperationException error) { missingRefusal = error.Message; }
        Check(missingRefusal.Length > 0, "loading a route that is not there is reported instead of silently succeeding");
        await Task.WhenAll(core.RestartAsync(), core.ConfigureAsync(minMapUpdateCycle: 90));
        Check(!core.Configuration.MapEnabled && core.Configuration.MapUpdateCycle == 95 && core.Configuration.MinMapUpdateCycle == 90, "restart preserves and merges configuration");
        Check(core.IsConnected, "restart and configuration are serialized");
        Check(core.Configuration.MarkerMergeOverlapPercent == 75 &&
            new RuntimeConfigurationStore(Path.Combine(root, "runtime.json")).Read().MarkerMergeOverlapPercent == 75,
            "merge threshold survives core restart and unrelated configuration updates");
        Check(core.Configuration.AutoReplanEnabled && (await core.ExecuteRoutePlanningAsync("state")).AutoReplanEnabled,
            "real-time preference survives core restart and configuration merge");
        await Task.WhenAll(core.ShutdownAsync(), core.ShutdownAsync());
        Check(!core.IsConnected, "repeated shutdown completes");
        await core.EnsureStartedAsync();
        Check(core.IsConnected, "fresh startup after shutdown");
        await core.ShutdownAsync();
        await core.DisposeAsync();
        await core.EnsureStartedAsync();
        Check(!core.IsConnected, "application exit disposal prevents late commands from starting another core");

        // Exercise a client that sends requests but never consumes host events.
        string pipeName = "IMao.Test." + Guid.NewGuid().ToString("N");
        using var process = Process.Start(new ProcessStartInfo
        {
            FileName = Path.Combine(Path.GetFullPath(args[0]), "IMao-CoreHost.exe"),
            Arguments = "--pipe " + pipeName, WorkingDirectory = Path.GetFullPath(args[0]),
            UseShellExecute = false, CreateNoWindow = true
        })!;
        try
        {
            using var pipe = new NamedPipeClientStream(".", pipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
            await pipe.ConnectAsync(5000);
            using var writer = new StreamWriter(pipe, new UTF8Encoding(false), leaveOpen: true) { AutoFlush = true };
            string message = JsonSerializer.Serialize(new { version = 1, type = new string('x', 4096), requestId = "flood" });
            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(10));
            try
            {
                for (int i = 0; i < 80; ++i) await writer.WriteLineAsync(message.AsMemory(), timeout.Token);
            }
            catch (IOException) { } // Expected when the host disconnects the stalled client.
            await process.WaitForExitAsync(timeout.Token);
            Check(process.ExitCode == 0, "host exits cleanly when client stops reading a full pipe");
        }
        finally
        {
            if (!process.HasExited) { process.Kill(entireProcessTree: true); await process.WaitForExitAsync(); }
        }
    }
    // Fixing ResourceSessionPaths is process-wide; run this after all existing service/host fixtures.
    await ResourceSnapshotIntegrationTests.RunAsync(root, Check);
    Console.WriteLine("All managed runtime tests passed.");
}
finally
{
    Directory.Delete(root, recursive: true);
}
