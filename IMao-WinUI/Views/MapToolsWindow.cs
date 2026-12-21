using IMao_WinUI.Core.Helpers;
using CommunityToolkit.WinUI.Controls;
using IMao_WinUI.Models;
using IMao_WinUI.Services;
using IMao_WinUI.Views.Controls;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using System.IO;
using Windows.Storage.Streams;
using System.Runtime.InteropServices;
using Windows.Graphics;
using Windows.System;
using Windows.UI.ViewManagement;

namespace IMao_WinUI.Views;

// One visible focus owner for both tools. The game overlay owns only the canvas.
internal sealed class MapToolsWindow : Window, IMapToolsSurface
{
    Task<GamepadWindowActivationResult> IMapToolsSurface.ActivateAsync(nint game, CancellationToken token) =>
        GamepadWindowActivation.TryActivateAsync(this, game, token);
    bool IMapToolsSurface.HandFarmDialogOpen => HandFarmDialogOpen;
    void IMapToolsSurface.HandleHandFarmGamepad(GamepadAction action) => HandleHandFarmGamepad(action);
    async Task<bool?> IMapToolsSurface.ChooseFarmAsync() => (await ShowHandFarmDialogAsync()) switch
    {
        ContentDialogResult.Primary => true,
        ContentDialogResult.Secondary => false,
        _ => null
    };
    async Task<bool> IMapToolsSurface.ConfirmDailyAsync(AutomaticRoute route) =>
        await ShowResetDailyDialogAsync(route) == ContentDialogResult.Primary;

    private readonly Grid root = new() { Padding = new Thickness(18), RowSpacing = 10 };
    private readonly Button gapFillButton;
    private readonly Grid body = new();
    private readonly ContentControl bodyHost = new() { HorizontalContentAlignment = HorizontalAlignment.Stretch, VerticalContentAlignment = VerticalAlignment.Stretch };
    private readonly TextBlock title = new() { FontSize = 22, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold };
    private readonly TextBlock notice = new() { FontSize = 14, TextWrapping = TextWrapping.Wrap, MaxLines = 3 };
    private readonly TextBlock summary = new() { FontSize = 18, TextWrapping = TextWrapping.Wrap };
    private readonly TextBlock routeStatus = new() { FontSize = 15, TextWrapping = TextWrapping.Wrap };
    private readonly WrapPanel routeButtons = new() { HorizontalSpacing = 8, VerticalSpacing = 8 };
    private readonly WrapPanel home = new() { HorizontalSpacing = 12, VerticalSpacing = 12 };
    private readonly StackPanel route = new() { Spacing = 12 };
    private readonly StackPanel routes = new() { Spacing = 10 };
    private readonly TextBlock routesCurrent = new() { FontSize = 18, TextWrapping = TextWrapping.Wrap };
    private readonly TextBlock routesCurrentKinds = new() { FontSize = 14, TextWrapping = TextWrapping.Wrap };
    private readonly StackPanel routesCurrentKindsIcons = new() { Orientation = Orientation.Horizontal, Spacing = 10 };
    private readonly WrapPanel routesHeader = new() { HorizontalSpacing = 8, VerticalSpacing = 8 };
    private readonly CheckBox routesAutoRotate = new() { Content=UiText.Get("自动轮换（完成后导航下一条路线）"), Tag="autoRotate" };
    private readonly WrapPanel routesCollections = new() { HorizontalSpacing = 8, VerticalSpacing = 8 };
    private readonly TextBlock routesEmpty = new() { FontSize = 15, TextWrapping = TextWrapping.Wrap };
    private readonly TextBlock routesFilter = new() { FontSize = 14, TextWrapping = TextWrapping.Wrap };
    private readonly TextBox routesName = new() { PlaceholderText = UiText.Get("手绘路线名称"), MaxWidth = 360, HorizontalAlignment = HorizontalAlignment.Left };
    private readonly TextBlock routesHand = new() { FontSize = 14, TextWrapping = TextWrapping.Wrap };
    private readonly WrapPanel routesHandButtons = new() { HorizontalSpacing = 8, VerticalSpacing = 8 };
    private readonly List<(Button Row, SavedAutomaticRoute Route)> savedRows = [];
    private IReadOnlyList<Button> SavedRowButtons => savedRows.Select(entry => entry.Row).ToArray();
    private readonly ScrollViewer homeScroll = new() { HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
    private readonly ScrollViewer routeScroll = new() { HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
    private readonly ScrollViewer routesScroll = new() { HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
    private readonly FilterControl filter;
    private readonly FilterSelectionService filters;
    private readonly CoreHostService core;
    private readonly Func<string, Task> command;
    private readonly Func<string, string> formatButtons;
    private readonly GamepadNavigationList navigation = new();
    private readonly Button back, close;
    private readonly GamepadWindowChrome chrome;
    private RoutePlanningState state = new();
    private string buttonSignature = "";
    private bool closed, failedReturn, busy;
    private long animationGeneration;
    private RectInt32 finalBounds;
    private readonly OverlayScaleHost scaleHost;
    private double effectiveScale = 1;
    private nint game;
    public string Page { get; private set; } = "home";
    public string CanvasTool { get; private set; } = "pan";
    public bool IsAnimating { get; private set; }
    public bool IsClosed => closed;
    public bool CanInteract => !closed && !busy && !IsAnimating;
    public bool EditingEnemy => Page == "filter" && !failedReturn && filter.EditingEnemy;
    public long SelectionVersion { get; private set; }
    public void SetEnemyPadFeedback(EnemyPadFeedback feedback) => filter.SetEnemyPadFeedback(feedback);
    public nint Handle { get; }
    public event Action? GeometryChanged;
    /// <summary>诊断出口：记录方向选择实际看到的几何候选（由控制器写进 gamepad 日志）。</summary>
    internal Action<string>? DirectionDiagnostic { get; set; }

    public MapToolsWindow(FilterSelectionService filters, CoreHostService core, Func<string, Task> command,
        string initialPage = "home", Func<string, string>? formatButtons = null)
    {
        this.filters = filters;
        this.core = core;
        this.command = command;
        this.formatButtons = formatButtons ?? (text => text);
        routesAutoRotate.Click += async (_,_)=>await command("autoRotate");
        Title = UiText.Get("地图工具 · IMao");
        Handle = WinRT.Interop.WindowNative.GetWindowHandle(this);
        chrome = new GamepadWindowChrome(this);
        // This utility is not a taskbar/main-window entry and has no main-window owner.
        var exStyle = GetWindowLongPtr(Handle, -20).ToInt64();
        SetWindowLongPtr(Handle, -20, (nint)((exStyle | 0x80) & ~0x40000));
        GamepadWindowChrome.ApplyTheme(root);
        root.RowDefinitions.Add(new() { Height = GridLength.Auto });
        root.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        root.RowDefinitions.Add(new() { Height = GridLength.Auto });
        var header = new Grid { ColumnSpacing = 10 };
        header.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        header.ColumnDefinitions.Add(new() { Width = new GridLength(1, GridUnitType.Star) });
        header.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        back = MakeButton("‹", "back", UiText.Get("返回上一级"));
        back.Width = 42;
        close = MakeButton("×", "close", UiText.Get("收起并返回游戏"));
        close.Width = 42;
        Grid.SetColumn(title, 1); Grid.SetColumn(close, 2);
        title.VerticalAlignment = VerticalAlignment.Center;
        header.Children.Add(back); header.Children.Add(title); header.Children.Add(close);
        root.Children.Add(header);
        bodyHost.Content = body;
        Grid.SetRow(bodyHost, 1); root.Children.Add(bodyHost);
        Grid.SetRow(notice, 2); root.Children.Add(notice);
        notice.Foreground = GamepadWindowChrome.Brush("IMaoMutedBrush", 0xA4B8C8);
        filter = new FilterControl(filters) { CompactMode = true, FormatGamepadButtons = this.formatButtons };
        filter.EnemyPanelChanged += () =>
        {
            ++SelectionVersion;
            if (Page != "filter" || failedReturn || closed) return;
            notice.Text = this.formatButtons(EditingEnemy
                ? filters.L("方向键移动 · A 选择 · B 取消", "Move · A select · B cancel")
                : GameToolPages.Hint(Page));
        };
        gapFillButton = MakeButton(UiText.Get("查漏补缺：关"), "gapFill");
        gapFillButton.MinHeight = 32; gapFillButton.FontSize = 14; gapFillButton.Padding = new Thickness(10, 4, 10, 4);
        filter.AdditionalFilterButton = gapFillButton;
        filter.InvokeAdditionalFilterButton = async () => { if (CanInteract) await command("gapFill"); };
        route.Children.Add(summary); route.Children.Add(routeStatus); route.Children.Add(routeButtons);
        homeScroll.Content = home; routeScroll.Content = route; routesScroll.Content = routes;
        var routeCard = MakeButton(UiText.Get("路径自动规划"), "page:route");
        var filterCard = MakeButton(UiText.Get("点位筛选"), "page:filter");
        foreach (var card in new[] { routeCard, filterCard })
        {
            card.Width = 254; card.Height = 82; card.FontSize = 21;
            card.Background = GamepadWindowChrome.Brush("IMaoSurfaceBrush", 0x19222E);
            home.Children.Add(card);
        }
        root.KeyDown += async (_, e) =>
        {
            if (e.Key == VirtualKey.Escape && !e.Handled)
            { e.Handled = true; if (CanInteract && !TryBackWithinControl()) await command("back"); }
        };
        root.PreviewKeyDown += (_, e) => { if ((int)e.Key is >= 195 and <= 218) e.Handled = true; };
        scaleHost = new OverlayScaleHost(root, 300, 200);
        Content = new Border { CornerRadius = new CornerRadius(20), BorderThickness = new Thickness(1),
            BorderBrush = GamepadWindowChrome.Brush("IMaoBorderBrush", 0x304052), Child = scaleHost };
        AppWindow.Changed += (_, args) =>
        {
            if (!closed && (args.DidPositionChange || args.DidSizeChange)) GeometryChanged?.Invoke();
        };
        Closed += (_, _) => { closed = true; ++animationGeneration; chrome.Dispose(); };
        ShowPage(initialPage);
    }

    private Button MakeButton(string label, string key, string? accessible = null, bool enabled = true)
    {
        var button = new Button { Content = label, Tag = key, MinHeight = 40, FontSize = 18, IsEnabled = enabled,
            Padding = new Thickness(14, 6, 14, 6), CornerRadius = new CornerRadius(9) };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(button, accessible ?? label);
        button.Click += async (_, _) => { if (CanInteract || failedReturn) await command(key); };
        return button;
    }

    internal async Task<ContentDialogResult> ShowResetDailyDialogAsync(AutomaticRoute current)
    {
        var dialog=new ContentDialog { XamlRoot=root.XamlRoot,Title=UiText.Get("重置点位完成状态？"),
            Content=new TextBlock { Text=GameToolPages.ResetDescription(current),
                FontSize=14,TextWrapping=TextWrapping.Wrap,MaxWidth=440 },
            PrimaryButtonText=UiText.Get("重置"),CloseButtonText=UiText.Get("取消"),DefaultButton=ContentDialogButton.Close };
        handFarmDialog=dialog;handFarmChoice=1;
        Grid.SetRowSpan(dialog, 3); root.Children.Add(dialog);
        try{return await dialog.ShowAsync(ContentDialogPlacement.InPlace);}
        finally{root.Children.Remove(dialog);if(ReferenceEquals(handFarmDialog,dialog))handFarmDialog=null;}
    }

    internal ContentDialog CreateHandFarmDialog() => new()
    {
        XamlRoot = root.XamlRoot,
        Title = UiText.Get("为此路线开启刷怪采集模式？"),
        Content = new TextBlock
        {
            Text = GameToolPages.FarmDescription,
            FontSize = 14, TextWrapping = TextWrapping.Wrap, MaxWidth = 420
        },
        PrimaryButtonText = UiText.Get("开启并绘制"), SecondaryButtonText = UiText.Get("不开启并绘制"),
        CloseButtonText = UiText.Get("取消"), DefaultButton = ContentDialogButton.Primary
    };

    private ContentDialog? handFarmDialog;
    private int handFarmChoice;
    internal bool HandFarmDialogOpen => handFarmDialog is not null;

    internal async Task<ContentDialogResult> ShowHandFarmDialogAsync()
    {
        var dialog=CreateHandFarmDialog();handFarmDialog=dialog;handFarmChoice=0;
        Grid.SetRowSpan(dialog, 3); root.Children.Add(dialog);
        try { return await dialog.ShowAsync(ContentDialogPlacement.InPlace); }
        finally { root.Children.Remove(dialog); if(ReferenceEquals(handFarmDialog,dialog))handFarmDialog=null; }
    }

    internal void HandleHandFarmGamepad(GamepadAction action)
    {
        if(handFarmDialog is not { } dialog)return;
        if(action==GamepadAction.Back){dialog.Hide();return;}
        var labels=new[]{dialog.PrimaryButtonText,dialog.SecondaryButtonText,dialog.CloseButtonText}.Where(text=>!string.IsNullOrEmpty(text)).ToArray();
        var buttons=DialogButtons(dialog).Where(b=>b.Content is string text&&labels.Contains(text)).ToArray();
        if(buttons.Length!=labels.Length)return; // The template is not loaded yet; wait for the next press.
        if(action is GamepadAction.Left or GamepadAction.Up)handFarmChoice=Math.Max(0,handFarmChoice-1);
        if(action is GamepadAction.Right or GamepadAction.Down)handFarmChoice=Math.Min(labels.Length-1,handFarmChoice+1);
        var focused=FocusManager.GetFocusedElement(root.XamlRoot);
        if(action==GamepadAction.Accept&&focused is Button focus&&buttons.Contains(focus))
            handFarmChoice=Array.IndexOf(labels,(string)focus.Content);
        var selected=buttons.Single(b=>Equals(b.Content,labels[handFarmChoice]));
        selected.Focus(FocusState.Keyboard);
        if(action==GamepadAction.Accept&&new Microsoft.UI.Xaml.Automation.Peers.ButtonAutomationPeer(selected)
            .GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Invoke) is Microsoft.UI.Xaml.Automation.Provider.IInvokeProvider invoke)
            invoke.Invoke();
    }

    private static IEnumerable<Button> DialogButtons(DependencyObject parent)
    {
        for(int i=0;i<VisualTreeHelper.GetChildrenCount(parent);++i) {
            var child=VisualTreeHelper.GetChild(parent,i);
            if(child is Button button)yield return button;
            foreach(var nested in DialogButtons(child))yield return nested;
        }
    }

    public void Prepare(nint gameWindow)
    {
        game = gameWindow;
        LayoutForGame();
        // Begin at the launcher's anchor. Registration and activation precede expansion.
        ApplyBounds(LauncherBounds());
        ShowWindow(Handle, 4);
    }

    public void ShowPage(string page)
    {
        Page = page is "route" or "filter" or "routes" ? page : "home";
        CanvasTool = "pan"; buttonSignature = ""; navigation.Reset();
        body.Children.Clear();
        title.Text = GameToolPages.Title(Page);
        notice.Text = GameToolPages.Hint(Page);
        notice.Text = formatButtons(notice.Text);
        if (Page == "filter") body.Children.Add(filter);
        else body.Children.Add(Page switch { "home" => homeScroll, "routes" => routesScroll, _ => routeScroll });
        RenderRoute(state);
        if (Page == "routes") RenderRoutes(state);
        LayoutForGame();
        DispatcherQueue.TryEnqueue(FocusCurrent);
    }

    public void SetCanvas(string tool)
    {
        CanvasTool = tool;
        routeButtons.Visibility = tool == "pan" ? Visibility.Visible : Visibility.Collapsed;
        if (tool != "pan") (summary.Text, routeStatus.Text) = GameToolPages.Description(state,tool);
        if (tool == "pan") RenderRoute(state);
        routeStatus.Text = formatButtons(routeStatus.Text);
        LayoutForGame();
    }

    public void SetBusy(bool value)
    {
        busy = value;
        bodyHost.IsEnabled = !value && !IsAnimating && !failedReturn;
    }

    public void SetNotice(string message) => notice.Text = message;

    public void SetReturnFailed(string message)
    {
        failedReturn = true; busy = false;
        bodyHost.IsEnabled = false; notice.Text = message;
        back.Content = "↩";
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(back, UiText.Get("重试返回游戏"));
        back.Focus(FocusState.Programmatic);
    }

    public void RenderRoute(RoutePlanningState next)
    {
        state = next;
        filter.Attribution = next.GapFillModeEnabled
            ? UiText.Get("查漏补缺点位取自B站up主：又肝又氪ya，欢迎大家关注催更。") : "";
        gapFillButton.Content = next.GapFillModeEnabled ? UiText.Get("查漏补缺：开") : UiText.Get("查漏补缺：关");
        gapFillButton.Background = GamepadWindowChrome.Brush(next.GapFillModeEnabled ? "IMaoAccentBrush" : "IMaoSurfaceBrush", next.GapFillModeEnabled ? 0x63D8E8u : 0x19222Eu);
        gapFillButton.Foreground = GamepadWindowChrome.Brush(next.GapFillModeEnabled ? "IMaoCanvasBrush" : "IMaoTextBrush", next.GapFillModeEnabled ? 0x10151Du : 0xE7F0F7u);
        ToolTipService.SetToolTip(gapFillButton, GameToolPages.GapFillDescription);
        filter.AdditionalStatus = !next.GapFillModeEnabled ? "" : !next.GapFillCatalogAvailable
            ? UiText.Get("查漏补缺名录不可用，已隐藏普通点位；可关闭此模式恢复显示。")
            : next.GapFillVisibleCount == 0 ? UiText.Get("当前筛选下没有已收录的查漏补缺点位") : "";
        if (Page != "route" || CanvasTool != "pan") return;
        (summary.Text, routeStatus.Text) = GameToolPages.Description(next,"pan");
        var entries = GameToolPages.Route(next);
        string signature = string.Join('|', entries.Select(e => e.Key));
        if (signature != buttonSignature)
        {
            buttonSignature = signature;
            routeButtons.Children.Clear();
            foreach (var entry in entries) routeButtons.Children.Add(MakeButton(entry.Label, entry.Key));
        }
        for (int i = 0; i < entries.Count; i++)
        {
            var button = (Button)routeButtons.Children[i]; var entry = entries[i];
            button.Content = entry.Label; button.IsEnabled = entry.Enabled;
            button.Background = GamepadWindowChrome.Brush(entry.Active ? "IMaoAccentBrush" : "IMaoSurfaceBrush", entry.Active ? 0x63D8E8u : 0x19222Eu);
            button.Foreground = GamepadWindowChrome.Brush(entry.Active ? "IMaoCanvasBrush" : "IMaoTextBrush", entry.Active ? 0x10151Du : 0xE7F0F7u);
        }
        if (!failedReturn) notice.Text = next.Computing ? UiText.Get("正在计算路线，请稍候…") :
            !string.IsNullOrWhiteSpace(next.Message) ? next.Message : UiText.Get("左摇杆选择 · A 确认 · B 返回上一级");
        RebuildNavigation();
        notice.Text = formatButtons(notice.Text);
    }

    /// <summary>
    /// The route list: the current route at the top (with the actions that make sense for it) and
    /// every saved route below, each row showing what the route is made of.
    /// </summary>
    public void RenderRoutes(RoutePlanningState next, bool routeFilterActive = false,
        string filteredRouteName = "", int filteredKindCount = 0)
    {
        state = next;
        if (Page != "routes" || CanvasTool != "pan") return;
        routesHeader.Children.Clear();
        routesCurrentKindsIcons.Children.Clear();
        routes.Children.Clear();
        savedRows.Clear();

        var current = next.CurrentRoute;
        routesCurrent.Text = GameToolPages.Current(next);
        if (current is not null)
        {
            // A route that is already saved carries type descriptors resolved by the core, so the
            // row for the current route is the same row the list shows. A preview has never been
            // written to disk and a drawing is not finished, so both fall back to the bare
            // identifiers they hold.
            var kinds = next.SavedRoutes.FirstOrDefault(saved => saved.Id == current.Id)?.Kinds ?? [];
            routesCurrentKinds.Text = current.Stops.Length == 0 ? "" :
                UiText.Format($"{current.Stops.Length} 个点 · {DescribeKinds(kinds)}");
            foreach (var kind in kinds) AddKindBadge(routesCurrentKindsIcons, kind);
        }
        foreach (var button in GameToolPages.RouteHeader(next))
            routesHeader.Children.Add(MakeButton(button.Label, button.Key, button.Detail.Length==0 ? null : button.Detail, button.Enabled));

        routes.Children.Add(routesCurrent);
        if (routeFilterActive)
        {
            routesFilter.Text = UiText.Format($"导航中只显示“{(filteredRouteName.Length > 0 ? filteredRouteName : UiText.Get("这条路线"))}”用到的 ") +
                UiText.Format($"{filteredKindCount} 种点位；退出导航后会自动恢复到你自己原来的筛选。") +
                UiText.Get("自由点没有图标，会一直显示成带编号的小圈。");
            routes.Children.Add(routesFilter);
        }
        if (current is not null)
        {
            routes.Children.Add(routesCurrentKinds);
            routes.Children.Add(routesCurrentKindsIcons);
            routes.Children.Add(routesHeader);
        }
        else routes.Children.Add(routesHeader);

        var separator = new TextBlock { Text = UiText.Get("已保存的路线"), FontSize = 16, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold };
        routes.Children.Add(separator);
        if (next.SavedRoutes.Length == 0)
        {
            routesEmpty.Text = UiText.Get("还没有保存的路线。生成预览后可以「保存这条路线」，或在大地图上手绘一条。");
            routes.Children.Add(routesEmpty);
        }
        // Which collection the player is in is the thing that decides where the next save lands, so it
        // sits above the list rather than behind a filter button, and the list itself shows that
        // collection: a row from somewhere else would make "保存到当前合集" mean nothing.
        routes.Children.Add(new TextBlock { Text = UiText.Get("合集"), FontSize = 16, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold });
        routesCollections.Children.Clear();
        foreach (var collection in next.Collections)
        {
            var chip = MakeButton(collection.Name + (collection.RouteCount > 0 ? $"（{collection.RouteCount}）" : ""),
                "collection:" + collection.Id, UiText.Format($"{collection.Name}，{collection.RouteCount} 条路线") +
                (collection.Current ? UiText.Get("，当前合集") : formatButtons(UiText.Get("，按 A 进入"))));
            chip.Background = GamepadWindowChrome.Brush(collection.Current ? "IMaoAccentBrush" : "IMaoSurfaceBrush",
                collection.Current ? 0x63D8E8u : 0x19222Eu);
            chip.Foreground = GamepadWindowChrome.Brush(collection.Current ? "IMaoCanvasBrush" : "IMaoTextBrush",
                collection.Current ? 0x10151Du : 0xE7F0F7u);
            routesCollections.Children.Add(chip);
        }
        routes.Children.Add(routesCollections);
        routesAutoRotate.IsChecked=next.Collections.FirstOrDefault(c=>c.Id==next.CurrentCollection)?.AutoRotate??false;
        routes.Children.Add(routesAutoRotate);
        var mine = next.SavedRoutes.Where(saved => saved.Collection == next.CurrentCollection).ToArray();
        var elsewhere = next.SavedRoutes.Length - mine.Length;
        separator.Text = UiText.Format($"「{CurrentCollectionName(next)}」里的路线（{mine.Length} 条）") +
            (elsewhere > 0 ? UiText.Format($" · 其它合集还有 {elsewhere} 条") : "");
        if (next.SavedRoutes.Length > 0 && mine.Length == 0)
        {
            routesEmpty.Text = UiText.Get("这个合集里还没有路线。在别的合集里点一条可以开始指引它，或者把「保存这条路线」用在当前预览上。");
            routes.Children.Add(routesEmpty);
        }
        foreach (var saved in mine)
        {
            var row = BuildSavedRow(saved, current?.Id == saved.Id);
            savedRows.Add((row, saved));
            routes.Children.Add(row);
        }

        // Drawing by hand starts here and continues on the big map: click a spot, or press the key,
        // to record a point.
        routes.Children.Add(new TextBlock { Text = UiText.Get("手绘路线"), FontSize = 16, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold });
        routesHand.Text = GameToolPages.Drawing(next,HotkeyLabel);
        routesName.IsReadOnly=next.HandEditingRouteId.Length>0;
        if(routesName.IsReadOnly)routesName.Text=next.HandEditingRouteName;
        routes.Children.Add(routesHand);
        routes.Children.Add(routesName);
        routesHandButtons.Children.Clear();
        if (next.HandDrawnActive)
        {
            routesHandButtons.Children.Add(MakeButton(UiText.Get("撤销最近编辑"), "handUndo", null, next.HandCanUndo));
            routesHandButtons.Children.Add(MakeButton(UiText.Get("结束手绘"), "handFinish"));
        }
        else if (next.HandDrawnPending)
        {
            routesHandButtons.Children.Add(MakeButton(UiText.Get("继续绘制"), "handStart"));
            // The button says where the drawing will land: "保存到当前合集" is only true if the player
            // can see which collection that is at the moment they press it.
            routesHandButtons.Children.Add(MakeButton(next.HandEditingRouteId.Length>0?UiText.Get("保存修改"):UiText.Format($"保存到「{CurrentCollectionName(next)}」"), "handCommit", null, next.HandCanCommit));
            routesHandButtons.Children.Add(MakeButton(next.HandEditingRouteId.Length>0?UiText.Get("放弃修改"):UiText.Get("放弃这次手绘"), "handDiscard"));
        }
        else
        {
            routesHandButtons.Children.Add(MakeButton(UiText.Get("绘制收集物路线"), "handStart:collectible"));
            routesHandButtons.Children.Add(MakeButton(UiText.Get("绘制非收集物路线"), "handStart:daily"));
        }
        routes.Children.Add(routesHandButtons);
        RebuildNavigation();
    }

    /// <summary>The key the player presses to record a point, as the settings show it.</summary>
    private string HotkeyLabel => RuntimeConfiguration.HotkeyName(core.Configuration.ManualRouteKey);

    /// <summary>The current collection's name, as the buttons that save into it should say it.</summary>
    private static string CurrentCollectionName(RoutePlanningState state) =>
        state.Collections.FirstOrDefault(collection => collection.Current)?.Name ?? UiText.Get("默认合集");

    /// <summary>The hand-drawn route's name as typed in the list page.</summary>
    public string HandRouteName => routesName.Text ?? "";

    private Button BuildSavedRow(SavedAutomaticRoute saved, bool current)
    {
        var stack = new StackPanel { Spacing = 4 };
        stack.Children.Add(new TextBlock
        {
            Text = (current ? "● " : "") + (string.IsNullOrWhiteSpace(saved.Name) ? saved.Id : saved.Name),
            FontSize = 17, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, TextWrapping = TextWrapping.Wrap
        });
        stack.Children.Add(new TextBlock { Text = saved.DetailLabel, FontSize = 13, TextWrapping = TextWrapping.Wrap });
        var badges = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10 };
        foreach (var kind in saved.Kinds) AddKindBadge(badges, kind);
        if (saved.Kinds.Length == 0)
            badges.Children.Add(new TextBlock { Text = saved.HandDrawn ? UiText.Get("自由点 · ") + (saved.RouteCategory=="collectible"?UiText.Get("收集物"):UiText.Get("每日刷新")) : UiText.Get("无点位类型"), FontSize = 13 });
        stack.Children.Add(badges);
        var row = new Button
        {
            Content = stack, Tag = "switch:" + saved.Id, HorizontalAlignment = HorizontalAlignment.Stretch,
            HorizontalContentAlignment = HorizontalAlignment.Left, MinHeight = 40, Padding = new Thickness(14, 8, 14, 8),
            CornerRadius = new CornerRadius(9), IsEnabled = !saved.Corrupt
        };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(row, saved.Label + " " + saved.DetailLabel);
        row.Click += async (_, _) => { if (CanInteract || failedReturn) await command("switch:" + saved.Id); };
        return row;
    }

    /// <summary>
    /// A point type as the route list shows it: the icon the map filter uses for the same
    /// identifier, plus its display name. A type with no icon (or an identifier the catalogue does
    /// not know) still shows its name, so a row never looks empty.
    /// </summary>
    private void AddKindBadge(Panel host, RouteKindSummary kind)
    {
        var badge = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 5, VerticalAlignment = VerticalAlignment.Center };
        if (kind.HasIcon)
        {
            var icon = LoadIcon(kind.IconPath!);
            if (icon is not null) badge.Children.Add(new Image { Source = icon, Width = 22, Height = 22, Stretch = Stretch.Uniform });
            else KindDiagnostic?.Invoke($"icon-load-failed nameId={kind.NameId} path={kind.IconPath}");
        }
        else if (kind.NameId.Length > 0) KindDiagnostic?.Invoke($"no-icon nameId={kind.NameId} name={kind.Name}");
        badge.Children.Add(new TextBlock { Text = kind.Label, FontSize = 14, VerticalAlignment = VerticalAlignment.Center });
        host.Children.Add(badge);
    }

    /// <summary>
    /// Reads an icon file into an image. The bytes are read here rather than handing the image a
    /// file URI: the shell runs without a package identity, where the image loader has no
    /// filesystem access to grant, and a failed load is silent — the badge would just show text.
    /// </summary>
    private static BitmapImage? LoadIcon(string path)
    {
        if (iconCache.TryGetValue(path, out var cached)) return cached;
        BitmapImage? image = null;
        try
        {
            using var stream = File.OpenRead(path);
            image = new BitmapImage();
            image.SetSource(stream.AsRandomAccessStream());
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or ArgumentException or NotSupportedException)
        {
            image = null;
        }
        iconCache[path] = image;
        return image;
    }

    private static readonly Dictionary<string, BitmapImage?> iconCache = new(StringComparer.OrdinalIgnoreCase);
    /// <summary>Where a badge reports why it showed text instead of an icon.</summary>
    internal Action<string>? KindDiagnostic { get; set; }

    /// <summary>Resolves point-type identifiers to the names and icons the filter uses.</summary>
    private static string DescribeKinds(IReadOnlyList<RouteKindSummary> kinds) =>
        kinds.Count == 0 ? UiText.Get("没有可筛选的点位类型") : string.Join("、", kinds.Select(kind => kind.Label));

    public bool TryBackWithinControl() => Page == "filter" && filter.HandleGamepad(GamepadAction.Back);
    public async Task HandleGamepadAsync(GamepadAction action)
    {
        if (!CanInteract) return;
        if (action == GamepadAction.Back)
        { if (!TryBackWithinControl()) await command("back"); return; }
        if (failedReturn)
        { if (action == GamepadAction.Accept) await command("close"); return; }
        if (Page == "filter") { filter.HandleGamepad(action); return; }
        RebuildNavigation();
        if (navigation.Count == 0) return;
        if (action == GamepadAction.Accept) { await command(navigation.CurrentKey); return; }
        int delta = action is GamepadAction.Left or GamepadAction.Up ? -1 : action is GamepadAction.Right or GamepadAction.Down ? 1 : 0;
        if (delta != 0)
        {
            // Navigate by visual row where possible; retain deterministic fallback before layout.
            // 选择规则本身放在 GamepadDirectionSelection 里（纯函数，有单测），这里只负责测量几何。
            var current = (Control)navigation.CurrentControl!;
            var origin = current.TransformToVisual(root).TransformPoint(new(0, 0));
            double cx = origin.X + current.ActualWidth / 2, cy = origin.Y + current.ActualHeight / 2;
            var offsets = new List<(double X, double Y)>();
            for (int i = 0; i < navigation.Count; i++)
            {
                var button = (Control)navigation[i].Control;
                var point = button.TransformToVisual(root).TransformPoint(new(0, 0));
                offsets.Add((point.X + button.ActualWidth / 2 - cx, point.Y + button.ActualHeight / 2 - cy));
            }
            var fromKey = navigation.CurrentKey;
            var chosen = GamepadDirectionSelection.Select(offsets, action, navigation.Index);
            navigation.Select(chosen >= 0 ? chosen : navigation.Index + delta);
            // 诊断：把"这一页到底有没有那个方向的相邻按钮"写进日志，避免只能靠猜。
            // 必须带上 label：两个按钮可以共用同一个指令键（都是 new），只记键会把"移过去了"
            // 和"没动"写成同一行，正是这次误判的由来。
            DirectionDiagnostic?.Invoke(
                $"page={Page} action={action} index={navigation.Index} label='{Label(navigation.CurrentControl)}' " +
                $"from='{fromKey}' to='{navigation.CurrentKey}' " +
                $"geometricNeighbour={chosen >= 0} usedIndexFallback={chosen < 0} " +
                $"offsets=[{string.Join(" ", offsets.Select(offset => "(" + (int)Math.Round(offset.X) + "," + (int)Math.Round(offset.Y) + ")"))}]");
            FocusCurrent();
        }
    }

    private static string Label(object? control) => control is ContentControl button ? button.Content?.ToString() ?? "" : "";

    private void RebuildNavigation()
    {
        var entries = new List<GamepadNavigationList.Entry>();
        // The route list is vertical, so only the container's own buttons take part in the
        // navigation ring; the rows are reached with up/down, which is what the scroll viewer
        // already does when a row button holds focus.
        var children = Page switch
        {
            "home" => home.Children,
            "routes" => routesHeader.Children,
            _ => routeButtons.Children
        };
        foreach (var button in children.OfType<Button>().Where(b => b.IsEnabled && b.Visibility == Visibility.Visible))
            entries.Add(new(button, (string)button.Tag));
        if (Page == "routes")
        {
            entries.Add(new(routesAutoRotate,"autoRotate"));
            // The collection chips take part in the ring too: choosing a collection is the one thing
            // on this page that changes what the next save does.
            foreach (var button in routesCollections.Children.OfType<Button>()
                         .Where(b => b.IsEnabled && b.Visibility == Visibility.Visible))
                entries.Add(new(button, (string)button.Tag));
            foreach (var button in routesHandButtons.Children.OfType<Button>().Where(b=>b.IsEnabled))entries.Add(new(button,(string)button.Tag));
            foreach (var button in SavedRowButtons.Where(b => b.IsEnabled && b.Visibility == Visibility.Visible))
                entries.Add(new(button, (string)button.Tag));
        }
        entries.Add(new(back, "back")); entries.Add(new(close, "close"));
        navigation.Rebuild(entries);
    }

    public void FocusCurrent()
    {
        if (closed || IsAnimating || failedReturn) return;
        if (Page == "filter") { filter.FocusGamepad(); return; }
        RebuildNavigation();
        for (int i = 0; i < navigation.Count; i++)
        {
            var button = (Control)navigation[i].Control;
            button.BorderThickness = new Thickness(i == navigation.Index ? 2 : 1);
            button.BorderBrush = GamepadWindowChrome.Brush(i == navigation.Index ? "IMaoAccentBrush" : "IMaoBorderBrush", i == navigation.Index ? 0x63D8E8u : 0x304052u);
        }
        if (navigation.Count > 0)
        {
            var button = (Control)navigation.CurrentControl!;
            button.Focus(FocusState.Programmatic); button.StartBringIntoView();
        }
    }

    public bool LayoutForGame()
    {
        if (game == 0 || !GetClientRect(game, out var rect)) return false;
        var origin = new PointNative();
        if (!ClientToScreen(game, ref origin)) return false;
        double scale = effectiveScale = OverlayUiScale.Effective(GetDpiForWindow(game), rect.Right, rect.Bottom, core.Configuration.ToolsScalePercent);
        scaleHost.SetScale(scale);
        var (w,h,bottomInset) = GameToolPages.Measure(Page,CanvasTool,rect.Right,rect.Bottom,scale);
        var next = new RectInt32(origin.X + (rect.Right - w) / 2, origin.Y + rect.Bottom - bottomInset - h, w, h);
        bool changed = !next.Equals(finalBounds);
        finalBounds = next;
        if (!IsAnimating && !closed && changed) ApplyBounds(next);
        return changed;
    }

    private RectInt32 LauncherBounds()
    {
        if (!GetClientRect(game, out var viewport)) return finalBounds;
        var origin = new PointNative();
        if (!ClientToScreen(game, ref origin)) return finalBounds;
        double scale = Math.Max(0.001, Math.Min(effectiveScale, Math.Min(viewport.Right / 56.0, viewport.Bottom / 80.0)));
        int diameter = Math.Max(1, (int)Math.Round(56 * scale));
        return new RectInt32(origin.X + (viewport.Right - diameter) / 2,
            origin.Y + viewport.Bottom - (int)Math.Round(24 * scale) - diameter, diameter, diameter);
    }
    private void ApplyBounds(RectInt32 rect)
    {
        AppWindow.MoveAndResize(rect);
        GeometryChanged?.Invoke();
    }

    public object PhysicalBounds()
    {
        GetWindowRect(Handle, out var rect);
        return new { left = rect.Left, top = rect.Top, right = rect.Right, bottom = rect.Bottom };
    }

    public async Task AnimateAsync(bool expanding, CancellationToken token)
    {
        long generation = ++animationGeneration;
        IsAnimating = true; bodyHost.IsEnabled = false;
        bool animations = new UISettings().AnimationsEnabled;
        int duration = animations ? expanding ? 180 : 160 : 0;
        var large = finalBounds;
        var small = LauncherBounds();
        long start = Environment.TickCount64;
        try
        {
            do
            {
                token.ThrowIfCancellationRequested();
                if (closed || generation != animationGeneration) return;
                double t = duration == 0 ? 1 : Math.Clamp((Environment.TickCount64 - start) / (double)duration, 0, 1);
                double eased = 1 - Math.Pow(1 - t, 3);
                double progress = expanding ? eased : 1 - eased;
                int Mix(int a, int b) => (int)Math.Round(a + (b - a) * progress);
                ApplyBounds(new(Mix(small.X, large.X), Mix(small.Y, large.Y), Mix(small.Width, large.Width), Mix(small.Height, large.Height)));
                root.Opacity = Math.Clamp(progress * 2, 0, 1);
                if (t >= 1) break;
                await Task.Delay(16, token);
            } while (true);
        }
        finally
        {
            if (generation == animationGeneration && !closed)
            {
                IsAnimating = false; root.Opacity = 1;
                bodyHost.IsEnabled = !busy && !failedReturn;
                if (expanding) { ApplyBounds(finalBounds); FocusCurrent(); }
            }
        }
    }

    [StructLayout(LayoutKind.Sequential)] private struct Rect { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] private struct PointNative { public int X, Y; }
    [DllImport("user32.dll")] private static extern bool GetClientRect(nint window, out Rect rect);
    [DllImport("user32.dll")] private static extern bool GetWindowRect(nint window, out Rect rect);
    [DllImport("user32.dll")] private static extern bool ClientToScreen(nint window, ref PointNative point);
    [DllImport("user32.dll")] private static extern uint GetDpiForWindow(nint window);
    [DllImport("user32.dll")] private static extern bool ShowWindow(nint window, int command);
    [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW")] private static extern nint GetWindowLongPtr(nint window, int index);
    [DllImport("user32.dll", EntryPoint = "SetWindowLongPtrW")] private static extern nint SetWindowLongPtr(nint window, int index, nint value);
}
