using IMao_WinUI.Core.Helpers;
using IMao_WinUI.Contracts.Services;
using IMao_WinUI.Helpers;
using IMao_WinUI.Models;
using IMao_WinUI.Services;
using IMao_WinUI.Core.KuroSync;
using IMao_WinUI.Core.Updates;
using IMao_WinUI.ViewModels;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Text;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using System.ComponentModel;

namespace IMao_WinUI.Views;

public sealed partial class SettingsPage : Page
{
    private readonly CoreHostService coreHost;
    private readonly GamepadInputService gamepad;
    private bool restoringGamepad, savingGamepad;
    private bool saving;
    private bool subscribed;
    private bool restoringRuntime = true, savingRuntime;
    private readonly UpdateUiController updates;
    private readonly KuroProgressSyncService kuroSync;
    private readonly KuroAutoSyncService kuroAutoSync;
    private readonly KuroWebDavCredentialSyncService kuroWebDav;
    private readonly ILocalSettingsService kuroSettings;
    private KuroSyncComparison? kuroSyncComparison;
    private bool restoringKuroSync = true;
    private bool restoringKuroAutoSync = true;
    private bool kuroSyncShowSynced;
    private bool kuroSyncShowAll;
    private const string KuroSyncStateKey = KuroSyncSettings.State;
    private const string KuroSyncShowSyncedKey = KuroSyncSettings.ShowSynced;
    private const string KuroSyncShowAllKey = KuroSyncSettings.ShowAllRegions;
    private bool kuroSyncWorldExpanded;
    private bool restoringUpdates;
    private bool restoringRegions = true;
    /// <summary>Set while a trigger-range write is in flight, so the two boxes cannot race each other.</summary>
    private bool savingRange;
    public SettingsViewModel ViewModel { get; }
    private static readonly int[] SupportedKeys = Enumerable.Range(0, 124).Where(RuntimeConfiguration.IsSupportedHotkey).ToArray();

    public SettingsPage()
    {
        ViewModel = App.GetService<SettingsViewModel>();
        coreHost = App.GetService<CoreHostService>();
        gamepad = App.GetService<GamepadInputService>();
        updates = App.GetService<UpdateUiController>();
        kuroSync = App.GetService<KuroProgressSyncService>();
        kuroAutoSync = App.GetService<KuroAutoSyncService>();
        kuroWebDav = App.GetService<KuroWebDavCredentialSyncService>();
        kuroSettings = App.GetService<ILocalSettingsService>();
        InitializeComponent();
        RestoreRuntime();
        RenderUpdates();
        var choices = SupportedKeys.Select(RuntimeConfiguration.HotkeyName).ToArray();
        NearestCompletionKey.ItemsSource = choices;
        ManualRouteKey.ItemsSource = choices;
        CurrentTargetGuideKey.ItemsSource = choices;
        GuideSkipKey.ItemsSource = choices;
        GuidePreviousImageKey.ItemsSource = choices;
        GuideNextImageKey.ItemsSource = choices;
        ToggleEnabledKey.ItemsSource = choices;
        Loaded += (_, _) =>
        {
            if (!subscribed) { coreHost.PropertyChanged += CoreHost_PropertyChanged; gamepad.PropertyChanged += Gamepad_PropertyChanged; updates.PropertyChanged += Updates_Changed; kuroAutoSync.PropertyChanged += KuroAutoSync_Changed; subscribed = true; }
            RenderUpdates();
            RenderKuroAutoSync();
            RestoreBindings(); RestoreRuntime();
            // Probe once per session the first time the page is shown; after that the refresh button is the
            // only thing that spends requests, so opening settings twice is not two rounds of network calls.
            if (updates.ConnectivityCheckedAt is null) _ = updates.RefreshConnectivityAsync();
            RenderLocalAccounts();
            RenderSyncLedger();
            RestoreWebDavSettings();
            _ = RestoreKuroSyncAsync();
            _ = RestoreCloseWindowActionAsync();
            if (!string.IsNullOrWhiteSpace(RequestedCategory)) { ApplySettingsCategory(RequestedCategory!); RequestedCategory = null; }
        };
        Unloaded += (_, _) =>
        {
            if (subscribed) { coreHost.PropertyChanged -= CoreHost_PropertyChanged; gamepad.PropertyChanged -= Gamepad_PropertyChanged; updates.PropertyChanged -= Updates_Changed; kuroAutoSync.PropertyChanged -= KuroAutoSync_Changed; subscribed = false; }
        };
    }

    private void CoreHost_PropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(CoreHostService.Configuration)) { RenderBindings(); RestoreGamepad(); RestoreRuntime(); }
        else if (e.PropertyName == nameof(CoreHostService.Status)) { RestoreRuntime(); if (RegionList is not null) RenderRegions(); }
    }

    private void Updates_Changed(object? sender, PropertyChangedEventArgs e) => RenderUpdates();
    private void RenderUpdates()
    {
        restoringUpdates = true;
        try
        {
            UpdateVersions.Text = UiText.Format($"程序 {updates.ProgramVersion}  ·  地图资源 {updates.ResourceVersion}");
            // One line, not two: a source that starts being named after the first check would otherwise make the
            // card grow a row the moment it has something to say.
            UpdateLastChecked.Text = UiText.Format($"上次检查：{updates.LastCheckedText}")
                + (updates.UpdateSourceText.Length > 0 ? "　·　" + updates.UpdateSourceText : "");
            AutomaticUpdateCheck.IsOn = updates.AutoCheckEnabled;
            CheckUpdatesButton.IsEnabled = ImportResourcesButton.IsEnabled = !updates.Busy;
            InstallResourcesButton.IsEnabled = !updates.Busy && updates.ResourceAvailable;
            RollbackResourcesButton.IsEnabled = !updates.Busy && updates.CanRollback && !updates.HasPending;
            RepairUpdateStateButton.Visibility = updates.CanRepairState ? Visibility.Visible : Visibility.Collapsed;
            RepairUpdateStateButton.IsEnabled = !updates.Busy;
            DownloadProgramButton.Visibility = updates.AppUpdateAvailable ? Visibility.Visible : Visibility.Collapsed;
            DownloadProgramButton.Content = updates.ProgramDownloadText;
            DownloadProgramButton.IsEnabled = !updates.Busy && !updates.ProgramPending && !updates.ProgramDownloadBlocked;
            // Disabled rather than turned into "打开程序下载页": under the mirror source the release page is an
            // address the player chose this source to avoid, so a missing CDK has to be named, not routed around.
            ToolTipService.SetToolTip(DownloadProgramButton, updates.ProgramDownloadBlocked
                ? UiText.Get("Mirror酱 下载需要 CDK：请在下面填写，或把下载源改成 GitHub。")
                : null);
            // Only ever shown for the one state it resolves: the mirror answered with a version the signed
            // catalog has already moved past, so there is nothing to download from where the player is.
            SwitchDownloadSourceButton.Visibility = updates.MirrorBehind ? Visibility.Visible : Visibility.Collapsed;
            SwitchDownloadSourceButton.IsEnabled = !updates.Busy;
            RestartProgramButton.Visibility = updates.ProgramPending ? Visibility.Visible : Visibility.Collapsed;
            RestartProgramButton.IsEnabled = !updates.Busy;
            RollbackProgramButton.Visibility = updates.CanRollbackProgram ? Visibility.Visible : Visibility.Collapsed;
            RollbackProgramButton.IsEnabled = !updates.Busy;
            CancelUpdateButton.Visibility = updates.Busy ? Visibility.Visible : Visibility.Collapsed;
            ResourceUpdateProgress.Visibility = updates.Busy ? Visibility.Visible : Visibility.Collapsed;
            ResourceUpdateProgress.IsIndeterminate = updates.ProgressIndeterminate;
            ResourceUpdateProgress.Value = updates.ProgressPercent;
            // "下载来源" and "正在进行" are written here rather than in the view model so both cards that draw a
            // bar keep the same wording, and the source row collapses entirely when the operation has no
            // transport to name (installing map resources, for instance).
            var sourceLine = updates.Busy && updates.ProgressSource.Length > 0 ? UiText.Get("下载来源：") + updates.ProgressSource : "";
            ResourceUpdateSource.Text = sourceLine;
            ResourceUpdateSource.Visibility = sourceLine.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            var stageLine = updates.ProgressText.Length > 0 ? UiText.Get("正在进行：") + updates.ProgressText : "";
            ResourceUpdateProgressText.Text = stageLine;
            ResourceUpdateProgressText.Visibility = stageLine.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            ResourceUpdateNotes.Text = updates.Notes;
            ResourceUpdateNotes.Visibility = string.IsNullOrEmpty(updates.Notes) ? Visibility.Collapsed : Visibility.Visible;
            ResourceUpdateMessage.Severity = updates.Failed ? InfoBarSeverity.Warning : updates.HasPending ? InfoBarSeverity.Success : InfoBarSeverity.Informational;
            ResourceUpdateMessage.Message = updates.ProgramPending && !updates.Failed ? UiText.Get("程序更新已准备完成，可点击“退出并更新”，也可稍后重新打开。") : updates.HasPending && !updates.Failed ? UiText.Get("资源已准备完成，退出并重新打开软件后生效。") : updates.Message;
            RenderMirrorChyan();
            RenderDownloadSource();
            RenderConnectivity();
            RenderRegions();
        }
        finally { restoringUpdates = false; }
    }

    /// <summary>
    /// Rebuilds the per-region rows from what is installed plus the selection. Rows are built in code
    /// because the list of regions is a property of the installation, not of a fixed layout.
    /// </summary>
    private void RenderRegions(bool force = false)
    {
        // A failure while building the region list must not take the settings page, or the program, down with
        // it: the rest of the page is still usable, and the reason ends up in the log.
        try { RenderRegionsCore(force); }
        catch (Exception error)
        {
            AppendStartupLog("region-render-failed " + error);
            ClearRegionRows();
            RegionSummary.Text = "";
            RegionHint.Visibility = Visibility.Collapsed;
            RegionMessage.IsOpen = true;
            RegionMessage.Severity = InfoBarSeverity.Error;
            RegionMessage.Message = UiText.Get("区域列表渲染失败：") + error.Message;
        }
    }

    private static void AppendStartupLog(string line)
    {
        try
        {
            string directory = Path.Combine(Helpers.UserDataPaths.Root, "Logs");
            Directory.CreateDirectory(directory);
            File.AppendAllText(Path.Combine(directory, "startup.log"), $"{DateTimeOffset.UtcNow:O} {line}{Environment.NewLine}");
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
    }

    /// <summary>
    /// One region's row, kept between renders so a redraw only rewrites the text and the switch instead of
    /// tearing the list down and building it again. Rebuilding on every property change is what made the
    /// switches flicker while a check or an install was running.
    /// </summary>
    private sealed class RegionRow
    {
        public required TextBlock Name { get; init; }
        public required TextBlock Detail { get; init; }
        public required ToggleSwitch Toggle { get; init; }
        /// <summary>删除 or 下载, decided on every render: a region can be removed and re-downloaded while the row stays.</summary>
        public required Button Action { get; init; }
        /// <summary>What this row currently describes, so its button knows which operation it is offering.</summary>
        public RegionEntry? Entry { get; set; }
    }

    private readonly Dictionary<string, RegionRow> regionRows = new(StringComparer.Ordinal);
    private readonly List<string> regionRowOrder = [];
    /// <summary>
    /// One country's collapsible group, kept between renders exactly like the rows inside it: a group the
    /// player collapsed stays collapsed while a check or an install rewrites the list.
    /// </summary>
    private sealed class RegionGroup
    {
        public required Expander Expander { get; init; }
        public required TextBlock Summary { get; init; }
        public required StackPanel Rows { get; init; }
    }

    private readonly Dictionary<string, RegionGroup> regionGroups = new(StringComparer.Ordinal);
    /// <summary>What the player opened or closed, by country. Rebuilding the groups must not reopen them.</summary>
    private readonly Dictionary<string, bool> regionGroupExpanded = new(StringComparer.Ordinal);
    // A region whose switch the player just moved. While the operation that follows is running, the stored
    // selection does not yet describe what the player asked for, so the switch must not be snapped back.
    private readonly HashSet<string> pendingRegionSwitches = new(StringComparer.Ordinal);
    private IReadOnlyList<RegionEntry>? regionEntries;
    private DateTimeOffset regionEntriesAt = DateTimeOffset.MinValue;
    private static readonly TimeSpan RegionEntriesLifetime = TimeSpan.FromMilliseconds(400);

    /// <summary>
    /// The region list, recomputed no more often than it can meaningfully change. Sizes are read from disk,
    /// so recomputing on every property change of the update controller made the list stutter while the core
    /// was loading packs or a download was reporting progress.
    /// </summary>
    private IReadOnlyList<RegionEntry> CurrentRegionEntries(bool force)
    {
        if (regionEntries is not null && !force)
        {
            // During an install the sizes change continuously and the numbers are not worth re-reading for
            // every progress tick; the list is refreshed once the operation finishes.
            if (updates.Busy || DateTimeOffset.UtcNow - regionEntriesAt < RegionEntriesLifetime) return regionEntries;
        }
        regionEntries = updates.Regions();
        regionEntriesAt = DateTimeOffset.UtcNow;
        return regionEntries;
    }

    private void RenderRegionsCore(bool force)
    {
        // The list comes from what is installed plus the selection file, so it is complete on the first
        // frame. A check only tells us whether a newer copy can be downloaded, which is why nothing here
        // waits for one.
        var entries = CurrentRegionEntries(force);
        restoringRegions = true;
        try
        {
            // The core reports what it is doing while it loads the region packs, which is the slowest part
            // of a start and otherwise looks like nothing is happening.
            var status = coreHost.Status;
            RegionCoreState.Text = status.ResourcesReady
                ? ""
                : UiText.Format($"核心：{status.DisplayState}（{status.Message}）");
            RegionCoreState.Visibility = string.IsNullOrEmpty(RegionCoreState.Text) ? Visibility.Collapsed : Visibility.Visible;
            if (entries.Count == 0)
            {
                ClearRegionRows();
                RegionSummary.Text = "";
                RegionHint.Text = UiText.Get("没有找到任何区域地图资源。请点「检查更新」或重新安装程序。");
                RegionHint.Visibility = Visibility.Visible;
                RenderRegionProgress();
                return;
            }

            var enabled = entries.Count(entry => entry.Selected);
            long local = entries.Where(entry => entry.State is RegionState.Bundled or RegionState.Downloaded).Sum(entry => entry.Size);
            long downloaded = entries.Where(entry => entry.State == RegionState.Downloaded).Sum(entry => entry.Size);
            var missing = entries.Where(entry => entry.State == RegionState.NotInstalled).ToList();
            long pending = missing.Where(entry => entry.Selected).Sum(entry => entry.Size);
            RegionSummary.Text = UiText.Format($"已启用 {enabled} / {entries.Count} 个区域  ·  本机副本共 {FormatBytes(local)}")
                + (downloaded > 0 ? UiText.Format($"（其中下载来的 {FormatBytes(downloaded)}）") : "")
                + (pending > 0 ? UiText.Format($"  ·  已启用但尚未安装的 {FormatBytes(pending)}，点行尾「下载」即可获取") : "");
            RegionHint.Text = UiText.Get("「停用」只停止加载该区域，文件保留，重新启用立刻生效；「删除」会把本机副本从磁盘上删掉、腾出空间，之后点「下载」可以再取回。")
                + (missing.Count > 0 ? UiText.Get(" 未安装的区域行尾是「下载」。") : "");
            RegionHint.Visibility = Visibility.Visible;

            // A row is only built once. Rows are reused for as long as the same regions are listed; a region
            // appearing, disappearing or moving to another country is the only thing that changes the
            // structure of the list.
            if (regionRowOrder.Count != entries.Count || !entries.Select(RegionRowKey).SequenceEqual(regionRowOrder, StringComparer.Ordinal))
                BuildRegionRows(entries);

            // Totals per country, so a collapsed group still says what it holds.
            var groups = new Dictionary<string, (int Enabled, int Total, long Local)>(StringComparer.Ordinal);
            foreach (var entry in entries)
            {
                var row = regionRows[entry.PackageId];
                row.Name.Text = GameText.Display(entry.Name);
                row.Detail.Text = DescribeRegion(entry);
                // A switch the player just moved keeps its position until the operation it started reports
                // back; otherwise the first progress tick would visibly snap it back to the old value.
                if (!pendingRegionSwitches.Contains(entry.PackageId) && row.Toggle.IsOn != entry.Selected) row.Toggle.IsOn = entry.Selected;
                // Turning a region off always works, and so does turning on anything whose bytes are here. A
                // region that is neither installed nor offered by the update channel could only fail, so the
                // switch waits for a check instead of failing after the player moved it.
                row.Toggle.IsEnabled = !updates.Busy &&
                    (entry.Selected || entry.State != RegionState.NotInstalled || entry.Downloadable);
                row.Entry = entry;
                UpdateRegionAction(row.Action, entry);
                string key = RegionGroupKey(entry);
                var totals = groups.GetValueOrDefault(key);
                groups[key] = (totals.Enabled + (entry.Selected ? 1 : 0), totals.Total + 1,
                    totals.Local + (entry.State is RegionState.Bundled or RegionState.Downloaded ? entry.Size : 0));
            }
            foreach (var (country, group) in regionGroups)
            {
                var totals = groups.GetValueOrDefault(country);
                group.Summary.Text = totals.Total == 0 ? "" : UiText.Format($"已启用 {totals.Enabled} / {totals.Total}")
                    + (totals.Local > 0 ? UiText.Format($"  ·  本机 {FormatBytes(totals.Local)}") : "");
            }
            RenderRegionProgress();
        }
        finally { restoringRegions = false; }
    }

    /// <summary>
    /// Builds the row objects for the current region list, replacing any previous ones. Rows are grouped
    /// under the Kuro country they belong to, in the order the catalog sorted them, each group collapsible:
    /// that is how the official map lists regions, and it keeps thirteen rows from filling the page.
    /// </summary>
    private void BuildRegionRows(IReadOnlyList<RegionEntry> entries)
    {
        // Remember what the player opened or closed before the groups go away: rebuilding the structure
        // must not reopen a country they collapsed.
        foreach (var (country, previous) in regionGroups) regionGroupExpanded[country] = previous.Expander.IsExpanded;
        ClearRegionRows();
        foreach (var entry in entries)
        {
            string country = RegionGroupKey(entry);
            if (!regionGroups.TryGetValue(country, out var group)) regionGroups[country] = group = BuildRegionGroup(country);
            group.Rows.Children.Add(BuildRegionRow(entry));
            regionRowOrder.Add(RegionRowKey(entry));
        }
    }

    private static string RegionGroupKey(RegionEntry entry) => entry.Country.Length > 0 ? entry.Country : UiText.Get("其他区域");
    private static string RegionRowKey(RegionEntry entry) => RegionGroupKey(entry) + "\u001f" + entry.PackageId;

    /// <summary>One country's group: a header that stays readable while collapsed, and the rows beneath it.</summary>
    private RegionGroup BuildRegionGroup(string country)
    {
        var name = new TextBlock { Text = GameText.Display(UiText.Get(country)), VerticalAlignment = VerticalAlignment.Center,
            FontWeight = Microsoft.UI.Text.FontWeights.SemiBold };
        var summary = new TextBlock { VerticalAlignment = VerticalAlignment.Center };
        if (Application.Current.Resources.TryGetValue("IMaoSecondaryTextStyle", out var style) && style is Style textStyle)
            summary.Style = textStyle;
        var header = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10, VerticalAlignment = VerticalAlignment.Center };
        header.Children.Add(name);
        header.Children.Add(summary);
        var rows = new StackPanel { Spacing = 6 };
        var expander = new Expander
        {
            Header = header,
            Content = rows,
            HorizontalAlignment = HorizontalAlignment.Stretch,
            HorizontalContentAlignment = HorizontalAlignment.Stretch,
            // Collapsed by default: thirteen rows at once is what made the list hard to read, and a
            // country header still says what it holds. What the player opens or closes is remembered
            // for the rest of the session.
            IsExpanded = regionGroupExpanded.GetValueOrDefault(country, false),
        };
        RegionList.Children.Add(expander);
        return new RegionGroup { Expander = expander, Summary = summary, Rows = rows };
    }

    private Grid BuildRegionRow(RegionEntry entry)
    {
        var label = new TextBlock { Text = GameText.Display(entry.Name), VerticalAlignment = VerticalAlignment.Center, TextWrapping = TextWrapping.Wrap };
        var detail = new TextBlock { VerticalAlignment = VerticalAlignment.Center };
        if (Application.Current.Resources.TryGetValue("IMaoSecondaryTextStyle", out var style) && style is Style textStyle)
            detail.Style = textStyle;
        var text = new StackPanel { Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
        text.Children.Add(label);
        text.Children.Add(detail);
        var toggle = new ToggleSwitch
        {
            IsOn = entry.Selected,
            OnContent = UiText.Get("已启用"),
            OffContent = UiText.Get("已停用"),
            Tag = entry.PackageId,
            VerticalAlignment = VerticalAlignment.Center,
        };
        toggle.Toggled += RegionToggle_Toggled;
        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, VerticalAlignment = VerticalAlignment.Center };
        actions.Children.Add(toggle);
        // One button per row whose job depends on the state: it deletes bytes that are here and downloads
        // the ones that are not. Building it once and deciding on every render is what keeps a reused row
        // from keeping a button that no longer applies.
        var action = new Button { Tag = entry.PackageId, VerticalAlignment = VerticalAlignment.Center };
        if (Application.Current.Resources.TryGetValue("IMaoSecondaryButtonStyle", out var buttonStyle) && buttonStyle is Style secondary)
            action.Style = secondary;
        action.Click += RegionAction_Click;
        actions.Children.Add(action);
        var row = new Grid { ColumnSpacing = 12 };
        row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        row.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        Grid.SetColumn(text, 0);
        Grid.SetColumn(actions, 1);
        row.Children.Add(text);
        row.Children.Add(actions);
        regionRows[entry.PackageId] = new RegionRow { Name = label, Detail = detail, Toggle = toggle, Action = action };
        return row;
    }

    /// <summary>
    /// Decides what the row's action button offers right now: 下载 for a region whose bytes are not on this
    /// machine, 删除 for one that has a local copy. The button is always there for a missing region and only
    /// disabled until a check has confirmed the region can be fetched, so the interface shows what is
    /// possible instead of leaving the space empty.
    /// </summary>
    private void UpdateRegionAction(Button action, RegionEntry entry)
    {
        bool missing = entry.State == RegionState.NotInstalled;
        bool delete = entry.State is RegionState.Bundled or RegionState.Downloaded;
        action.Visibility = missing || delete ? Visibility.Visible : Visibility.Collapsed;
        action.Content = missing ? UiText.Get("下载") : UiText.Get("删除");
        action.IsEnabled = !updates.Busy && (missing ? entry.Downloadable : entry.Deletable);
        ToolTipService.SetToolTip(action, missing
            ? entry.Downloadable
                ? UiText.Format($"下载该区域（约 {FormatBytes(entry.Size)}）并启用它，退出并重新打开软件后生效。")
                : UiText.Get("先点上方「检查更新」，确认能从更新渠道获取这个区域之后即可下载。")
            : entry.Deletable
                ? UiText.Format($"从磁盘上删除本机副本，腾出 {FormatBytes(entry.Size)}。之后可以再点「下载」取回。")
                : UiText.Get("这个区域本机没有副本。"));
    }

    private void ClearRegionRows()
    {
        RegionList.Children.Clear();
        regionRows.Clear();
        regionRowOrder.Clear();
        regionGroups.Clear();
    }

    private void RenderRegionProgress()
    {
        RegionProgress.Visibility = updates.Busy ? Visibility.Visible : Visibility.Collapsed;
        // Same two rules as the card above, so both bars behave the same way: a stage without a measurable unit
        // shows the bar as working rather than at zero, and the stage line carries the same wording.
        RegionProgress.IsIndeterminate = updates.ProgressIndeterminate;
        RegionProgress.Value = updates.ProgressPercent;
        var stageLine = updates.ProgressText.Length > 0 ? UiText.Get("正在进行：") + updates.ProgressText : "";
        RegionProgressText.Text = stageLine;
        RegionProgressText.Visibility = stageLine.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        RegionMessage.IsOpen = updates.Failed;
        RegionMessage.Severity = InfoBarSeverity.Warning;
        RegionMessage.Message = updates.Failed ? updates.Message : "";
    }

    /// <summary>
    /// The second line of a region row: what the local copy is and how big it is. A region that is only
    /// available for download reports the download size instead, so every row shows a number.
    /// </summary>
    private static string DescribeRegion(RegionEntry entry)
    {
        if (entry.State == RegionState.NotInstalled)
            return entry.Downloadable ? UiText.Format($"未安装 · 下载约 {FormatBytes(entry.Size)}") : UiText.Get("未安装");
        return $"{StateText(entry.State)} · {FormatBytes(entry.Size)}";
    }

    private static string StateText(RegionState state) => state switch
    {
        RegionState.Bundled => UiText.Get("内置"),
        RegionState.Downloaded => UiText.Get("已下载"),
        _ => UiText.Get("未下载"),
    };

    private static string FormatBytes(long bytes) => bytes >= 1048576
        ? $"{bytes / 1048576.0:F1} MB"
        : bytes > 0 ? $"{bytes / 1024.0:F0} KB" : "0 MB";

    /// <summary>
    /// Applies one region's switch. Enabling downloads it when nothing local carries it; disabling stops
    /// loading it without touching the files.
    /// </summary>
    private async void RegionToggle_Toggled(object sender, RoutedEventArgs e)
    {
        if (restoringRegions || !IsLoaded || sender is not ToggleSwitch toggle || toggle.Tag is not string packageId) return;
        // Hold the switch where the player put it for the duration of the operation, then re-read the
        // selection: if the operation failed, this is what snaps the switch back.
        pendingRegionSwitches.Add(packageId);
        try { await (toggle.IsOn ? updates.EnableRegionAsync(packageId) : updates.DisableRegionAsync(packageId)); }
        catch (Exception error) { updates.ShowError(error); }
        finally { pendingRegionSwitches.Remove(packageId); RenderRegions(force: true); }
    }

    /// <summary>
    /// The row's one action button. A region whose bytes are here is deleted; one that is only available from
    /// the channel is downloaded and turned on, which is what the player asking for it means. Downloading no
    /// longer requires knowing to toggle the switch off and on again.
    /// </summary>
    private async void RegionAction_Click(object sender, RoutedEventArgs e)
    {
        if (restoringRegions || sender is not Button button || button.Tag is not string packageId) return;
        if (!regionRows.TryGetValue(packageId, out var row) || row.Entry is not { } entry) return;
        try
        {
            if (entry.State == RegionState.NotInstalled) await updates.EnableRegionAsync(packageId);
            else await updates.DeleteRegionAsync(packageId);
        }
        catch (Exception error) { updates.ShowError(error); }
        finally { RenderRegions(force: true); }
    }
    private async void AutomaticUpdateCheck_Toggled(object sender, RoutedEventArgs e)
    { if (!restoringUpdates && IsLoaded) await updates.SetAutoCheckAsync(AutomaticUpdateCheck.IsOn); }
    private async void CheckUpdates_Click(object sender, RoutedEventArgs e) => await updates.CheckAsync();
    private async void InstallResources_Click(object sender, RoutedEventArgs e) => await updates.InstallAsync();
    private async void ImportResources_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            string? path = IMao_WinUI.Helpers.ResourcePackagePicker.Pick(WinRT.Interop.WindowNative.GetWindowHandle(App.MainWindow));
            if (path is not null) await updates.ImportAsync(path);
        }
        catch (Exception error) { updates.ShowError(error); }
    }
    private async void RollbackResources_Click(object sender, RoutedEventArgs e) => await updates.RollbackAsync();
    private async void RepairUpdateState_Click(object sender, RoutedEventArgs e) => await updates.RepairAsync();
    private async void DownloadProgram_Click(object sender, RoutedEventArgs e) => await updates.DownloadProgramAsync(ConfirmWholePackageAsync);

    /// <summary>
    /// MirrorChyan builds its incremental package on demand, so the first answer for a version pair is the
    /// whole archive. Ours is close to a gigabyte, which is worth a question rather than a surprise.
    /// </summary>
    private async Task<bool> ConfirmWholePackageAsync(string question)
    {
        var dialog = new ContentDialog
        {
            Title = UiText.Get("下载完整程序包"),
            Content = question,
            PrimaryButtonText = UiText.Get("继续下载"),
            CloseButtonText = UiText.Get("取消"),
            DefaultButton = ContentDialogButton.Primary,
            XamlRoot = XamlRoot
        };
        return await dialog.ShowAsync() == ContentDialogResult.Primary;
    }

    /// <summary>
    /// The CDK is never put back into the control. The page says whether one is stored and what its last four
    /// characters are, so an empty box always means "leave what is there alone".
    /// </summary>
    private void RenderMirrorChyan()
    {
        MirrorChyanCdkState.Text = updates.CdkStateText;
        MirrorChyanCdkBox.IsEnabled = SaveCdkButton.IsEnabled = ClearCdkButton.IsEnabled = !updates.Busy;
        ClearCdkButton.IsEnabled = !updates.Busy && updates.CdkConfigured;
    }

    /// <summary>
    /// Which of the two sources is selected, written into the two radio buttons. Restoring them happens inside
    /// the render, so the flag stops a redraw from being read back as the player clicking a source - the same
    /// shape the automatic-check switch uses, and here it also keeps a stored choice from being rewritten on
    /// every repaint. No summary line: the pair says which one is on, and the CDK line below says whether that
    /// choice can actually download anything.
    /// </summary>
    private void RenderDownloadSource()
    {
        SourceGitHubOption.IsEnabled = SourceMirrorOption.IsEnabled = !updates.Busy;
        SourceGitHubOption.IsChecked = updates.DownloadSource == UpdateDownloadSource.GitHub;
        SourceMirrorOption.IsChecked = updates.DownloadSource == UpdateDownloadSource.MirrorChyan;
    }

    private async void DownloadSourceOption_Checked(object sender, RoutedEventArgs e)
    {
        if (restoringUpdates || !IsLoaded) return;
        var source = ReferenceEquals(sender, SourceMirrorOption) ? UpdateDownloadSource.MirrorChyan : UpdateDownloadSource.GitHub;
        if (source == updates.DownloadSource) return;
        await updates.SelectDownloadSourceAsync(source);
        RenderUpdates();
    }

    private async void SwitchDownloadSource_Click(object sender, RoutedEventArgs e)
    {
        await updates.SwitchToGitHubAsync();
        RenderUpdates();
    }

    /// <summary>
    /// Renders the download-source chips from the last probe. A chip has three states, which is why a probe's
    /// reachability is nullable: reachable, not reachable, and "the question does not apply yet" - a mirror that
    /// answers but has no CDK configured is neither a success nor a failure. The chip of the source in use is
    /// outlined, because which one is selected is a different question from whether it answers.
    /// </summary>
    private void RenderConnectivity()
    {
        var probes = updates.Connectivity;
        RenderProbe(probes.FirstOrDefault(probe => probe.Name == "GitHub"), GitHubSourceChip, GitHubSourceMark, GitHubSourceStatus, !updates.UsesMirror);
        RenderProbe(probes.FirstOrDefault(probe => probe.Name == UpdateDownloadSourceText.Name(UpdateDownloadSource.MirrorChyan)), MirrorSourceChip, MirrorSourceMark, MirrorSourceStatus, updates.UsesMirror);
        RefreshConnectivityButton.IsEnabled = !updates.ProbingConnectivity;
        ConnectivitySummary.Text = updates.ProbingConnectivity ? UiText.Get("正在测试两个下载源能不能连上…")
            : updates.ConnectivityCheckedAt is { } at
                ? UiText.Format($"连通性检查：{at:HH:mm:ss}　·　只测试连接，不下载内容")
                : UiText.Get("点右边的刷新按钮可以测试两个下载源能不能连上，不会下载任何内容。");
    }

    private void RenderProbe(SourceProbe? probe, Border chip, FontIcon mark, TextBlock status, bool inUse)
    {
        chip.BorderBrush = ThemedBrush(inUse ? "IMaoAccentBrush" : "IMaoBorderBrush");
        if (probe is null)
        {
            mark.Visibility = Visibility.Collapsed;
            ApplyChipStatus(status, UiText.Get("未检测"), "IMaoSecondaryTextBrush");
            ToolTipService.SetToolTip(chip, (inUse ? UiText.Get("当前下载源。") : "") + UiText.Get("还没有检测过。"));
            return;
        }
        if (probe.Reachable is not bool reachable)
        {
            mark.Visibility = Visibility.Collapsed;
            ApplyChipStatus(status, UiText.Get("未填 CDK"), "IMaoSecondaryTextBrush");
        }
        else
        {
            mark.Visibility = Visibility.Visible;
            mark.Glyph = reachable ? "\uE73E" : "\uE711";
            mark.Foreground = ThemedBrush(reachable ? "IMaoSuccessBrush" : "IMaoDangerBrush");
            ApplyChipStatus(status, reachable ? UiText.Get("可用") : UiText.Get("连不上"), reachable ? "IMaoSuccessBrush" : "IMaoDangerBrush");
        }
        ToolTipService.SetToolTip(chip, (inUse ? UiText.Get("当前下载源。") : "") + probe.Detail);
    }

    private static void ApplyChipStatus(TextBlock status, string text, string brushKey)
    {
        status.Text = text;
        status.Foreground = ThemedBrush(brushKey);
    }

    private static Brush ThemedBrush(string key) => (Brush)Application.Current.Resources[key];

    private async void RefreshConnectivity_Click(object sender, RoutedEventArgs e)
    {
        await updates.RefreshConnectivityAsync();
        RenderUpdates();
    }

    private void SaveCdk_Click(object sender, RoutedEventArgs e)
    {
        updates.SaveCdk(MirrorChyanCdkBox.Password);
        // The value lives in the encrypted store now; keeping a copy in a control would only be one more place
        // it could end up in a screenshot or a crash dump.
        MirrorChyanCdkBox.Password = string.Empty;
        RenderUpdates();
        // The Mirror酱 chip is about whether that service can serve *this* installation, so a new key changes
        // the answer and the row is re-probed rather than left showing the old one.
        _ = updates.RefreshConnectivityAsync();
    }

    private void ClearCdk_Click(object sender, RoutedEventArgs e)
    {
        updates.ClearCdk();
        MirrorChyanCdkBox.Password = string.Empty;
        RenderUpdates();
        _ = updates.RefreshConnectivityAsync();
    }

    private void OpenMirrorChyan_Click(object sender, RoutedEventArgs e) => updates.OpenMirrorPage();
    private async void RestartProgram_Click(object sender, RoutedEventArgs e) => await updates.RestartProgramAsync();
    private async void RollbackProgram_Click(object sender, RoutedEventArgs e) => await updates.RollbackProgramAsync();
    private void CancelUpdate_Click(object sender, RoutedEventArgs e) => updates.Cancel();

    private GamepadButtonLayout displayedGamepadLayout;
    private void Gamepad_PropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        GamepadStatus.Text = gamepad.StatusMessage;
        if (displayedGamepadLayout != gamepad.ButtonLayout && !savingGamepad) RestoreGamepad();
    }

    private void RefreshGamepads_Click(object sender, RoutedEventArgs e) => RestoreGamepad();
    private async void GamepadLayout_SelectionChanged(object sender, SelectionChangedEventArgs e)
    { if (IsLoaded && !restoringGamepad && GamepadLayout.SelectedIndex >= 0) await SaveGamepadAsync(); }

    private void RestoreGamepad()
    {
        restoringGamepad = true;
        try
        {
            GamepadEnabled.IsOn = coreHost.Configuration.GamepadEnabled;
            var devices = gamepad.GetDevices();
            GamepadDevice.Items.Clear();
            GamepadDevice.Items.Add(new ComboBoxItem { Content = UiText.Get("自动选择（优先 XInput，再选择原生 PS）"), Tag = "" });
            for (int index = 0; index < 4; index++)
                GamepadDevice.Items.Add(new ComboBoxItem { Content = devices.FirstOrDefault(d => d.Handle == index)?.Name ?? UiText.Format($"Xbox / XInput {index + 1}（未连接）"), Tag = "" });
            foreach (var device in devices.Where(d => d.Handle >= 4))
                GamepadDevice.Items.Add(new ComboBoxItem { Content = device.Name, Tag = device.Id });
            string selectedId = coreHost.Configuration.GamepadDeviceId;
            if (selectedId.Length > 0 && !devices.Any(d => d.Id == selectedId))
                GamepadDevice.Items.Add(new ComboBoxItem { Content = UiText.Get("已选择的 PS 手柄（未连接）"), Tag = selectedId });
            GamepadDevice.SelectedIndex = selectedId.Length == 0 ? coreHost.Configuration.GamepadControllerIndex + 1 :
                Enumerable.Range(5, GamepadDevice.Items.Count - 5).First(i => (string)((ComboBoxItem)GamepadDevice.Items[i]).Tag == selectedId);
            GamepadLayout.SelectedIndex = (int)coreHost.Configuration.GamepadButtonLayout;
            GamepadInstructions.Text = UiText.Get("大地图：点按 LB 打开地图工具台，RB 打开点位助手。左摇杆或方向键选择，A 确认，B 逐级返回，根层返回游戏。") +
                UiText.Get("将游戏白色光标圈对准标记后按 RB，圈内点优先列出；A 查看详情，按住 A 0.6 秒完成所选点。重叠多个点时先选一个。") +
                UiText.Get("选择框选或套索后，左摇杆移动光标，按住 A 拖动，松开 A 完成选择并返回工具栏。\n") +
                UiText.Get("大世界：先按 LB，再按 B 完成附近点；先按 LB，再按 X 打开附近攻略。全部松开后执行一次；多个完成候选始终先选择，A 只完成所选点。") +
                UiText.Get("攻略只查当前筛选中的附近未完成点。独立攻略内 LB/RB 翻图，右摇杆滚动，X 放大图片，B 返回游戏聚焦；按住 A 0.6 秒完成当前点，按住 Y 跳过当前目标，LS 切换游戏与攻略聚焦。助手详情 B 返回列表。筛选搜索文字使用键盘。");
            GamepadInstructions.Text = gamepad.FormatButtons(GamepadInstructions.Text);
            displayedGamepadLayout = gamepad.ButtonLayout;
            GamepadStatus.Text = gamepad.StatusMessage;
        }
        finally { restoringGamepad = false; }
    }

    private async void GamepadEnabled_Toggled(object sender, RoutedEventArgs e)
    {
        if (IsLoaded && !restoringGamepad) await SaveGamepadAsync();
    }

    private async void GamepadDevice_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (IsLoaded && !restoringGamepad && GamepadDevice.SelectedIndex >= 0) await SaveGamepadAsync();
    }

    private async Task SaveGamepadAsync()
    {
        if (savingGamepad) return;
        savingGamepad = true; GamepadEnabled.IsEnabled = GamepadDevice.IsEnabled = GamepadLayout.IsEnabled = false;
        gamepad.SetConfigurationPending(true);
        try
        {
            bool requestedEnabled = GamepadEnabled.IsOn;
            int requestedDevice = GamepadDevice.SelectedIndex < 5 ? GamepadDevice.SelectedIndex - 1 : -1;
            string requestedId = (GamepadDevice.SelectedItem as ComboBoxItem)?.Tag as string ?? "";
            var requestedLayout = (GamepadButtonLayout)Math.Max(0, GamepadLayout.SelectedIndex);
            bool ok = await coreHost.ConfigureAsync(gamepadEnabled: requestedEnabled,
                gamepadControllerIndex: requestedDevice, gamepadDeviceId: requestedId, gamepadButtonLayout: requestedLayout);
            bool saved = coreHost.Configuration.GamepadEnabled == requestedEnabled &&
                coreHost.Configuration.GamepadControllerIndex == requestedDevice &&
                coreHost.Configuration.GamepadDeviceId == requestedId && coreHost.Configuration.GamepadButtonLayout == requestedLayout;
            GamepadMessage.Severity = ok ? InfoBarSeverity.Success : InfoBarSeverity.Warning;
            GamepadMessage.Message = ok ? UiText.Get("手柄设置已保存。打开游戏大地图后可体验。") :
                saved ? UiText.Get("设置已保存，核心连接状态请查看概览。") : UiText.Get("手柄设置未能保存：") + coreHost.LastFault;
            GamepadMessage.IsOpen = true;
        }
        catch (Exception ex)
        { GamepadMessage.Severity = InfoBarSeverity.Error; GamepadMessage.Message = ex.Message; GamepadMessage.IsOpen = true; }
        finally { gamepad.SetConfigurationPending(false); savingGamepad = false; GamepadEnabled.IsEnabled = GamepadDevice.IsEnabled = GamepadLayout.IsEnabled = true; RestoreGamepad(); }
    }

    private void RestoreBindings()
    {
        var configuration = coreHost.Configuration;
        NearestCompletionKey.SelectedIndex = Array.IndexOf(SupportedKeys, configuration.NearestCompletionKey);
        ManualRouteKey.SelectedIndex = Array.IndexOf(SupportedKeys, configuration.ManualRouteKey);
        CurrentTargetGuideKey.SelectedIndex = Array.IndexOf(SupportedKeys, configuration.CurrentTargetGuideKey);
        GuideSkipKey.SelectedIndex = Array.IndexOf(SupportedKeys, configuration.GuideSkipKey);
        GuidePreviousImageKey.SelectedIndex = Array.IndexOf(SupportedKeys, configuration.GuidePreviousImageKey);
        GuideNextImageKey.SelectedIndex = Array.IndexOf(SupportedKeys, configuration.GuideNextImageKey);
        ToggleEnabledKey.SelectedIndex = Array.IndexOf(SupportedKeys, configuration.ToggleEnabledKey);
        RenderBindings();
        RestoreGamepad();
    }

    private void RenderBindings()
    {
        var configuration = coreHost.Configuration;
        CurrentBindings.Text = UiText.Format($"已保存的绑定：点位完成 {RuntimeConfiguration.HotkeyName(configuration.NearestCompletionKey)}；") +
            UiText.Format($"手绘端点 {RuntimeConfiguration.HotkeyName(configuration.ManualRouteKey)}；攻略浮窗开关 {RuntimeConfiguration.HotkeyName(configuration.CurrentTargetGuideKey)}；") +
            UiText.Format($"攻略内长按跳过 {RuntimeConfiguration.HotkeyName(configuration.GuideSkipKey)}；") +
            UiText.Format($"攻略上一张 {RuntimeConfiguration.HotkeyName(configuration.GuidePreviousImageKey)}；下一张 {RuntimeConfiguration.HotkeyName(configuration.GuideNextImageKey)}；") +
            gamepad.FormatButtons(UiText.Format($"开始/停止探索 {RuntimeConfiguration.HotkeyName(configuration.ToggleEnabledKey)}（手柄：LB+Start）。"));

    }

    private async void SaveShortcuts_Click(object sender, RoutedEventArgs e)
    {
        if (NearestCompletionKey.SelectedIndex >= 0 && ManualRouteKey.SelectedIndex >= 0 && CurrentTargetGuideKey.SelectedIndex >= 0 &&
            GuideSkipKey.SelectedIndex >= 0 &&
            GuidePreviousImageKey.SelectedIndex >= 0 && GuideNextImageKey.SelectedIndex >= 0 && ToggleEnabledKey.SelectedIndex >= 0)
            await SaveBindingsAsync(SupportedKeys[NearestCompletionKey.SelectedIndex], SupportedKeys[ManualRouteKey.SelectedIndex],
                SupportedKeys[CurrentTargetGuideKey.SelectedIndex], SupportedKeys[GuideSkipKey.SelectedIndex],
                SupportedKeys[GuidePreviousImageKey.SelectedIndex],
                SupportedKeys[GuideNextImageKey.SelectedIndex], SupportedKeys[ToggleEnabledKey.SelectedIndex]);
    }

    private async void ResetShortcuts_Click(object sender, RoutedEventArgs e)
    {
        var defaults = new RuntimeConfiguration();
        await SaveBindingsAsync(defaults.NearestCompletionKey, defaults.ManualRouteKey, defaults.CurrentTargetGuideKey,
            defaults.GuideSkipKey, defaults.GuidePreviousImageKey, defaults.GuideNextImageKey, defaults.ToggleEnabledKey);
    }

    private async Task SaveBindingsAsync(int nearest, int manual, int guide, int guideSkip, int previousImage, int nextImage, int toggleEnabled)
    {
        if (saving) return;
        saving = true;
        SaveShortcuts.IsEnabled = ResetShortcuts.IsEnabled = false;
        try
        {
            bool accepted = await coreHost.ConfigureAsync(nearestCompletionKey: nearest, manualRouteKey: manual, currentTargetGuideKey: guide,
                guideSkipKey: guideSkip,
                guidePreviousImageKey: previousImage, guideNextImageKey: nextImage, toggleEnabledKey: toggleEnabled);
            ShortcutMessage.Severity = accepted ? InfoBarSeverity.Success : InfoBarSeverity.Error;
            ShortcutMessage.Message = accepted ? UiText.Get("快捷键已保存并应用，重启后会恢复。") :
                (string.IsNullOrWhiteSpace(coreHost.LastFault) ? UiText.Get("快捷键未能应用，请检查核心连接状态。") : coreHost.LastFault);
            ShortcutMessage.IsOpen = true;
            RestoreBindings();
        }
        catch (Exception exception)
        {
            ShortcutMessage.Severity = InfoBarSeverity.Error;
            ShortcutMessage.Message = UiText.Get("快捷键保存失败：") + exception.Message;
            ShortcutMessage.IsOpen = true;
        }
        finally { saving = false; SaveShortcuts.IsEnabled = ResetShortcuts.IsEnabled = true; }
    }

    private void OpenFunctions_Click(object sender, RoutedEventArgs e) =>
        App.GetService<INavigationService>().NavigateTo(typeof(FunctionViewModel).FullName!);

    private void RestoreRuntime()
    {
        RestoreOverlayScales();
        restoringRuntime = true;
        ComboBox_OcrProfile.SelectedIndex = coreHost.Configuration.OcrProfile;
        OcrBackendState.Text = coreHost.Status.OcrBackend?.DisplayText ?? UiText.Get("坐标识别：等待初始化");
        var value = coreHost.Configuration;
        ComboBox_CaptureMethod.SelectedIndex = value.CaptureWay;
        ComboBox_CaptureMethod.IsEnabled = !coreHost.Status.IsRunning;
        ComboBox_PresentMethod.SelectedIndex = value.OverlayPresentMode;
        // Like the capture method, this is read when an overlay session starts, so it only makes sense
        // to change it while nothing is running.
        ComboBox_PresentMethod.IsEnabled = !coreHost.Status.IsRunning;
        ComboBox_PerformanceProfile.SelectedIndex = value.PerformanceProfile;
        PerformanceProfileSummary.Text = value.DescribePerformanceProfile();
        CustomPacingPanel.Visibility = value.PerformanceProfile == 2 ? Visibility.Visible : Visibility.Collapsed;
        CaptureMaxFpsBox.Value = value.CaptureMaxFps;
        UpdateMinMapItemDataCycle.Value = value.MinMapUpdateCycle;
        UpdateMapItemDataCycle.Value = value.MapUpdateCycle;
        OcrUpdateCycleBox.Value = value.OcrUpdateCycle;
        Setting_MinMapShowItem.IsOn = value.MinMapEnabled;
        Setting_MapShowItem.IsOn = value.MapEnabled;
        Setting_SetVisibleSavedPoints.IsOn = value.SavedPointsEnabled;
        ToggleSwitch_StatusBar.IsOn = value.StatusBarEnabled;
        ToggleSwitch_MapStatusBar.IsOn = value.MapStatusBarEnabled;
        ToggleSwitch_StatusBall.IsOn = value.StatusBallEnabled;
        DirectionModeBox.SelectedIndex = value.DirectionMode;
        DirectionModeSummary.Text = value.DirectionMode switch
        {
            1 => UiText.Get("只显示方向箭头。"),
            2 => UiText.Get("只显示场景锚点，无法定位时不显示提示。"),
            3 => UiText.Get("保留箭头，能定位时同时显示锚点。"),
            4 => UiText.Get("优先显示锚点，锚点不可见时改为箭头。"),
            _ => UiText.Get("不显示箭头或锚点，地图上的路线保持不变。")
        };
        AutomaticReplan.IsOn = value.AutoReplanEnabled;
        CompletionRangePixels.Value = value.CompletionRangePixels;
        GuideRangePixels.Value = value.GuideRangePixels;
        FarmRangePixels.Value = value.FarmRangePixels;
        MarkerMergeOverlapPercent.Value = value.MarkerMergeOverlapPercent;
        restoringRuntime = false;
    }
    private void OcrProfile_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (restoringRuntime || !IsLoaded || ComboBox_OcrProfile.SelectedIndex < 0) return;
        bool saved = coreHost.SaveOcrProfile(ComboBox_OcrProfile.SelectedIndex);
        OcrPerformanceMessage.Severity = saved ? InfoBarSeverity.Informational : InfoBarSeverity.Error;
        OcrPerformanceMessage.Message = saved ? UiText.Get("已保存。请从托盘完全退出并重新打开软件后生效。") : coreHost.LastFault;
        OcrPerformanceMessage.IsOpen = true;
        RestoreRuntime();
    }

    private async Task SaveRuntimeAsync(Func<Task<bool>> update, InfoBar? message = null)
    {
        if (restoringRuntime || savingRuntime || !IsLoaded) return;
        message ??= RuntimeMessage;
        DirectionModeBox.IsEnabled = false;
        savingRuntime = true; RuntimeSettings.IsEnabled = false;
        try
        {
            bool applied = await update();
            message.Severity = applied ? InfoBarSeverity.Success : InfoBarSeverity.Warning;
            message.Message = applied ? UiText.Get("设置已保存并应用。") : UiText.Get("设置状态：") + coreHost.LastFault;
            message.IsOpen = !applied;
        }
        catch (Exception error) { message.Message = error.Message; message.Severity = InfoBarSeverity.Error; message.IsOpen = true; }
        finally { savingRuntime = false; RuntimeSettings.IsEnabled = DirectionModeBox.IsEnabled = true; RestoreRuntime(); }
    }
    private async void DirectionMode_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        int mode = DirectionModeBox.SelectedIndex;
        if (mode >= 0 && mode != coreHost.Configuration.DirectionMode)
            await SaveRuntimeAsync(() => coreHost.ConfigureAsync(directionMode: mode), DirectionModeMessage);
    }
    private async void CaptureMethod_SelectionChanged(object sender, SelectionChangedEventArgs e)
    { if (ComboBox_CaptureMethod.SelectedIndex >= 0) await SaveRuntimeAsync(() => coreHost.ConfigureAsync(captureWay: ComboBox_CaptureMethod.SelectedIndex)); }
    private async void PresentMethod_SelectionChanged(object sender, SelectionChangedEventArgs e)
    { if (ComboBox_PresentMethod.SelectedIndex >= 0) await SaveRuntimeAsync(() => coreHost.ConfigureAsync(overlayPresentMode: ComboBox_PresentMethod.SelectedIndex)); }
    private async void PerformanceProfile_SelectionChanged(object sender, SelectionChangedEventArgs e)
    { if (ComboBox_PerformanceProfile.SelectedIndex >= 0) await SaveRuntimeAsync(() => coreHost.ConfigureAsync(performanceProfile: ComboBox_PerformanceProfile.SelectedIndex)); }
    private async void CaptureMaxFpsBox_ValueChanged(NumberBox sender, NumberBoxValueChangedEventArgs e)
    { if (double.IsFinite(e.NewValue) && e.NewValue is >= 5 and <= 60) await SaveRuntimeAsync(() => coreHost.ConfigureAsync(captureMaxFps: (int)e.NewValue)); }
    private async void UpdateMinMapItemDataCycle_ValueChanged(NumberBox sender, NumberBoxValueChangedEventArgs e)
    { if (double.IsFinite(e.NewValue) && e.NewValue is >= 16 and <= 1000) await SaveRuntimeAsync(() => coreHost.ConfigureAsync(minMapUpdateCycle: (int)e.NewValue)); }
    private async void UpdateMapItemDataCycle_ValueChanged(NumberBox sender, NumberBoxValueChangedEventArgs e)
    { if (double.IsFinite(e.NewValue) && e.NewValue is >= 16 and <= 1000) await SaveRuntimeAsync(() => coreHost.ConfigureAsync(mapUpdateCycle: (int)e.NewValue)); }
    private async void OcrUpdateCycleBox_ValueChanged(NumberBox sender, NumberBoxValueChangedEventArgs e)
    { if (double.IsFinite(e.NewValue) && e.NewValue is >= 50 and <= 1000) await SaveRuntimeAsync(() => coreHost.ConfigureAsync(ocrUpdateCycle: (int)e.NewValue)); }
    private async void CompletionRange_ValueChanged(NumberBox sender, NumberBoxValueChangedEventArgs e)
    { if (double.IsFinite(e.NewValue) && e.NewValue is >= 5 and <= 120) await SaveRangeAsync(() => coreHost.ConfigureAsync(completionRangePixels: (int)e.NewValue)); }
    private async void GuideRange_ValueChanged(NumberBox sender, NumberBoxValueChangedEventArgs e)
    { if (double.IsFinite(e.NewValue) && e.NewValue is >= 5 and <= 120) await SaveRangeAsync(() => coreHost.ConfigureAsync(guideRangePixels: (int)e.NewValue)); }
    private async void FarmRange_ValueChanged(NumberBox sender, NumberBoxValueChangedEventArgs e)
    { if (double.IsFinite(e.NewValue) && e.NewValue is >= 5 and <= 120) await SaveRangeAsync(() => coreHost.ConfigureAsync(farmRangePixels: (int)e.NewValue)); }
    private async void MarkerMergeOverlap_ValueChanged(NumberBox sender, NumberBoxValueChangedEventArgs e)
    { if (double.IsFinite(e.NewValue) && e.NewValue is >= 1 and <= 100) await SaveRangeAsync(() => coreHost.ConfigureAsync(markerMergeOverlapPercent: (int)e.NewValue)); }

    /// <summary>
    /// Saves one trigger range and reports the result in the 操作优化 card. The range is
    /// read by the core the moment the next key press is handled, so there is nothing to
    /// restart; the failure case is a rejected configure, which is worth saying out loud.
    /// </summary>
    private async Task SaveRangeAsync(Func<Task<bool>> update)
    {
        if (restoringRuntime || savingRange || !IsLoaded) return;
        savingRange = true;
        CompletionRangePixels.IsEnabled = GuideRangePixels.IsEnabled = FarmRangePixels.IsEnabled = MarkerMergeOverlapPercent.IsEnabled = false;
        try
        {
            bool applied = await update();
            RangeMessage.Severity = applied ? InfoBarSeverity.Success : InfoBarSeverity.Warning;
            RangeMessage.Message = applied ? UiText.Get("设置已保存并立即生效。") : UiText.Get("设置未应用：") + coreHost.LastFault;
            RangeMessage.IsOpen = !applied;
        }
        catch (Exception error) { RangeMessage.Severity = InfoBarSeverity.Error; RangeMessage.Message = error.Message; RangeMessage.IsOpen = true; }
        finally
        {
            savingRange = false;
            CompletionRangePixels.IsEnabled = GuideRangePixels.IsEnabled = FarmRangePixels.IsEnabled = MarkerMergeOverlapPercent.IsEnabled = true;
            RestoreRuntime();
        }
    }
    private async void ToggleSwitch_MinMapShowItem(object sender, RoutedEventArgs e) => await SaveRuntimeAsync(() => coreHost.ConfigureAsync(minMapEnabled: Setting_MinMapShowItem.IsOn));
    private async void ToggleSwitch_MapShowItem(object sender, RoutedEventArgs e) => await SaveRuntimeAsync(() => coreHost.ConfigureAsync(mapEnabled: Setting_MapShowItem.IsOn));
    private async void ToggleSwitch_SetVisibleSavedPoints(object sender, RoutedEventArgs e) => await SaveRuntimeAsync(() => coreHost.ConfigureAsync(savedPointsEnabled: Setting_SetVisibleSavedPoints.IsOn));
    private async void ToggleSwitch_StatusBar_Toggled(object sender, RoutedEventArgs e) => await SaveRuntimeAsync(() => coreHost.ConfigureAsync(statusBarEnabled: ToggleSwitch_StatusBar.IsOn));
    private async void ToggleSwitch_MapStatusBar_Toggled(object sender, RoutedEventArgs e) => await SaveRuntimeAsync(() => coreHost.ConfigureAsync(mapStatusBarEnabled: ToggleSwitch_MapStatusBar.IsOn));
    private async void ToggleSwitch_StatusBall_Toggled(object sender, RoutedEventArgs e) => await SaveRuntimeAsync(() => coreHost.ConfigureAsync(statusBallEnabled: ToggleSwitch_StatusBall.IsOn));
    private async void AutomaticReplan_Toggled(object sender, RoutedEventArgs e) => await SaveRuntimeAsync(() => coreHost.ConfigureAsync(autoReplanEnabled: AutomaticReplan.IsOn));
    private void OpenPoints_Click(object sender, RoutedEventArgs e) => OpenDirectory(IMao_WinUI.Helpers.UserDataPaths.SavedPoints);

    // ---- 本地点位记录本 --------------------------------------------------------------

    /// <summary>Set while the table is being rebuilt, so filling it cannot look like a player click.</summary>
    private bool renderingLocalAccounts;

    /// <summary>The record book synchronization writes to: the one the map shows, when it is bound.</summary>
    private string CurrentSyncLedger() => coreHost.ActiveLocalAccount is { IsBound: true } active ? active.Id : "";

    private void ShowLocalAccount(InfoBarSeverity severity, string message)
    {
        LocalAccountMessage.Severity = severity;
        LocalAccountMessage.Message = message;
        LocalAccountMessage.IsOpen = true;
        IMao_WinUI.Helpers.AppToast.Show(message, severity);
    }

    private void SyncCards_SizeChanged(object sender, SizeChangedEventArgs e)
    {
        // Leave room for a profile name, a numeric Kuro ID and the progress count.
        bool stacked = e.NewSize.Width < 760;
        if ((Grid.GetRow(CloudSyncCard) == 1) == stacked) return;
        ((Grid)sender).RowSpacing = stacked ? 16 : 0;
        Grid.SetColumnSpan(LocalProfilesCard, stacked ? 2 : 1);
        Grid.SetRow(CloudSyncCard, stacked ? 1 : 0);
        Grid.SetColumn(CloudSyncCard, stacked ? 0 : 1);
        Grid.SetColumnSpan(CloudSyncCard, stacked ? 2 : 1);
    }

    private void RefreshLedgerSurfaces()
    {
        RenderLocalAccounts();
        RenderSyncLedger();
    }

    /// <summary>
    /// One table for every record book: the radio in the first column picks the one the map
    /// shows, and the three buttons add, edit and remove. What the code needs — the id as a
    /// file name, the binding, the progress, when it was last used — is a column instead of a
    /// paragraph.
    /// </summary>
    private void RenderLocalAccounts()
    {
        renderingLocalAccounts = true;
        try
        {
            LocalAccountGrid.Children.Clear();
            LocalAccountGrid.ColumnDefinitions.Clear();
            LocalAccountGrid.RowDefinitions.Clear();
            var catalog = coreHost.LedgerCatalog;
            if (catalog is null)
            {
                AddLocalAccountRow(new TextBlock { Text = UiText.Get("记录本列表不可用。") });
                return;
            }
            LocalAccountImportButton.Visibility = File.Exists(Path.Combine(UserDataPaths.SavedPoints, "account_1.json"))
                ? Visibility.Visible : Visibility.Collapsed;
            foreach (var width in new[] { GridLength.Auto, new GridLength(1, GridUnitType.Star), GridLength.Auto, GridLength.Auto })
                LocalAccountGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = width });
            var headers = new[] { "", UiText.Get("名称"), "Kuro ID", UiText.Get("已完成") };
            AddLocalAccountRow(headers
                .Select(text => (FrameworkElement)new TextBlock
                {
                    Text = text, FontWeight = FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center
                }).ToArray());
            string activeId = catalog.ActiveId;
            foreach (var account in catalog.Accounts)
            {
                var (completed, _, _) = catalog.Describe(account.Id);
                var pick = new RadioButton
                {
                    GroupName = "LocalRecordBook", Tag = account.Id, IsChecked = account.Id == activeId,
                    MinWidth = 0, Margin = new Thickness(0), VerticalAlignment = VerticalAlignment.Center
                };
                pick.Checked += LocalAccountPick_Checked;
                AddLocalAccountRow(pick,
                    LocalAccountCell(account.Name, wrap: true),
                    LocalAccountCell(account.IsBound ? account.KuroAccountId : "—"),
                    LocalAccountCell(completed.ToString()));
            }
        }
        finally { renderingLocalAccounts = false; }
    }

    private void AddLocalAccountRow(params FrameworkElement[] cells)
    {
        int row = LocalAccountGrid.RowDefinitions.Count;
        LocalAccountGrid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        for (int column = 0; column < cells.Length; ++column)
        {
            Grid.SetRow(cells[column], row);
            Grid.SetColumn(cells[column], column);
            LocalAccountGrid.Children.Add(cells[column]);
        }
    }

    private static TextBlock LocalAccountCell(string text, bool wrap = false) => new()
    {
        Text = text,
        TextWrapping = wrap ? TextWrapping.Wrap : TextWrapping.NoWrap,
        VerticalAlignment = VerticalAlignment.Center
    };

    private void RenderSyncLedger()
    {
        var active = coreHost.ActiveLocalAccount;
        if (active is null)
        {
            KuroSyncLedger.Text = UiText.Get("没有可用的本地点位记录本。");
            KuroSyncPreviewButton.IsEnabled = false;
            return;
        }
        if (!active.IsBound)
        {
            KuroSyncLedger.Text = UiText.Format($"当前记录本：{active.Name}。还没有绑定库街区账号，无法同步；") +
                UiText.Get("在本地点位记录本中点“修改”，把浏览器扩展显示的账号填进「绑定库街区账号」。");
            KuroSyncPreviewButton.IsEnabled = false;
            return;
        }
        // Typing the account in by hand is the only way a record book gets bound, so whether
        // this machine actually holds that account's credential is said here rather than left
        // to a failed preview that would send the player back to reconnect a working extension.
        var status = kuroSync.DescribeCredential(active.Id);
        KuroSyncLedger.Text = UiText.Format($"当前记录本：{active.Name}。已绑定库街区账号 {active.KuroAccountId}；") +
            UiText.Get("预览与应用只作用于这一本记录本。") + status.Message;
        KuroSyncPreviewButton.IsEnabled = true;
    }

    /// <summary>
    /// Asks before pointing a record book at another account. Rebinding is allowed — an account id
    /// is typed by hand and typos happen — but it also drops this record book's cloud baseline, and
    /// that must not happen by accident.
    /// <para>
    /// The wording deliberately stops there. Naming the baseline ("this book remembers which points
    /// the cloud had") reads, to a player, like a warning that their KuroBbs progress — or, if the
    /// old id belongs to somebody else, <em>that</em> account's progress — is about to be deleted. It is
    /// not: only a local comparison baseline is dropped, no cloud data is touched, and every local
    /// completion survives. Nothing a player has to act on depends on knowing that, so the dialog
    /// says what the player needs and no more. See Docs/LocalAccounts_20260926.md section 8.1.
    /// </para>
    /// </summary>
    private async Task<bool> ConfirmRebindAsync()
    {
        var dialog = new ContentDialog
        {
            Title = UiText.Get("更换库街区账号"),
            Content = UiText.Get("确定要更换该记录本绑定的库街区账号吗？记录本已有的点位数据不会受到影响。"),
            PrimaryButtonText = UiText.Get("更换"),
            CloseButtonText = UiText.Get("取消"),
            DefaultButton = ContentDialogButton.Close,
            XamlRoot = XamlRoot
        };
        return await dialog.ShowAsync() == ContentDialogResult.Primary;
    }

    /// <summary>
    /// Drops the cloud baseline of a record book, one region at a time. With no baseline every
    /// region takes the "establishing" path on the next sync, which keeps every local completion
    /// and simply queues it for the new account instead of reading its absence as a withdrawal.
    /// </summary>
    private async Task<string> ResetSyncBaselineAsync(string id)
    {
        var catalog = coreHost.LedgerCatalog;
        if (catalog is null) return "";
        var states = catalog.SyncStateIds(id);
        if (states.Count == 0) return "";
        int reset = 0;
        try
        {
            foreach (int stateId in states)
            {
                await coreHost.ExecuteMarkerAsync("markerSetSyncState",
                    new { profileId = id, stateId, initialized = false, enabled = false });
                ++reset;
            }
        }
        catch (Exception error)
        {
            return UiText.Format($"云端基线只重置了 {reset}/{states.Count} 个区域（{error.Message}）；重新点一次“修改”保存即可继续。");
        }
        return UiText.Format($"已重置 {reset} 个区域的云端基线，下次同步会按新账号重新建立。");
    }

    /// <summary>Picking a row switches the record book the map shows. Nothing else ever does.</summary>
    private async void LocalAccountPick_Checked(object sender, RoutedEventArgs e)
    {
        if (renderingLocalAccounts || sender is not RadioButton { Tag: string id } || id.Length == 0) return;
        if (coreHost.ActiveLocalAccount?.Id == id) return;
        try
        {
            await coreHost.ExecuteMarkerAsync("markerSelectProfile", new { profileId = id });
            kuroSyncComparison = null;
            RefreshLedgerSurfaces();
            ShowLocalAccount(InfoBarSeverity.Success, UiText.Format($"已切换到记录本“{coreHost.ActiveLocalAccount?.Name}”，地图从现在起显示它的记录。"));
        }
        catch (Exception error) { ShowLocalAccount(InfoBarSeverity.Error, error.Message); }
    }

    private async void LocalAccountCreate_Click(object sender, RoutedEventArgs e)
    {
        var catalog = coreHost.LedgerCatalog;
        if (catalog is null) return;
        if (await AskLocalAccountAsync(UiText.Get("新增记录本"), "", "", UiText.Get("新增")) is not { } answer) return;
        if (!catalog.TryCreate(answer.Name, answer.Binding, out var created, out string error) || created is null)
        {
            ShowLocalAccount(InfoBarSeverity.Warning, error);
            return;
        }
        try { await coreHost.ExecuteMarkerAsync("markerSelectProfile", new { profileId = created.Id }); }
        catch (Exception failure) { ShowLocalAccount(InfoBarSeverity.Error, failure.Message); }
        RefreshLedgerSurfaces();
        var createdStatus = created.IsBound ? kuroSync.DescribeCredential(created.Id) : null;
        ShowLocalAccount(createdStatus is { Usable: false } ? InfoBarSeverity.Warning : InfoBarSeverity.Success,
            UiText.Format($"已新增记录本“{created.Name}”并切换过去；它现在是空的，可以直接开始标记，或导入旧记录。") +
            (createdStatus?.Message ?? ""));
    }

    private async void LocalAccountEdit_Click(object sender, RoutedEventArgs e)
    {
        var catalog = coreHost.LedgerCatalog;
        var active = catalog?.Active;
        if (catalog is null || active is null) return;
        if (await AskLocalAccountAsync(UiText.Get("修改记录本"), active.Name, active.KuroAccountId, UiText.Get("保存")) is not { } answer) return;
        string previousBinding = active.KuroAccountId;
        string nextBinding = answer.Binding;
        // Only a value that can actually be an account is worth confirming: an unusable one is
        // refused by TryBind below with its own message, and asking first would describe a change
        // that then never happens (a player who copied "kuro_10383865" out of the popup saw exactly
        // that).
        bool rebinding = previousBinding.Length > 0 && nextBinding != previousBinding &&
            LocalAccountCatalog.IsValidKuroAccount(nextBinding);
        if (rebinding && !await ConfirmRebindAsync()) return;
        if (!catalog.TryBind(active.Id, nextBinding, out string error)) { ShowLocalAccount(InfoBarSeverity.Warning, error); return; }
        if (!catalog.TryRename(active.Id, answer.Name, out error))
        {
            catalog.TryBind(active.Id, previousBinding, out _);
            ShowLocalAccount(InfoBarSeverity.Warning, error);
            return;
        }
        // Only after the binding actually changed: resetting the baseline of a record book the
        // player renamed (or whose second edit failed) would throw away a baseline for nothing.
        string reset = rebinding ? await ResetSyncBaselineAsync(active.Id) : "";
        RefreshLedgerSurfaces();
        var status = kuroSync.DescribeCredential(active.Id);
        ShowLocalAccount(status.Usable ? InfoBarSeverity.Success : InfoBarSeverity.Warning,
            UiText.Format($"记录本“{answer.Name}”已保存；文件名不变，点位记录和路线都不受影响。") + reset);
    }

    /// <summary>One dialog for adding and editing, so the two cannot drift apart.</summary>
    private async Task<(string Name, string Binding)?> AskLocalAccountAsync(string title, string name, string binding, string accept)
    {
        var nameBox = new TextBox { Header = UiText.Get("名称"), Text = name, PlaceholderText = UiText.Get("例如 小号") };
        var bindingBox = new TextBox { Header = UiText.Get("绑定库街区账号（可留空）"), Text = binding, PlaceholderText = UiText.Get("例如 10383865") };
        var content = new StackPanel { Spacing = 12 };
        content.Children.Add(nameBox);
        content.Children.Add(bindingBox);
        content.Children.Add(new TextBlock
        {
            Text = UiText.Get("填扩展里显示的账号 ID（纯数字）。一个库街区账号最多绑定一个记录本。"),
            TextWrapping = TextWrapping.Wrap
        });
        var dialog = new ContentDialog
        {
            Title = title,
            Content = content,
            PrimaryButtonText = accept,
            CloseButtonText = UiText.Get("取消"),
            DefaultButton = ContentDialogButton.Primary,
            XamlRoot = XamlRoot
        };
        if (await dialog.ShowAsync() != ContentDialogResult.Primary) return null;
        return (nameBox.Text, LocalAccountCatalog.NormalizeKuroAccount(bindingBox.Text));
    }

    private async void LocalAccountDelete_Click(object sender, RoutedEventArgs e)
    {
        var catalog = coreHost.LedgerCatalog;
        var active = catalog?.Active;
        if (catalog is null || active is null) return;
        var dialog = new ContentDialog
        {
            Title = UiText.Get("删除记录本"),
            Content = UiText.Format($"记录本“{active.Name}”的点位记录和路线会移到 SavedPoints\\deleted 下保留，随时可以手动找回。") +
                UiText.Get("库街区凭据属于账号、不跟着记录本走（要删除请用「断开库街区连接」）。地图随后切到另一本记录本。"),
            PrimaryButtonText = UiText.Get("删除"),
            CloseButtonText = UiText.Get("取消"),
            DefaultButton = ContentDialogButton.Close,
            XamlRoot = XamlRoot
        };
        if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;
        if (!catalog.TryDelete(active.Id, out string error, out string archive))
        { ShowLocalAccount(InfoBarSeverity.Warning, error); return; }
        var next = catalog.Active;
        try { await coreHost.ExecuteMarkerAsync("markerSelectProfile", new { profileId = next.Id }); }
        catch (Exception failure) { ShowLocalAccount(InfoBarSeverity.Error, failure.Message); }
        RefreshLedgerSurfaces();
        string parked = archive.Length > 0 ? archive : UiText.Get("点位记录和路线已移入 SavedPoints\\deleted 保留，随时可以手动找回");
        ShowLocalAccount(InfoBarSeverity.Success, UiText.Format($"记录本“{active.Name}”已删除：{parked}。当前记录本是“{next.Name}”。"));
    }

    private async void LocalAccountImport_Click(object sender, RoutedEventArgs e)
    {
        var active = coreHost.ActiveLocalAccount;
        LocalAccountImportButton.IsEnabled = false;
        try
        {
            var data = await coreHost.ImportLegacyPointsAsync();
            int Count(string name) => data.TryGetProperty(name, out var value) && value.TryGetInt32(out int count) ? count : 0;
            int imported = Count("imported"), already = Count("alreadyCompleted"), skipped = Count("skipped");
            RefreshLedgerSurfaces();
            string detail = UiText.Format($"已导入 {imported} 个旧点位到记录本“{active?.Name}”（{already} 个本来就有") +
                (skipped > 0 ? UiText.Format($"，{skipped} 个没有可用身份被跳过") : "") + "）。";
            ShowLocalAccount(InfoBarSeverity.Success, imported > 0
                ? detail + (active is { IsBound: true } ? UiText.Get("下次同步会把它们写回库街区。") : UiText.Get("绑定库街区账号后，同步会把它们写回库街区。"))
                : detail);
        }
        catch (Exception error) { ShowLocalAccount(InfoBarSeverity.Error, error.Message); }
        finally { LocalAccountImportButton.IsEnabled = true; }
    }

    private void LocalAccountDiagnostics_Click(object sender, RoutedEventArgs e)
    {
        var catalog = coreHost.LedgerCatalog;
        if (catalog is null) return;
        try
        {
            string path = catalog.WriteDiagnostics();
            ShowLocalAccount(InfoBarSeverity.Success,
                UiText.Format($"已导出记录本体检：{path}。它列出每本记录本的点位数、绑定和凭据状态，不含任何凭据本身；") +
                UiText.Get("遇到“点位好像丢了”这类问题时可以直接发这个文件。"));
        }
        catch (Exception error) { ShowLocalAccount(InfoBarSeverity.Error, error.Message); }
    }

    // ---- 库街区点位进度同步 ----------------------------------------------------------

    private async void KuroSyncPreview_Click(object sender, RoutedEventArgs e)
    {
        string profile = CurrentSyncLedger();
        if (profile.Length == 0) { ShowKuroSync(InfoBarSeverity.Warning, UiText.Get("请先把当前记录本绑定到库街区账号；同步只作用于当前记录本。")); return; }
        int stateId = SelectedKuroSyncStateId();
        KuroSyncPreviewButton.IsEnabled = false;
        var progress = CreateSyncProgress();
        KuroSyncComparison? plan = null;
        try
        {
            plan = await kuroSync.PreviewAsync(profile, stateId == 0 ? null : stateId, progress);
            kuroSyncComparison = plan;
            await SaveKuroSyncStateAsync(stateId);
        }
        catch (Exception error)
        {
            kuroSyncComparison = null;
            ShowKuroSync(InfoBarSeverity.Error, error.Message);
            return;
        }
        finally
        {
            KuroSyncPreviewButton.IsEnabled = CurrentSyncLedger().Length > 0;
            HideSyncProgress();
        }

        // 在居中弹窗中展示预览差异，避免拉长右侧设置卡片；用户确认后再执行应用同步
        if (plan is not null && await ShowKuroSyncPreviewDialogAsync(profile, plan))
        {
            await ApplyKuroSyncAsync(profile, plan);
        }
    }

    private async Task ApplyKuroSyncAsync(string profile, KuroSyncComparison comparison)
    {
        KuroSyncPreviewButton.IsEnabled = false;
        var progress = CreateSyncProgress();
        try
        {
            var result = await kuroSync.ApplyAsync(profile, comparison, progress);
            kuroSyncComparison = null;
            kuroAutoSync.NotifyManualSync();
            string pushed = result.Pushed > 0 ? UiText.Format($"已推送 {result.Pushed} 个本地标记到库街区、") : UiText.Get("无需推送本地标记、");
            ShowKuroSync(InfoBarSeverity.Success, UiText.Format($"同步完成：{pushed}从库街区拉取 {result.Fetched} 个；本地还有 {result.PendingLocal} 个待推送。再次点“预览同步”可以查看最新差异。"));
        }
        catch (Exception error)
        {
            ShowKuroSync(InfoBarSeverity.Error, error.Message);
        }
        finally
        {
            KuroSyncPreviewButton.IsEnabled = CurrentSyncLedger().Length > 0;
            HideSyncProgress();
        }
    }

    /// <summary>
    /// The progress bar for a manual pass. This is the one place a player waits a long time — a
    /// record book that has never synchronized writes every pending completion to Kuro one request
    /// at a time — so the bar counts points there and animates while a single cloud read is in
    /// flight. The automatic pass reports through its own status line instead, because it runs
    /// while the player is looking at the map rather than at this page.
    /// </summary>
    private IProgress<KuroSyncProgress> CreateSyncProgress() => new SyncProgressReporter(DispatcherQueue, ApplySyncProgress);

    private void ApplySyncProgress(KuroSyncProgress progress)
    {
        KuroSyncProgressPanel.Visibility = Visibility.Visible;
        KuroSyncProgressBar.IsIndeterminate = progress.IsIndeterminate;
        if (progress.IsIndeterminate)
        {
            KuroSyncProgressText.Text = progress.Stage;
            return;
        }
        KuroSyncProgressBar.Minimum = 0;
        KuroSyncProgressBar.Maximum = progress.Total;
        KuroSyncProgressBar.Value = progress.Done;
        KuroSyncProgressText.Text = $"{progress.Stage}（{progress.Done}/{progress.Total}）";
    }

    private void HideSyncProgress()
    {
        KuroSyncProgressPanel.Visibility = Visibility.Collapsed;
        KuroSyncProgressBar.IsIndeterminate = false;
        KuroSyncProgressBar.Value = 0;
        KuroSyncProgressText.Text = "";
    }

    /// <summary>
    /// Marshals a pass's progress onto the interface thread. A <see cref="Progress{T}"/> would rely
    /// on a captured synchronization context, which is not guaranteed on this thread; the page's
    /// dispatcher is, and the pass reports from whatever thread the store answered on.
    /// </summary>
    private sealed class SyncProgressReporter(DispatcherQueue? queue, Action<KuroSyncProgress> apply) : IProgress<KuroSyncProgress>
    {
        public void Report(KuroSyncProgress value)
        {
            if (queue is null || queue.HasThreadAccess) apply(value);
            else queue.TryEnqueue(() => apply(value));
        }
    }

    private void KuroSyncOpen_Click(object sender, RoutedEventArgs e) => OpenDirectory(IMao_WinUI.Helpers.UserDataPaths.KuroSync);

    private void KuroAutoSync_Changed(object? sender, PropertyChangedEventArgs e)
    {
        // An automatic pass writes to the same profile the preview was taken from,
        // so any cached plan is stale once it reports a result.
        if (e.PropertyName == nameof(KuroAutoSyncService.LastResult)) InvalidateKuroSyncPlan();
        RenderKuroAutoSync();
    }

    private void RenderKuroAutoSync()
    {
        restoringKuroAutoSync = true;
        try { KuroSyncAutoSync.IsOn = kuroAutoSync.IsEnabled; }
        finally { restoringKuroAutoSync = false; }
        KuroAutoSyncStatus.Text = kuroAutoSync.Status;
    }

    private async void KuroSyncAutoSync_Toggled(object sender, RoutedEventArgs e)
    {
        if (restoringKuroAutoSync) return;
        await kuroAutoSync.SetEnabledAsync(KuroSyncAutoSync.IsOn);
        RenderKuroAutoSync();
    }

    private async void KuroSyncDisconnect_Click(object sender, RoutedEventArgs e)
    {
        string profile = CurrentSyncLedger();
        if (profile.Length == 0) { ShowKuroSync(InfoBarSeverity.Warning, UiText.Get("当前记录本还没有绑定库街区账号。")); return; }
        var dialog = new ContentDialog
        {
            Title = UiText.Get("断开库街区连接"),
            Content = UiText.Format($"将删除本机保存的库街区凭据（账号 {coreHost.ActiveLocalAccount?.KuroAccountId}）。") +
                UiText.Get("本地点位进度、路线和设置都不受影响；断开后要再同步，需要在浏览器扩展里重新连接一次。"),
            PrimaryButtonText = UiText.Get("断开"),
            CloseButtonText = UiText.Get("取消"),
            DefaultButton = ContentDialogButton.Close,
            XamlRoot = XamlRoot
        };
        if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;
        kuroSync.Disconnect(profile);
        ShowKuroSync(InfoBarSeverity.Success, UiText.Format($"已删除记录本 {profile} 的本机库街区凭据；本地进度未改动。"));
        RenderKuroBridgeStatus();
        RefreshLedgerSurfaces();
    }

    private void KuroBridgeRegister_Click(object sender, RoutedEventArgs e)
    {
        var status = KuroBridgeRegistration.EnsureRegistered();
        KuroBridgeStatus.Text = status.Detail;
    }

    private void RenderKuroBridgeStatus() => KuroBridgeStatus.Text = KuroBridgeRegistration.Inspect().Detail;
    private void KuroSyncState_SelectionChanged(object sender, SelectionChangedEventArgs e) => InvalidateKuroSyncPlan();

    private void InvalidateKuroSyncPlan()
    {
        if (restoringKuroSync) return;
        kuroSyncComparison = null;
    }

    private void ShowKuroSync(InfoBarSeverity severity, string message)
    {
        KuroSyncMessage.Severity = severity;
        KuroSyncMessage.Message = message;
        KuroSyncMessage.Visibility = Visibility.Collapsed;
        KuroSyncMessage.IsOpen = false;
        IMao_WinUI.Helpers.AppToast.Show(message, severity);
    }

    private int SelectedKuroSyncStateId() =>
        KuroSyncState.SelectedItem is ComboBoxItem item && int.TryParse(item.Tag?.ToString(), out int stateId) ? stateId : 0;

    private async Task RestoreKuroSyncAsync()
    {
        restoringKuroSync = true;
        try
        {
            RenderSyncLedger();
            kuroSyncShowSynced = await kuroSettings.ReadSettingAsync<bool?>(KuroSyncShowSyncedKey) ?? false;
            kuroSyncShowAll = await kuroSettings.ReadSettingAsync<bool?>(KuroSyncShowAllKey) ?? false;
            int saved = await kuroSettings.ReadSettingAsync<int?>(KuroSyncStateKey) ?? 0;
            string error = await LoadKuroSyncStatesAsync(saved);
            if (error.Length > 0) ShowKuroSync(InfoBarSeverity.Warning, UiText.Format($"暂时无法读取库街区区域列表：{error}"));
            RenderKuroBridgeStatus();
        }
        catch (Exception) { }
        finally { restoringKuroSync = false; }
    }

    /// <summary>同步目标以当前记录本为准，此处仅持久化视图筛选偏好。</summary>
    private async Task SaveKuroSyncStateAsync(int stateId)
    {
        await kuroSettings.SaveSettingAsync(KuroSyncStateKey, stateId);
        await kuroSettings.SaveSettingAsync(KuroSyncShowSyncedKey, kuroSyncShowSynced);
        await kuroSettings.SaveSettingAsync(KuroSyncShowAllKey, kuroSyncShowAll);
    }

    /// <summary>The region list comes from the published map states, so it cannot drift from upstream.</summary>
    private async Task<string> LoadKuroSyncStatesAsync(int selectedTag)
    {
        var items = new List<ComboBoxItem> { new() { Content = UiText.Get("全部区域"), Tag = 0 } };
        string error = "";
        try
        {
            foreach (var region in await kuroSync.GetStatesAsync())
            {
                string label = UiText.IsEnglish
                    ? string.Join(", ", region.Name.Split('、', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries).Select(GameText.Display))
                    : region.Name;
                items.Add(new ComboBoxItem { Content = UiText.IsEnglish ? $"{label} ({region.StateId})" : $"{label}（{region.StateId}）", Tag = region.StateId });
            }
        }
        catch (Exception exception) { error = exception.Message; }
        KuroSyncState.ItemsSource = items;
        KuroSyncState.SelectedItem = items.FirstOrDefault(item => (int)(item.Tag ?? 0) == selectedTag) ?? items[0];
        return error;
    }

    /// <summary>
    /// 以与 IMao 深海夜空暖金主题完全统一的居中弹窗展示库街区点位预览差异。
    /// 返回 true 表示用户点击了「应用同步」。
    /// </summary>
    private async Task<bool> ShowKuroSyncPreviewDialogAsync(string profile, KuroSyncComparison comparison)
    {
        static Brush GetBrush(string key, Windows.UI.Color fallback) =>
            Application.Current.Resources.TryGetValue(key, out var v) && v is Brush b ? b : new SolidColorBrush(fallback);

        var surfaceBrush = GetBrush("IMaoSurfaceBrush", Windows.UI.Color.FromArgb(255, 17, 23, 34));
        var raisedBrush = GetBrush("IMaoRaisedSurfaceBrush", Windows.UI.Color.FromArgb(255, 23, 31, 46));
        var deepInsetBrush = GetBrush("IMaoDeepInsetBrush", Windows.UI.Color.FromArgb(255, 11, 15, 23));
        var borderBrush = GetBrush("IMaoBorderBrush", Windows.UI.Color.FromArgb(255, 34, 44, 60));
        var borderStrongBrush = GetBrush("IMaoBorderStrongBrush", Windows.UI.Color.FromArgb(255, 48, 64, 82));
        var accentBrush = GetBrush("IMaoAccentBrush", Windows.UI.Color.FromArgb(255, 229, 193, 123));
        var accentSoftBrush = GetBrush("IMaoAccentSoftBrush", Windows.UI.Color.FromArgb(31, 229, 193, 123));
        var accentBorderBrush = GetBrush("IMaoAccentBorderBrush", Windows.UI.Color.FromArgb(68, 229, 193, 123));
        var cyanBrush = GetBrush("IMaoCyanBrush", Windows.UI.Color.FromArgb(255, 86, 212, 200));
        var successBrush = GetBrush("IMaoSuccessBrush", Windows.UI.Color.FromArgb(255, 76, 201, 155));
        var warningBrush = GetBrush("IMaoWarningBrush", Windows.UI.Color.FromArgb(255, 234, 179, 84));
        var dangerBrush = GetBrush("IMaoDangerBrush", Windows.UI.Color.FromArgb(255, 238, 107, 107));
        var textBrush = GetBrush("IMaoTextBrush", Windows.UI.Color.FromArgb(255, 242, 239, 233));
        var secondaryBrush = GetBrush("IMaoSecondaryTextBrush", Windows.UI.Color.FromArgb(255, 154, 166, 184));
        var mutedBrush = GetBrush("IMaoMutedTextBrush", Windows.UI.Color.FromArgb(255, 104, 117, 136));
        var toggleStyle = Application.Current.Resources.TryGetValue("IMaoCompactToggleStyle", out var ts) && ts is Style compact ? compact : null;

        // 1. 顶部自定义标题栏：标题 + 记录本名称 + 右侧状态胶囊
        var titleGrid = new Grid { ColumnSpacing = 12 };
        titleGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        titleGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

        var titleLeft = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, VerticalAlignment = VerticalAlignment.Center };
        titleLeft.Children.Add(new TextBlock
        {
            Text = UiText.Get("库街区同步预览"),
            FontSize = 18,
            FontWeight = FontWeights.Bold,
            Foreground = textBrush,
            VerticalAlignment = VerticalAlignment.Center
        });
        titleLeft.Children.Add(new Border
        {
            Background = raisedBrush,
            BorderBrush = borderBrush,
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(6),
            Padding = new Thickness(8, 2, 8, 2),
            VerticalAlignment = VerticalAlignment.Center,
            Child = new TextBlock
            {
                Text = coreHost.ActiveLocalAccount?.Name ?? profile,
                FontSize = 12,
                Foreground = secondaryBrush
            }
        });
        Grid.SetColumn(titleLeft, 0);
        titleGrid.Children.Add(titleLeft);

        string badgeText;
        Brush badgeDot, badgeBg, badgeBorder, badgeFg;
        if (comparison.ToCancel > 0)
        {
            badgeText = UiText.Format($"含 {comparison.ToCancel} 项取消变更");
            badgeDot = warningBrush;
            badgeFg = warningBrush;
            badgeBg = accentSoftBrush;
            badgeBorder = accentBorderBrush;
        }
        else if (!comparison.NeedsApply)
        {
            badgeText = UiText.Get("已完全一致");
            badgeDot = successBrush;
            badgeFg = successBrush;
            badgeBg = new SolidColorBrush(Windows.UI.Color.FromArgb(28, 76, 201, 155));
            badgeBorder = new SolidColorBrush(Windows.UI.Color.FromArgb(72, 76, 201, 155));
        }
        else
        {
            badgeText = UiText.Format($"待拉取 {comparison.ToFetch} · 待推送 {comparison.ToUpload}");
            badgeDot = accentBrush;
            badgeFg = accentBrush;
            badgeBg = accentSoftBrush;
            badgeBorder = accentBorderBrush;
        }
        var badgeRow = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6, VerticalAlignment = VerticalAlignment.Center };
        badgeRow.Children.Add(new Microsoft.UI.Xaml.Shapes.Ellipse { Width = 7, Height = 7, Fill = badgeDot, VerticalAlignment = VerticalAlignment.Center });
        badgeRow.Children.Add(new TextBlock { Text = badgeText, FontSize = 12, FontWeight = FontWeights.SemiBold, Foreground = badgeFg });
        var statusBadge = new Border
        {
            Background = badgeBg,
            BorderBrush = badgeBorder,
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(12),
            Padding = new Thickness(10, 4, 10, 4),
            VerticalAlignment = VerticalAlignment.Center,
            Child = badgeRow
        };
        Grid.SetColumn(statusBadge, 1);
        titleGrid.Children.Add(statusBadge);

        // 2. 四格横向数字概览卡片
        Border BuildMetricCard(string label, int value, Brush valueBrush)
        {
            var stack = new StackPanel { Spacing = 2 };
            stack.Children.Add(new TextBlock { Text = label, FontSize = 11.5, Foreground = secondaryBrush });
            stack.Children.Add(new TextBlock
            {
                Text = value.ToString(),
                FontSize = 20,
                FontWeight = FontWeights.Bold,
                Foreground = valueBrush
            });
            return new Border
            {
                Background = raisedBrush,
                BorderBrush = borderBrush,
                BorderThickness = new Thickness(1),
                CornerRadius = new CornerRadius(10),
                Padding = new Thickness(14, 10, 14, 10),
                Child = stack
            };
        }

        var metricsGrid = new Grid { ColumnSpacing = 10 };
        for (int i = 0; i < 4; ++i) metricsGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        var mLocal = BuildMetricCard(UiText.Get("本地已完成"), comparison.LocalCompleted, textBrush);
        var mCloud = BuildMetricCard(UiText.Get("库街区已完成"), comparison.CloudCompleted, textBrush);
        var mPush = BuildMetricCard(UiText.Get("待推送"), comparison.ToUpload, comparison.ToUpload > 0 ? accentBrush : mutedBrush);
        var mPull = BuildMetricCard(UiText.Get("待拉取"), comparison.ToFetch, comparison.ToFetch > 0 ? cyanBrush : mutedBrush);
        Grid.SetColumn(mLocal, 0);
        Grid.SetColumn(mCloud, 1);
        Grid.SetColumn(mPush, 2);
        Grid.SetColumn(mPull, 3);
        metricsGrid.Children.Add(mLocal);
        metricsGrid.Children.Add(mCloud);
        metricsGrid.Children.Add(mPush);
        metricsGrid.Children.Add(mPull);

        // 3. 仅在有“取消风险”或“云端为空”时显示一条克制的定制提示条
        Border? noticeBanner = null;
        if (comparison.ToCancel > 0 || comparison.CloudCompleted == 0)
        {
            bool isCancel = comparison.ToCancel > 0;
            string noticeText = isCancel
                ? UiText.Format($"注意：有 {comparison.ToCancel} 个本地已完成点在库街区已被取消，点击「应用同步」将同步取消；若不想取消请先关闭弹窗。")
                : UiText.Get("库街区当前没有已完成点位，并非出错。") + (comparison.LocalCompleted > 0 ? UiText.Get("点击「应用同步」可将本地完成点推送到库街区。") : "");
            noticeBanner = new Border
            {
                Background = isCancel ? new SolidColorBrush(Windows.UI.Color.FromArgb(26, 238, 107, 107)) : accentSoftBrush,
                BorderBrush = isCancel ? new SolidColorBrush(Windows.UI.Color.FromArgb(80, 238, 107, 107)) : accentBorderBrush,
                BorderThickness = new Thickness(1),
                CornerRadius = new CornerRadius(8),
                Padding = new Thickness(12, 8, 12, 8),
                Child = new TextBlock
                {
                    Text = noticeText,
                    FontSize = 12.5,
                    Foreground = isCancel ? dangerBrush : accentBrush,
                    TextWrapping = TextWrapping.Wrap
                }
            };
        }

        // 4. 轻量表格工具栏（左侧“区域明细”，右侧两个紧凑无框开关）
        var showSyncedToggle = new ToggleSwitch { IsOn = kuroSyncShowSynced };
        var showAllToggle = new ToggleSwitch { IsOn = kuroSyncShowAll };
        if (toggleStyle is not null)
        {
            showSyncedToggle.Style = toggleStyle;
            showAllToggle.Style = toggleStyle;
        }

        StackPanel BuildInlineSwitch(string text, ToggleSwitch sw)
        {
            var sp = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, VerticalAlignment = VerticalAlignment.Center };
            sp.Children.Add(new TextBlock { Text = text, FontSize = 12.5, Foreground = secondaryBrush, VerticalAlignment = VerticalAlignment.Center });
            sp.Children.Add(sw);
            return sp;
        }

        var toolbarGrid = new Grid { Margin = new Thickness(2, 2, 2, 0) };
        toolbarGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        toolbarGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var tableHeading = new TextBlock
        {
            Text = UiText.Get("区域明细"),
            FontSize = 13,
            FontWeight = FontWeights.SemiBold,
            Foreground = textBrush,
            VerticalAlignment = VerticalAlignment.Center
        };
        var switchStrip = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 16, VerticalAlignment = VerticalAlignment.Center };
        switchStrip.Children.Add(BuildInlineSwitch(UiText.Get("显示已同步数"), showSyncedToggle));
        switchStrip.Children.Add(BuildInlineSwitch(UiText.Get("显示无差异区域"), showAllToggle));
        Grid.SetColumn(tableHeading, 0);
        Grid.SetColumn(switchStrip, 1);
        toolbarGrid.Children.Add(tableHeading);
        toolbarGrid.Children.Add(switchStrip);

        // 5. 深色内嵌表格卡片（右侧预留 16px 滚动条安全槽道，避免悬浮滚动条遮挡最右列数字）
        var tableGrid = new Grid { ColumnSpacing = 18, RowSpacing = 0 };
        var emptyHint = new TextBlock
        {
            Text = UiText.Get("所有区域点位进度均已一致，无需同步。如需查看各区域统计，可打开右上角「显示无差异区域」。"),
            FontSize = 12.5,
            Foreground = secondaryBrush,
            TextWrapping = TextWrapping.Wrap,
            HorizontalAlignment = HorizontalAlignment.Center,
            Margin = new Thickness(0, 14, 0, 14),
            Visibility = Visibility.Collapsed
        };

        var tableContainer = new StackPanel
        {
            Spacing = 0,
            Padding = new Thickness(14, 10, 18, 10)
        };
        tableContainer.Children.Add(tableGrid);
        tableContainer.Children.Add(emptyHint);

        var tableScroll = new ScrollViewer
        {
            MaxHeight = 330,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            Content = tableContainer
        };
        var tableCard = new Border
        {
            Background = deepInsetBrush,
            BorderBrush = borderBrush,
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(10),
            Padding = new Thickness(0),
            Child = tableScroll
        };

        var footerText = new TextBlock
        {
            FontSize = 11.5,
            Foreground = mutedBrush,
            TextWrapping = TextWrapping.Wrap
        };

        Microsoft.UI.Xaml.Media.Animation.Storyboard? activeResizeAnim = null;

        void RefreshTable(bool animate)
        {
            double fromHeight = tableCard.ActualHeight;
            RenderKuroSyncComparison(comparison, profile, tableGrid, emptyHint, footerText, () => RefreshTable(animate: true));

            if (!animate || fromHeight <= 1) return;

            // 计算重绘后的自然高度并平滑过渡，避免开关切换时弹窗高度突兀跳变
            double availableWidth = tableCard.ActualWidth > 2 ? tableCard.ActualWidth - 2 : 618;
            tableContainer.Measure(new Windows.Foundation.Size(availableWidth, double.PositiveInfinity));
            double targetHeight = Math.Min(330, Math.Max(48, tableContainer.DesiredSize.Height)) + 2;
            if (Math.Abs(targetHeight - fromHeight) < 1) return;

            activeResizeAnim?.Stop();
            tableCard.Height = fromHeight;

            var sb = new Microsoft.UI.Xaml.Media.Animation.Storyboard();
            var heightAnim = new Microsoft.UI.Xaml.Media.Animation.DoubleAnimation
            {
                From = fromHeight,
                To = targetHeight,
                Duration = new Duration(TimeSpan.FromMilliseconds(220)),
                EnableDependentAnimation = true,
                EasingFunction = new Microsoft.UI.Xaml.Media.Animation.CubicEase
                {
                    EasingMode = Microsoft.UI.Xaml.Media.Animation.EasingMode.EaseOut
                }
            };
            Microsoft.UI.Xaml.Media.Animation.Storyboard.SetTarget(heightAnim, tableCard);
            Microsoft.UI.Xaml.Media.Animation.Storyboard.SetTargetProperty(heightAnim, "Height");
            sb.Children.Add(heightAnim);

            var fadeAnim = new Microsoft.UI.Xaml.Media.Animation.DoubleAnimation
            {
                From = 0.65,
                To = 1.0,
                Duration = new Duration(TimeSpan.FromMilliseconds(180)),
                EasingFunction = new Microsoft.UI.Xaml.Media.Animation.CubicEase
                {
                    EasingMode = Microsoft.UI.Xaml.Media.Animation.EasingMode.EaseOut
                }
            };
            Microsoft.UI.Xaml.Media.Animation.Storyboard.SetTarget(fadeAnim, tableContainer);
            Microsoft.UI.Xaml.Media.Animation.Storyboard.SetTargetProperty(fadeAnim, "Opacity");
            sb.Children.Add(fadeAnim);

            sb.Completed += (_, _) =>
            {
                // 动画完成后恢复自适应高度，避免窗口缩放时被锁死
                if (activeResizeAnim == sb) tableCard.Height = double.NaN;
            };
            activeResizeAnim = sb;
            sb.Begin();
        }

        showSyncedToggle.Toggled += async (_, _) =>
        {
            kuroSyncShowSynced = showSyncedToggle.IsOn;
            await kuroSettings.SaveSettingAsync(KuroSyncShowSyncedKey, kuroSyncShowSynced);
            RefreshTable(animate: false);
        };
        showAllToggle.Toggled += async (_, _) =>
        {
            kuroSyncShowAll = showAllToggle.IsOn;
            await kuroSettings.SaveSettingAsync(KuroSyncShowAllKey, kuroSyncShowAll);
            RefreshTable(animate: true);
        };

        RefreshTable(animate: false);

        var root = new StackPanel { Spacing = 12, MinWidth = 620 };
        root.Children.Add(metricsGrid);
        if (noticeBanner is not null) root.Children.Add(noticeBanner);
        root.Children.Add(toolbarGrid);
        root.Children.Add(tableCard);
        root.Children.Add(footerText);

        var dialog = new ContentDialog
        {
            Title = titleGrid,
            Content = root,
            CloseButtonText = comparison.NeedsApply ? UiText.Get("取消") : UiText.Get("关闭"),
            // 无差异时不把“关闭”标为刺眼的金色主按钮，保持柔和次级风格
            DefaultButton = comparison.NeedsApply ? ContentDialogButton.Primary : ContentDialogButton.None,
            Background = surfaceBrush,
            BorderBrush = borderStrongBrush,
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(14),
            XamlRoot = XamlRoot
        };
        if (comparison.NeedsApply) dialog.PrimaryButtonText = UiText.Get("应用同步");
        dialog.Resources["ContentDialogMaxWidth"] = 740.0;
        dialog.Resources["ContentDialogBackground"] = surfaceBrush;
        dialog.Resources["ContentDialogTopOverlay"] = surfaceBrush;
        dialog.Resources["ContentDialogSeparatorBorderBrush"] = borderBrush;

        return await dialog.ShowAsync() == ContentDialogResult.Primary && comparison.NeedsApply;
    }

    /// <summary>
    /// 渲染弹窗内的点位对比表。按语义对非零变更列着色，关闭「显示无差异区域」且无差异时隐藏明细。
    /// </summary>
    private void RenderKuroSyncComparison(
        KuroSyncComparison comparison,
        string profile,
        Grid targetGrid,
        TextBlock emptyHint,
        TextBlock footerText,
        Action rerender)
    {
        targetGrid.Children.Clear();
        targetGrid.ColumnDefinitions.Clear();
        targetGrid.RowDefinitions.Clear();

        var headers = new List<string> { UiText.Get("范围"), UiText.Get("本地"), UiText.Get("待推送"), UiText.Get("将被取消"), UiText.Get("云端"), UiText.Get("待拉取") };
        if (kuroSyncShowSynced) headers.Add(UiText.Get("已同步"));
        for (int column = 0; column < headers.Count; ++column)
            targetGrid.ColumnDefinitions.Add(new ColumnDefinition
            { Width = column == 0 ? new GridLength(1, GridUnitType.Star) : GridLength.Auto });

        bool allRegions = SelectedKuroSyncStateId() == 0;
        if (allRegions)
        {
            var all = comparison.Regions.OrderBy(region => region.StateId).ToList();
            var differing = all.Where(region => region.HasDifference).ToList();
            if (!kuroSyncShowAll && differing.Count == 0)
            {
                targetGrid.Visibility = Visibility.Collapsed;
                emptyHint.Visibility = Visibility.Visible;
            }
            else
            {
                targetGrid.Visibility = Visibility.Visible;
                emptyHint.Visibility = Visibility.Collapsed;
                AddKuroSyncRow(targetGrid, headers.ToArray(), numeric: true, header: true);
                var shown = kuroSyncShowAll ? all : differing;
                string label = kuroSyncShowAll ? UiText.Get("全部区域") : UiText.Format($"有差异的区域（{differing.Count}）");
                AddKuroSyncRow(targetGrid, Cells(label,
                        shown.Sum(region => region.LocalCompleted), shown.Sum(region => region.ToUpload),
                        shown.Sum(region => region.ToCancel), shown.Sum(region => region.CloudCompleted),
                        shown.Sum(region => region.ToFetch), shown.Sum(region => region.BothCompleted)),
                    numeric: true, header: false, em: true);
                foreach (var region in shown)
                {
                    var parts = RegionParts(region);
                    AddKuroSyncRow(targetGrid, Cells(RegionName(region), region.LocalCompleted, region.ToUpload, region.ToCancel,
                            region.CloudCompleted, region.ToFetch, region.BothCompleted),
                        numeric: true, header: false,
                        scope: BuildKuroSyncScope(region, parts, rerender),
                        detail: parts.Length > 1 && kuroSyncWorldExpanded ? UiText.Get("包含：") + string.Join(UiText.IsEnglish ? ", " : "、", parts.Select(GameText.Display)) : null);
                }
            }
        }
        else
        {
            targetGrid.Visibility = Visibility.Visible;
            emptyHint.Visibility = Visibility.Collapsed;
            AddKuroSyncRow(targetGrid, headers.ToArray(), numeric: true, header: true);
            foreach (var region in comparison.Regions)
                AddKuroSyncRow(targetGrid, Cells(RegionName(region), region.LocalCompleted, region.ToUpload, region.ToCancel,
                        region.CloudCompleted, region.ToFetch, region.BothCompleted),
                    numeric: true, header: false);
        }

        var footer = new List<string>
        {
            UiText.Get("待推送＝待写回库街区的本地状态变更；待拉取＝库街区已完成、本地尚未同步的点位。")
        };
        if (comparison.PendingLocal > 0) footer.Add(UiText.Format($"当前本地待上传队列共 {comparison.PendingLocal} 项。"));
        if (comparison.Unmapped > 0)
        {
            string report = kuroSync.WriteUnmappedReport(profile, comparison);
            footer.Add(UiText.Format($"另有 {comparison.Unmapped} 个库街区点位未匹配本地目录（明细：{report}）。"));
        }
        footerText.Text = string.Join(" ", footer);

        string[] Cells(string scope, int local, int toUpload, int toCancel, int cloud, int toFetch, int both)
        {
            var cells = new List<string> { scope, local.ToString(), toUpload.ToString(), toCancel.ToString(), cloud.ToString(), toFetch.ToString() };
            if (kuroSyncShowSynced) cells.Add(both.ToString());
            return cells.ToArray();
        }
    }

    /// <summary>State 8 为大世界，官方名称包含其子区域列表。</summary>
    private static string RegionName(KuroSyncRegionComparison region) => region.StateId == 8 ? UiText.Get("大世界") : GameText.Display(region.Name);

    private static string[] RegionParts(KuroSyncRegionComparison region) =>
        region.StateId == 8 ? region.Name.Split('、', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries) : Array.Empty<string>();

    private FrameworkElement BuildKuroSyncScope(KuroSyncRegionComparison region, string[] parts, Action rerender)
    {
        var label = new TextBlock { Text = RegionName(region), TextTrimming = TextTrimming.CharacterEllipsis, VerticalAlignment = VerticalAlignment.Center };
        if (parts.Length <= 1) return label;
        var panel = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4, VerticalAlignment = VerticalAlignment.Center };
        panel.Children.Add(label);
        var toggle = new HyperlinkButton
        {
            Content = kuroSyncWorldExpanded ? UiText.Get("收起") : UiText.Get("展开"),
            Padding = new Thickness(4, 0, 4, 0),
            MinHeight = 0,
            FontSize = 12,
            VerticalAlignment = VerticalAlignment.Center
        };
        toggle.Click += (_, _) => { kuroSyncWorldExpanded = !kuroSyncWorldExpanded; rerender(); };
        panel.Children.Add(toggle);
        return panel;
    }

    private static void AddKuroSyncRow(Grid targetGrid, IReadOnlyList<string> cells, bool numeric, bool header, bool em = false, FrameworkElement? scope = null, string? detail = null)
    {
        static Brush GetBrush(string key, Windows.UI.Color fallback) =>
            Application.Current.Resources.TryGetValue(key, out var v) && v is Brush b ? b : new SolidColorBrush(fallback);

        var borderBrush = GetBrush("IMaoBorderBrush", Windows.UI.Color.FromArgb(255, 34, 44, 60));
        var raisedBrush = GetBrush("IMaoRaisedSurfaceBrush", Windows.UI.Color.FromArgb(255, 23, 31, 46));
        var accentBrush = GetBrush("IMaoAccentBrush", Windows.UI.Color.FromArgb(255, 229, 193, 123));
        var cyanBrush = GetBrush("IMaoCyanBrush", Windows.UI.Color.FromArgb(255, 86, 212, 200));
        var dangerBrush = GetBrush("IMaoDangerBrush", Windows.UI.Color.FromArgb(255, 238, 107, 107));
        var textBrush = GetBrush("IMaoTextBrush", Windows.UI.Color.FromArgb(255, 242, 239, 233));
        var secondaryBrush = GetBrush("IMaoSecondaryTextBrush", Windows.UI.Color.FromArgb(255, 154, 166, 184));
        var mutedBrush = GetBrush("IMaoMutedTextBrush", Windows.UI.Color.FromArgb(255, 104, 117, 136));

        int row = targetGrid.RowDefinitions.Count;
        targetGrid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

        // 合计行用微亮圆角背景突出，表头下方画 1px 细分割线
        if (em)
        {
            var rowBg = new Border
            {
                Background = raisedBrush,
                CornerRadius = new CornerRadius(6),
                Margin = new Thickness(-6, 3, -6, 3)
            };
            Grid.SetRow(rowBg, row);
            Grid.SetColumn(rowBg, 0);
            Grid.SetColumnSpan(rowBg, cells.Count);
            targetGrid.Children.Add(rowBg);
        }

        var cellMargin = header ? new Thickness(0, 0, 0, 8) : new Thickness(0, 6, 0, 6);
        for (int column = 0; column < cells.Count; ++column)
        {
            if (column == 0 && scope is not null)
            {
                scope.Margin = cellMargin;
                Grid.SetRow(scope, row);
                Grid.SetColumn(scope, 0);
                targetGrid.Children.Add(scope);
                continue;
            }
            string cellText = cells[column];
            Brush fg = header ? secondaryBrush : textBrush;
            if (!header && numeric && column > 0 && int.TryParse(cellText, out int num))
            {
                if (num == 0) fg = mutedBrush;
                else if (column == 2) fg = accentBrush;     // 待推送：暖金
                else if (column == 3) fg = dangerBrush;     // 将被取消：柔红
                else if (column == 5) fg = cyanBrush;       // 待拉取：青色
            }
            var block = new TextBlock
            {
                Text = cellText,
                FontSize = header ? 12 : 13,
                Foreground = fg,
                TextTrimming = TextTrimming.CharacterEllipsis,
                TextAlignment = numeric && column > 0 ? TextAlignment.Right : TextAlignment.Left,
                VerticalAlignment = VerticalAlignment.Center,
                Margin = cellMargin
            };
            if (header || em || (numeric && column is 2 or 3 or 5 && cellText != "0"))
                block.FontWeight = FontWeights.SemiBold;
            Grid.SetRow(block, row);
            Grid.SetColumn(block, column);
            targetGrid.Children.Add(block);
        }

        if (header)
        {
            int sepRow = targetGrid.RowDefinitions.Count;
            targetGrid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            var sep = new Border { Height = 1, Background = borderBrush, Margin = new Thickness(0, 0, 0, 4) };
            Grid.SetRow(sep, sepRow);
            Grid.SetColumn(sep, 0);
            Grid.SetColumnSpan(sep, cells.Count);
            targetGrid.Children.Add(sep);
        }

        if (detail is null) return;
        int detailRow = targetGrid.RowDefinitions.Count;
        targetGrid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        var text = new TextBlock
        {
            Text = detail,
            FontSize = 11.5,
            Foreground = mutedBrush,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 6)
        };
        Grid.SetRow(text, detailRow);
        Grid.SetColumn(text, 0);
        Grid.SetColumnSpan(text, cells.Count);
        targetGrid.Children.Add(text);
    }
    private void OpenRoutes_Click(object sender, RoutedEventArgs e) => OpenDirectory(IMao_WinUI.Helpers.UserDataPaths.SavedRoutes);
    private static void OpenDirectory(string path)
    { if (Directory.Exists(path)) System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(path) { UseShellExecute = true, Verb = "open" }); }
    private void ApplyWindowCompatibility_Click(object sender, RoutedEventArgs e)
    {
        bool ok = IMao_WinUI.Helpers.BitBltRegistryHelper.TryDisableSwapEffectUpgrade(out var error);
        RuntimeMessage.Severity = ok ? InfoBarSeverity.Success : InfoBarSeverity.Error;
        RuntimeMessage.Message = ok ? UiText.Get("Windows 窗口兼容设置已应用。") : error;
        RuntimeMessage.IsOpen = true;
    }
    private void RestoreWindowCompatibility_Click(object sender, RoutedEventArgs e)
    {
        bool ok = IMao_WinUI.Helpers.BitBltRegistryHelper.TryRestoreSwapEffectUpgrade(out var error);
        RuntimeMessage.Severity = ok ? InfoBarSeverity.Success : InfoBarSeverity.Error;
        RuntimeMessage.Message = ok ? UiText.Get("已恢复 Windows 图形默认设置，重启游戏后生效。") : error;
        RuntimeMessage.IsOpen = true;
    }

    // 允许从总览页深链直达指定设置工作台（如 "sync" 或 "display"）
    public static string? RequestedCategory { get; set; }

    private async Task RestoreCloseWindowActionAsync()
    {
        CloseWindowActionBox.IsEnabled = false;
        try { CloseWindowActionBox.SelectedIndex = (int)await WindowCloseSettings.ReadAsync(kuroSettings); }
        catch (Exception error) { coreHost.ReportUserError(UiText.Get("无法读取关闭窗口设置：") + error.Message); }
        finally { CloseWindowActionBox.IsEnabled = true; }
    }

    private async void CloseWindowAction_Changed(object sender, SelectionChangedEventArgs e)
    {
        if (!IsLoaded || !CloseWindowActionBox.IsEnabled || CloseWindowActionBox.SelectedIndex < 0) return;
        CloseWindowActionBox.IsEnabled = false;
        try { await WindowCloseSettings.SaveAsync(kuroSettings, (WindowCloseAction)CloseWindowActionBox.SelectedIndex); }
        catch (Exception error)
        {
            coreHost.ReportUserError(UiText.Get("无法保存关闭窗口设置：") + error.Message);
            await RestoreCloseWindowActionAsync();
        }
        finally { CloseWindowActionBox.IsEnabled = true; }
    }

    private void SettingsCategory_Click(object sender, RoutedEventArgs e) =>
        ApplySettingsCategory((sender as Button)?.Tag as string ?? "sync");

    public void ApplySettingsCategory(string key)
    {
        bool showAll = key == "all";
        SettingsGroup_Display.Visibility = showAll || key == "display" ? Visibility.Visible : Visibility.Collapsed;
        SettingsGroup_Input.Visibility = showAll || key == "input" ? Visibility.Visible : Visibility.Collapsed;
        SettingsGroup_Sync.Visibility = showAll || key == "sync" ? Visibility.Visible : Visibility.Collapsed;
        SettingsGroup_Updates.Visibility = showAll || key == "updates" ? Visibility.Visible : Visibility.Collapsed;
        SettingsGroup_System.Visibility = showAll || key == "system" ? Visibility.Visible : Visibility.Collapsed;
        SettingsGroup_Experimental.Visibility = showAll || key == "experimental" ? Visibility.Visible : Visibility.Collapsed;
        SettingsGroup_Other.Visibility = showAll || key == "other" ? Visibility.Visible : Visibility.Collapsed;

        var primaryStyle = Application.Current.Resources["IMaoPrimaryButtonStyle"] as Style;
        var secondaryStyle = Application.Current.Resources["IMaoSecondaryButtonStyle"] as Style;
        foreach (var child in SettingsCategoryBar.Children)
        {
            if (child is Button button)
            {
                bool active = Equals(button.Tag as string, key);
                if (primaryStyle is not null && secondaryStyle is not null)
                {
                    button.Style = active ? primaryStyle : secondaryStyle;
                }
            }
        }
    }
}
