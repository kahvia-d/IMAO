using IMao_WinUI.Models;
using IMao_WinUI.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace IMao_WinUI.Views.Controls;

public sealed partial class FilterControl : UserControl
{
    public sealed record CategoryChoice(string Key, string Name, IReadOnlyList<MapFilterItem> Items);
    private readonly FilterSelectionService selection;
    private readonly Dictionary<string, FilterSelectionRow> rows;
    private List<FilterSelectionRow> visibleRows = new();
    private bool ready, subscribed, compactMode;
    public FilterSelectionService Selection => selection;
    public Button? AdditionalFilterButton
    {
        get => AdditionalToolHost.Content as Button;
        set { AdditionalToolHost.Content = value; AdditionalToolHost.Visibility = value is null ? Visibility.Collapsed : Visibility.Visible; }
    }
    public string Attribution
    {
        set { AttributionText.Text = value; AttributionText.Visibility = string.IsNullOrEmpty(value) ? Visibility.Collapsed : Visibility.Visible; }
    }
    public string AdditionalStatus
    {
        set { AdditionalFilterStatus.Text = value; AdditionalFilterStatus.Visibility = string.IsNullOrEmpty(value) ? Visibility.Collapsed : Visibility.Visible; }
    }


    public bool CompactMode
    {
        get => compactMode;
        set
        {
            compactMode = value;
            if (ready) UpdateCompactLayout(ActualHeight);
            if (!value) return;
            SearchBox.CornerRadius = CategoryPicker.CornerRadius = PresetPicker.CornerRadius = new CornerRadius(6);
            static SolidColorBrush Brush(uint rgb) =>
                new(Windows.UI.Color.FromArgb(255, (byte)(rgb >> 16), (byte)(rgb >> 8), (byte)rgb));
            foreach (var button in new[] { SelectResults, ClearResults, CatalogNotice, RetrySync, EnemyEntry, EnemyClose })
            {
                button.CornerRadius = new CornerRadius(4);
                button.Background = Brush(0x181B21);
                button.Foreground = Brush(0xF1F0EB);
                button.BorderBrush = Brush(0x343944);
                button.BorderThickness = new Thickness(1);
            }
            // 关闭网格项入场过渡动画，避免筛选切换闪烁。
            FilterItems.ItemContainerTransitions = new Microsoft.UI.Xaml.Media.Animation.TransitionCollection();
            SelectedOnly.Resources["ToggleButtonBackgroundCheckedPointerOver"] = Brush(0xEFE0B8);
            SelectedOnly.Resources["ToggleButtonBackgroundCheckedPressed"] = Brush(0xC6AB6C);
        }
    }
    public FilterControl() : this(App.GetService<FilterSelectionService>()) { }
    public FilterControl(FilterSelectionService service)
    {
        selection = service;
        rows = selection.Rows.ToDictionary(row => row.Id, StringComparer.Ordinal);
        InitializeComponent();
        FilterDescription.Text = L("按库街区分类查找点位，也可按角色、武器选择养成材料。勾选后自动保存。",
            "Browse categories or choose materials by character and weapon. Changes are saved automatically.");
        SearchBox.PlaceholderText = selection.ItemSearch;
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(SearchBox, SearchBox.PlaceholderText);
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(CategoryPicker, L("点位分类", "Map category"));
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(PresetPicker, L("角色或武器", "Character or weapon"));
        SelectedOnly.Content = selection.SelectedOnly;
        SelectResults.Content = selection.EnableResults;
        ClearResults.Content = selection.DisableResults;
        EmptyMessage.Text = selection.EmptyResults;
        var catalog = selection.Catalog;
        var choices = new List<CategoryChoice> { new("all", selection.AllCategories, catalog.Items) };
        choices.AddRange(catalog.Categories.Select(group => new CategoryChoice(group.Key, selection.CategoryLabel(group.Name), group.Items)));
        if (catalog.CharacterGroups.Count > 0) choices.Add(new("characters", selection.Characters, Array.Empty<MapFilterItem>()));
        if (catalog.WeaponGroups.Count > 0) choices.Add(new("weapons", selection.Weapons, Array.Empty<MapFilterItem>()));
        CategoryPicker.ItemsSource = choices;
        CategoryPicker.SelectedItem = choices.FirstOrDefault(choice => choice.Name == L("收集物", "Collectibles")) ?? choices[0];
        FilterWarning.Message = CatalogNoticeText.Text = selection.CatalogWarning;
        ready = true;
        RefreshResults();
        Loaded += Control_Loaded;
        Unloaded += Control_Unloaded;
    }
    private void Control_Loaded(object sender, RoutedEventArgs e) => ResumeSelection();
    private void ResumeSelection()
    {
        if (!subscribed) { selection.Changed += Selection_Changed; subscribed = true; }
        RefreshResults(); UpdateCompactLayout(ActualHeight);
    }
    private void Control_Unloaded(object sender, RoutedEventArgs e)
    {
        CloseEnemyPanel(false, false);
        if (subscribed) { selection.Changed -= Selection_Changed; subscribed = false; }
        CategoryPicker.IsDropDownOpen = PresetPicker.IsDropDownOpen = false;
        CatalogNotice.Flyout.Hide();
        // WinUI may deliver an old Unloaded after the same control has been reparented
        // and Loaded again. Reconcile once after that event batch without retaining an
        // off-screen cached page's subscription.
        DispatcherQueue.TryEnqueue(() => { if (IsLoaded) ResumeSelection(); });
    }
    private void Selection_Changed(object? sender, EventArgs e) => RefreshResults();
    private string L(string chinese, string english) => selection.English ? english : chinese;
    private void FilterControl_SizeChanged(object sender, SizeChangedEventArgs e) => UpdateCompactLayout(e.NewSize.Height);
    private void UpdateCompactLayout(double height)
    {
        bool narrow = ActualWidth < 520;
        SearchColumn.Width = narrow ? new GridLength(1, GridUnitType.Star) : new GridLength(260);
        CategoryColumn.Width = narrow ? new GridLength(0) : new GridLength(1, GridUnitType.Star);
        Grid.SetColumn(CategoryTools, narrow ? 0 : 1);
        Grid.SetRow(CategoryTools, narrow ? 1 : 0);
        SearchFilterGrid.ColumnSpacing = narrow ? 0 : 8;
        SearchFilterGrid.RowSpacing = narrow ? 8 : 0;
        CategoryPicker.Width = Math.Min(196, Math.Max(1, ActualWidth));
        PresetPicker.Width = Math.Min(210, Math.Max(1, ActualWidth));
        AttributionText.MaxWidth = Math.Max(1, ActualWidth - 20);
        bool compact = CompactMode || height < 460;
        FilterEyebrow.Visibility = Visibility.Collapsed;
        FilterDescription.Visibility = compact ? Visibility.Collapsed : Visibility.Visible;
        FilterTitle.Visibility = CompactMode ? Visibility.Collapsed : Visibility.Visible;
        FilterToolbar.Spacing = compact ? 6 : 10;
        FilterWarning.IsOpen = !compact && selection.CatalogWarning.Length > 0;
        CatalogNotice.Visibility = compact && selection.CatalogWarning.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        FilterToolbarScroll.MaxHeight = Math.Max(100, height - 108);
        if (enemyDraft != null) LayoutEnemyPanel();
    }
    private void RefreshResults()
    {
        if (!ready) return;
        var choice = CategoryPicker.SelectedItem as CategoryChoice;
        IEnumerable<MapFilterItem> items = choice?.Items ?? selection.Catalog.Items;
        if (choice?.Key is "characters" or "weapons") items = (PresetPicker.SelectedItem as MapFilterGroup)?.Items ?? Array.Empty<MapFilterItem>();
        var query = SearchBox.Text.Trim();
        var group = PresetPicker.SelectedItem as MapFilterGroup;
        bool groupNameMatches = choice?.Key is "characters" or "weapons" && group is not null && query.Length > 0 &&
            (group.Name.Contains(query, StringComparison.OrdinalIgnoreCase) ||
             IMao_WinUI.Core.Helpers.GameText.InEnglish(group.Name).Contains(query, StringComparison.OrdinalIgnoreCase) ||
             group.Acronym.Contains(query, StringComparison.OrdinalIgnoreCase));
        UpdateEnemyTools(choice?.Key);
        if (choice?.Key == EnemyFilter.CategoryKey) items = items.Where(enemyFilter.Matches);
        var next = items.Where(item => groupNameMatches || item.Matches(query)).Select(item => rows[item.Id])
            .Where(row => SelectedOnly.IsChecked != true || row.IsEnabled).ToList();
        if (!next.SequenceEqual(visibleRows))
        {
            visibleRows = next; FilterItems.ItemsSource = visibleRows;
        }
        EmptyMessage.Visibility = visibleRows.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        SelectionSummary.Text = selection.Summary(visibleRows.Count);
        SelectResults.IsEnabled = visibleRows.Any(row => !row.IsEnabled);
        ClearResults.IsEnabled = visibleRows.Any(row => row.IsEnabled);
        SyncStatus.Text = selection.Message;
        SyncStatus.Foreground = (Brush)Application.Current.Resources[selection.HasSaveError ? "IMaoDangerBrush" : selection.IsSyncPending ? "IMaoWarningBrush" : "IMaoSecondaryTextBrush"];
        RetrySync.Visibility = selection.IsSyncPending && !selection.IsSynchronizing ? Visibility.Visible : Visibility.Collapsed;
        if (enemyDraft != null) PreviewEnemyFilter();
    }
    private void RefreshPresets(bool reset)
    {
        var key = (CategoryPicker.SelectedItem as CategoryChoice)?.Key;
        bool isPreset = key is "characters" or "weapons";
        var groups = key == "characters" ? selection.Catalog.CharacterGroups : selection.Catalog.WeaponGroups;
        var presets = isPreset ? groups.Where(group => group.Matches(SearchBox.Text)).ToArray() : Array.Empty<MapFilterGroup>();
        var previous = reset ? null : PresetPicker.SelectedItem as MapFilterGroup;
        ready = false;
        PresetPicker.Visibility = isPreset ? Visibility.Visible : Visibility.Collapsed;
        PresetPicker.ItemsSource = presets;
        PresetPicker.SelectedItem = previous is not null && presets.Contains(previous) ? previous : presets.FirstOrDefault();
        SearchBox.PlaceholderText = isPreset ? selection.PresetSearch : selection.ItemSearch;
        ready = true;
    }
    private void CategoryPicker_SelectionChanged(object sender, SelectionChangedEventArgs e) { if (ready) { RefreshPresets(true); RefreshResults(); } }
    private void PresetPicker_SelectionChanged(object sender, SelectionChangedEventArgs e) => RefreshResults();
    // TextChanged can be deferred while XAML is completing layout/focus changes. Apply
    // the current text synchronously so a following bulk action cannot use old results.
    private void SearchBox_TextChanging(TextBox sender, TextBoxTextChangingEventArgs e) { if (ready) { RefreshPresets(false); RefreshResults(); } }
    private void SelectedOnly_Click(object sender, RoutedEventArgs e) => RefreshResults();
    private void SelectResults_Click(object sender, RoutedEventArgs e) => selection.SetEnabled(visibleRows.Select(row => row.Id).ToArray(), true);
    private void ClearResults_Click(object sender, RoutedEventArgs e) => selection.SetEnabled(visibleRows.Select(row => row.Id).ToArray(), false);
    private void RetrySync_Click(object sender, RoutedEventArgs e) => selection.RetrySynchronization();
    private void Item_Click(object sender, RoutedEventArgs e)
    {
        if (!ready || sender is not CheckBox { Tag: FilterSelectionRow row } box) return;
        selection.SetEnabled([row.Id], box.IsChecked == true);
        // Restore the saved value without replacing the OneWay binding with a local
        // IsChecked value: that disconnects later bulk edits from this realized box.
        if (ReferenceEquals(box.Tag, row)) box.SetBinding(CheckBox.IsCheckedProperty,
            new Microsoft.UI.Xaml.Data.Binding { Source = row, Path = new PropertyPath(nameof(FilterSelectionRow.IsEnabled)),
                Mode = Microsoft.UI.Xaml.Data.BindingMode.OneWay });
    }
}
