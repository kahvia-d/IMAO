using IMao_WinUI.Models;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.System;
using Microsoft.UI.Text;
using Automation = Microsoft.UI.Xaml.Automation.AutomationProperties;

namespace IMao_WinUI.Views.Controls;

public sealed partial class FilterControl
{
    private EnemyFilter enemyFilter = new();
    private EnemyFilter? enemyDraft;
    private readonly List<ToggleButton> enemyButtons = [];
    private int enemyFocus;
    private string EnemyCaption => L("敌人筛选", "Enemy filters");
    internal bool EditingEnemy => enemyDraft != null;
    internal event Action? EnemyPanelChanged;
    private EnemyPadFeedback enemyFeedback;
    private bool ShowPadShortcuts => CompactMode || gamepadActive;
    private static Brush EnemyBrush(byte r, byte g, byte b) => new SolidColorBrush(Windows.UI.Color.FromArgb(255, r, g, b));

    internal void SetEnemyPadFeedback(EnemyPadFeedback feedback)
    {
        var last = enemyFeedback.Phase;
        enemyFeedback = feedback;
        if (last == EnemyPadPhase.Applied || feedback.Phase == EnemyPadPhase.Applied)
            UpdateEnemyTools((CategoryPicker.SelectedItem as CategoryChoice)?.Key);
        if (!EditingEnemy) return;
        if (last != feedback.Phase) RefreshEnemyBadges();
        ResetScale.ScaleX = feedback.Progress;
    }

    private void RefreshEnemyBadges()
    {
        bool pad = ShowPadShortcuts;
        var phase = enemyFeedback.Phase;
        bool holding = phase == EnemyPadPhase.HoldingReset;
        bool done = phase == EnemyPadPhase.ResetDone;
        string x = FormatGamepadButtons("X"), y = FormatGamepadButtons("Y");
        var resetTint = x == "□" ? EnemyBrush(255,151,205) : EnemyBrush(131,199,255);
        var success = EnemyBrush(103,223,188);
        ResetBadge.Visibility = ApplyBadge.Visibility = pad ? Visibility.Visible : Visibility.Collapsed;
        ResetGlyph.Text = done ? "✓" : x;
        ResetGlyph.FontSize = !done && x == "□" ? 20 : 15;
        ResetGlyph.Foreground = done ? success : resetTint;
        ApplyGlyph.Text = y;
        ApplyGlyph.FontSize = y == "△" ? 20 : 15;
        ApplyGlyph.Foreground = y == "△" ? EnemyBrush(100,226,205) : EnemyBrush(255,211,109);
        // Keep the adjacent Apply target still while the shorter confirmation is visible.
        bool narrow = selection.English && EnemyPanel.Width < 360;
        EnemyReset.MinWidth = !pad ? 68 : !selection.English ? 112 : narrow ? 124 : 146;
        ResetCaption.Text = done ? L("已重置","Reset") : !pad ? L("重置","Reset") :
            narrow ? "Hold reset" : L("长按重置","Hold to reset");
        ResetCaption.Foreground = done ? success : (Brush)Application.Current.Resources["IMaoTextBrush"];
        EnemyReset.BorderBrush = done ? success : holding ? resetTint : (Brush)Application.Current.Resources["IMaoBorderStrongBrush"];
        ResetFill.Background = resetTint;
        ResetTrack.Visibility = holding ? Visibility.Visible : Visibility.Collapsed;
        EnemyApply.Background = phase == EnemyPadPhase.PressingApply ? EnemyBrush(255,223,153) :
            (Brush)Application.Current.Resources["IMaoAccentBrush"];
        Automation.SetName(EnemyReset, pad ? L($"长按 {x} 重置", $"Hold {x} to reset") : ResetCaption.Text);
    }

    private void UpdateEnemyTools(string? key)
    {
        bool enabled = key == EnemyFilter.CategoryKey && selection.Catalog.EnemyOptions.Count != 0;
        if (!enabled && enemyDraft != null) CloseEnemyPanel(false, false);
        EnemyEntry.Visibility = enabled ? Visibility.Visible : Visibility.Collapsed;
        EnemyChips.Visibility = enabled && enemyFilter.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        if (!enabled) return;
        bool applied = enemyFeedback.Phase == EnemyPadPhase.Applied;
        EnemyEntryIcon.Glyph = applied ? "\uE73E" : "\uE71C";
        EnemyEntryIcon.Foreground = applied ? EnemyBrush(103,223,188) : (Brush)Application.Current.Resources["IMaoAccentBrush"];
        EnemyLabel.Text = applied ? L("已应用","Applied") :
            enemyFilter.Count == 0 ? EnemyCaption : $"{EnemyCaption} · {enemyFilter.Count}";
        Automation.SetName(EnemyEntry, EnemyLabel.Text);
    }

    private void RebuildEnemyChips()
    {
        EnemyChips.Children.Clear();
        foreach (var option in selection.Catalog.EnemyOptions.Where(enemyFilter.Contains))
        {
            var chip = new Button { Content = option.Label(selection.English) + "  ×",
                Padding = new Thickness(8, 3, 8, 3), CornerRadius = new CornerRadius(7),
                Foreground = (Brush)Application.Current.Resources["IMaoAccentBrush"] };
            Automation.SetName(chip, L("移除 ", "Remove ") + option.Label(selection.English));
            chip.Click += (_, _) => { enemyFilter.Toggle(option); RebuildEnemyChips(); RefreshResults(); };
            EnemyChips.Children.Add(chip);
        }
        if (enemyFilter.Count < 2) return;
        var clear = new Button { Content = L("清空条件", "Clear filters"), Padding = new Thickness(8, 3, 8, 3) };
        clear.Click += (_, _) => { enemyFilter.Clear(); RebuildEnemyChips(); RefreshResults(); };
        EnemyChips.Children.Add(clear);
    }

    private void BuildEnemyOptions()
    {
        EnemyTitle.Text = EnemyCaption;
        Automation.SetName(EnemyClose, L("取消筛选更改", "Cancel filter changes"));
        foreach (var group in selection.Catalog.EnemyOptions.GroupBy(o => o.Facet))
        {
            EnemySections.Children.Add(new TextBlock { Text = EnemyFilter.Heading(group.Key, selection.English),
                FontWeight = FontWeights.SemiBold, Foreground = (Brush)Application.Current.Resources["IMaoAccentBrush"] });
            var grid = new Grid { ColumnSpacing = 6, RowSpacing = 6 };
            EnemySections.Children.Add(grid);
            foreach (var option in group)
            {
                var content = new Grid { ColumnSpacing = 5 };
                content.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
                content.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
                if (option.Icon != null)
                    content.Children.Add(new Image { Width = 20, Height = 20, Source = new BitmapImage(new Uri(option.Icon)) });
                string label = option.Label(selection.English);
                var name = new TextBlock { Text = label, TextWrapping = TextWrapping.Wrap, FontSize = 13,
                    VerticalAlignment = VerticalAlignment.Center };
                Grid.SetColumn(name, 1);
                content.Children.Add(name);
                var button = new ToggleButton { Content = content, Tag = option, MinHeight = 36,
                    HorizontalAlignment = HorizontalAlignment.Stretch, HorizontalContentAlignment = HorizontalAlignment.Stretch,
                    Padding = new Thickness(6, 4, 6, 4), CornerRadius = new CornerRadius(7) };
                Automation.SetName(button, label);
                button.Click += (_, _) => ToggleEnemy(button);
                enemyButtons.Add(button);
                grid.Children.Add(button);
            }
        }
    }

    private void LayoutEnemyPanel()
    {
        double width = FilterRoot.ActualWidth, height = FilterRoot.ActualHeight;
        bool compact = CompactMode || width < 520 || height < 380;
        double panelWidth = Math.Min(width, compact ? width : selection.English ? 590 : 512);
        var anchor = EnemyEntry.TransformToVisual(FilterRoot).TransformPoint(default);
        double left = compact ? 0 : Math.Clamp(anchor.X + EnemyEntry.ActualWidth - panelWidth, 0, width - panelWidth);
        double top = compact ? 0 : Math.Clamp(anchor.Y + EnemyEntry.ActualHeight + 6, 0, height - 320);
        EnemyPanel.Margin = new Thickness(left, top, 0, 0);
        EnemyPanel.Width = panelWidth;
        EnemyPanel.Height = Math.Min(height - top, compact ? height : 650);
        int columns = panelWidth >= 450 ? 3 : panelWidth >= 268 ? 2 : 1;
        foreach (var grid in EnemySections.Children.OfType<Grid>())
        {
            if (grid.ColumnDefinitions.Count == columns) continue;
            grid.ColumnDefinitions.Clear();
            grid.RowDefinitions.Clear();
            for (int i = 0; i < columns; ++i)
                grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            for (int i = 0; i < grid.Children.Count; ++i)
            {
                if (i % columns == 0) grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
                Grid.SetColumn((FrameworkElement)grid.Children[i], i % columns);
                Grid.SetRow((FrameworkElement)grid.Children[i], i / columns);
            }
        }
        RefreshEnemyBadges();
        PreviewEnemyFilter();
    }

    private void OpenEnemyPanel()
    {
        if (EnemyEntry.Visibility != Visibility.Visible || enemyDraft != null) return;
        SetEnemyPadFeedback(default);
        if (enemyButtons.Count == 0) BuildEnemyOptions();
        enemyDraft = enemyFilter.Copy();
        gamepadInGrid = false;
        pendingPointFocus = null;
        ++focusRevision;
        EnemyOverlay.Visibility = Visibility.Visible;
        FilterToolbarScroll.IsHitTestVisible = ResultsHost.IsHitTestVisible = false;
        LayoutEnemyPanel();
        EnemyPanelChanged?.Invoke();
        EnemyScroll.ChangeView(null, 0, null, true);
        FocusEnemy(0);
    }

    private void PreviewEnemyFilter()
    {
        if (enemyDraft is null || CategoryPicker.SelectedItem is not CategoryChoice choice) return;
        foreach (var button in enemyButtons) button.IsChecked = enemyDraft.Contains((EnemyOption)button.Tag);
        int count = choice.Items.Count(i => enemyDraft.Matches(i) && i.Matches(SearchBox.Text)
            && (SelectedOnly.IsChecked != true || rows[i.Id].IsEnabled));
        ApplyCaption.Text = EnemyPanel.Width < (selection.English ? 380 : 340) && ShowPadShortcuts
            ? L($"应用 · {count}", $"Apply · {count}") : L($"应用 · {count} 类敌人", $"Apply · {count} types");
        Automation.SetName(EnemyApply, (ShowPadShortcuts ? FormatGamepadButtons("Y") + " " : "") + ApplyCaption.Text);
    }

    private void ToggleEnemy(ToggleButton button)
    {
        enemyDraft?.Toggle((EnemyOption)button.Tag);
        PreviewEnemyFilter();
    }

    private void CloseEnemyPanel(bool apply, bool focus = true)
    {
        if (enemyDraft == null) return;
        if (apply) enemyFilter = enemyDraft;
        enemyDraft = null;
        enemyFeedback = default;
        ResetScale.ScaleX = 0;
        EnemyPanelChanged?.Invoke();
        EnemyOverlay.Visibility = Visibility.Collapsed;
        FilterToolbarScroll.IsHitTestVisible = ResultsHost.IsHitTestVisible = true;
        if (apply) { RebuildEnemyChips(); RefreshResults(); }
        if (!focus) return;
        focusedTool = EnemyEntry;
        toolIndex = Math.Max(0, Tools().IndexOf(EnemyEntry));
        EnemyEntry.Focus(FocusState.Keyboard);
    }

    private void FocusEnemy(int index)
    {
        enemyFocus = Math.Clamp(index, 0, enemyButtons.Count + 1);
        Control button = enemyFocus < enemyButtons.Count ? enemyButtons[enemyFocus]
            : enemyFocus == enemyButtons.Count ? EnemyReset : EnemyApply;
        button.Focus(FocusState.Keyboard);
        button.StartBringIntoView(new() { AnimationDesired = false });
    }

    private bool HandleEnemyGamepad(GamepadAction action)
    {
        int count = enemyButtons.Count;
        switch (action)
        {
            case GamepadAction.ResetEnemyFilters: ResetEnemy(); break;
            case GamepadAction.ApplyEnemyFilters: CloseEnemyPanel(true); break;
            case GamepadAction.Back: CloseEnemyPanel(false); break;
            case GamepadAction.Accept:
                if (enemyFocus == count + 1) CloseEnemyPanel(true);
                else if (enemyFocus == count) ResetEnemy();
                else ToggleEnemy(enemyButtons[enemyFocus]);
                break;
            case GamepadAction.Left: FocusEnemy(enemyFocus - 1); break;
            case GamepadAction.Right: FocusEnemy(enemyFocus + 1); break;
            case GamepadAction.Up:
            case GamepadAction.Down:
                // Rows restart at each section. Follow actual layout even with wrapped translations.
                if (enemyFocus >= count)
                {
                    if (action == GamepadAction.Up) FocusEnemy(count - 1);
                    else FocusEnemy(count + 1);
                    break;
                }
                var current = enemyButtons[enemyFocus].TransformToVisual(EnemySections).TransformPoint(default);
                int direction = action == GamepadAction.Up ? -1 : 1;
                var next = enemyButtons.Select((button, i) => (i, p: button.TransformToVisual(EnemySections).TransformPoint(default)))
                    .Where(b => (b.p.Y - current.Y) * direction > 2)
                    .OrderBy(b => Math.Abs(b.p.Y - current.Y)).ThenBy(b => Math.Abs(b.p.X - current.X)).FirstOrDefault();
                if (next != default) FocusEnemy(next.i);
                else if (direction > 0) FocusEnemy(count + 1);
                else FocusEnemy(0);
                break;
            default: return false;
        }
        return true;
    }

    private void ResetEnemy() { enemyDraft?.Clear(); PreviewEnemyFilter(); }
    private void EnemyEntry_Click(object sender, RoutedEventArgs e) => OpenEnemyPanel();
    private void EnemyReset_Click(object sender, RoutedEventArgs e) => ResetEnemy();
    private void EnemyApply_Click(object sender, RoutedEventArgs e) => CloseEnemyPanel(true);
    private void EnemyClose_Click(object sender, RoutedEventArgs e) => CloseEnemyPanel(false);
    private void EnemyDismiss_PointerPressed(object sender, PointerRoutedEventArgs e)
    {
        e.Handled = true;
        CloseEnemyPanel(false);
    }
    private void EnemyOverlay_KeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (e.Key == VirtualKey.Escape) { e.Handled = true; CloseEnemyPanel(false); }
    }
}
