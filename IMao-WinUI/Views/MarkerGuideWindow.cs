using IMao_WinUI.Core.Helpers;
using IMao_WinUI.Core.Updates;
using IMao_WinUI.Views.Controls;
using IMao_WinUI.Models;
using IMao_WinUI.Services;
using Microsoft.UI;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using System.Runtime.InteropServices;
using Windows.Graphics;
using Windows.System;

namespace IMao_WinUI.Views;

/// <summary>大图窗口的一次变动，协调器据此决定原生登记与前台的去向。</summary>
internal enum GuideImageStage
{
    /// <summary>大图窗口刚显示出来（前台通常随之转到大图窗口）。</summary>
    Opened,
    /// <summary>玩家在大图上按了返回（B / Enter / Esc / 关闭按钮）：前台该回到攻略窗口。</summary>
    ReturnToGuide,
    /// <summary>关窗属于"交还前台"或"收起攻略"的一部分：前台必须留在游戏上，不能抢回来。</summary>
    LeaveForeground
}

// Keyboard ownership is window-scoped. Controller isolation is validated separately by the input service.
public sealed class MarkerGuideWindow : Window
{
    private readonly MarkerDetailService details;
    private readonly Func<MarkerSelection, bool, long, Task<bool>> setCompletion;
    private readonly Func<MarkerSelection, long, Task<bool>> skipRouteTarget;
    private readonly Action<long> dismiss;
    private readonly Grid root = new() { Padding = new Thickness(20), RowSpacing = 12 };
    private readonly TextBlock name = new() { FontSize = 23, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold, TextWrapping = TextWrapping.Wrap };
    private readonly TextBlock metadata = new() { FontSize = 12, Opacity = 0.7, TextWrapping = TextWrapping.Wrap };
    private readonly HyperlinkButton translation = new() { Visibility = Visibility.Collapsed, Padding = new Thickness(0) };
    private bool showOriginal;
    private string? translatedGuide;
    private readonly TextBlock description = new() { FontSize = 15, TextWrapping = TextWrapping.Wrap, IsTextSelectionEnabled = true };
    private readonly TextBlock status = new() { FontSize = 12, Opacity = 0.8, TextWrapping = TextWrapping.Wrap };
    private readonly Image picture = new() { Height = 240, Stretch = Stretch.Uniform, HorizontalAlignment = HorizontalAlignment.Stretch };
    private readonly TextBlock pictureStatus = new() { HorizontalAlignment = HorizontalAlignment.Center, TextWrapping = TextWrapping.Wrap };
    private readonly TextBlock picturePage = new() { VerticalAlignment = VerticalAlignment.Center };
    private readonly TextBlock pagingHint = new() { FontSize = 11, Margin = new Thickness(12,0,4,0),
        VerticalAlignment = VerticalAlignment.Center, TextWrapping = TextWrapping.Wrap };
    private readonly Button previous = PageButton("\uE76B", UiText.Get("上一张"));
    private readonly Button next = PageButton("\uE76C", UiText.Get("下一张"));
    private readonly Button enlarge = new() { Content = UiText.Get("放大图片") };
    private readonly Button completion = new() { HorizontalAlignment = HorizontalAlignment.Stretch,
        Height = 42, CornerRadius = new CornerRadius(9), FontSize = 15, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold };
    private readonly Button skip = new() { HorizontalAlignment = HorizontalAlignment.Stretch,
        Visibility = Visibility.Collapsed };
    private readonly ProgressBar skipHold = new() { Minimum = 0, Maximum = 1, Height = 5, Visibility = Visibility.Collapsed };
    private readonly Button refresh = new() { Content = UiText.Get("刷新"), FontSize = 13, MinWidth = 52,
        Padding = new Thickness(8,4,8,4), CornerRadius = new CornerRadius(7) };
    private readonly HyperlinkButton sourceLink = new() { Content = UiText.Get("在库街区查看") };
    private readonly HyperlinkButton guideLink = new() { Content = UiText.Get("打开攻略链接"), Visibility = Visibility.Collapsed };
    private readonly StackPanel imagePanel = new() { Visibility = Visibility.Collapsed };

    private static Button PageButton(string glyph, string label)
    {
        var button = new Button { Content = new FontIcon { Glyph = glyph, FontSize = 13 },
            Width = 40, Height = 36, Padding = new Thickness(0), CornerRadius = new CornerRadius(7),
            Background = new SolidColorBrush(ColorHelper.FromArgb(255,31,40,55)) };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(button, label);
        return button;
    }
    private readonly ScrollViewer contentScroll;
    private CancellationTokenSource? selectionCancellation;
    private CancellationTokenSource? pictureCancellation;
    private CancellationTokenSource? originalCancellation;
    private CancellationTokenSource? nextCancellation;
    private string? nextUrl;
    private MarkerSelection? selected;
    private MarkerDetail? currentDetail;
    private int pictureIndex;
    private bool completing;
    // 跳过资格只由核心答复决定：客户端快照（core.RoutePlanning）会先于原生状态到达，
    // 拿它当授权等于让过期的快照放行一次不该发生的跳过。
    private bool skipAvailable;
    private bool skipping;
    private int skipHotkey = 71;
    private readonly DispatcherTimer skipTimer = new() { Interval = TimeSpan.FromMilliseconds(30) };
    // 键盘快捷键要按住 600 毫秒（防止打字或误触推进路线）；手柄 Y 的进度由输入服务推进。
    // 「跳过」按钮不走这条路：它是一个按钮，单击就提交——实机报告"点按钮没反应"，
    // 因为按钮当时也在按"按住 600 毫秒"判定，点一下只闪一下进度条。
    private readonly GuideSkipHoldGesture keyboardSkipGesture = new();
    private bool keyboardSkipHeld;
    // 这一轮按键已经算过一次起始（含自动重复消息），必须等抬起才重新开始。
    private bool keyboardSkipHandled;
    // 资格短暂失效（切到图片页、路线状态变化）时挂起，而不是假装玩家松了手：
    // 手还按着就把计时重新从 0 开始，避免跨失效期累计耗时凑满 600 毫秒。
    private bool pendingKeyboardSkip;
    // 手柄 Y 的进度由输入服务推进，这里只负责显示；null 表示当前没有手柄按住。
    private GamepadAction? gamepadSkipHoldAction;
    private string lastSkipDiagnostic = string.Empty;
    /// <summary>The enlarged picture lives in its own half-screen window; it is created once.</summary>
    // One window per guide window, reused for every picture: it is only hidden while the guide
    // stays open, and destroyed with the guide. Creating a new one per open leaked a hidden
    // window every time, and hidden windows keep the process alive after the last visible one
    // closes.
    private GuideImageWindow? imageWindow;
    private bool imageVisible;
    private bool showingThumbnail;
    private RectInt32? lastGameBounds;
    private readonly OverlayScaleHost scaleHost;
    private int scalePercent = 100;
    private uint layoutDpi;
    private readonly TextBlock gamepadHint = new() { FontSize = 12, TextWrapping = TextWrapping.Wrap, Visibility = Visibility.Collapsed };
    private readonly ProgressBar gamepadHold = new() { Minimum = 0, Maximum = 1, Height = 5, Visibility = Visibility.Collapsed };
    private bool gamepadMode;
    private readonly SubclassProcedure nonClientProcedure;
    private long generation;

    public bool IsClosed { get; private set; }
    internal bool IsGuideVisible { get; private set; }
    internal MarkerSelection? Selection => selected;
    internal bool IsGamepadImageOpen => imageVisible;
    /// <summary>The enlarged picture's HWND while it is open, so gamepad focus can follow it.</summary>
    internal nint ImageWindowHandle => imageVisible ? imageWindow?.Handle ?? 0 : 0;
    /// <summary>放大图片窗口本身（可见时），协调器用它把前台从大图交还出去。</summary>
    internal GuideImageWindow? ImageWindow => imageVisible ? imageWindow : null;
    /// <summary>当前这张图能不能放大（与「放大图片」按钮同一条判据）：Enter 也只在能放大时开图。</summary>
    internal bool IsPictureAvailable => enlarge.IsEnabled;
    /// <summary>Raised when the enlarged picture opens or closes, so the core can follow the front window.</summary>
    internal Action<Window, GuideImageStage>? ImageWindowChanged { get; set; }
    internal bool CanCompleteGamepad => gamepadMode && IsGuideVisible && !imageVisible && selected is not null && !completing;
    /// <summary>
    /// 跳过资格：只表示"这个点位就是当前导航目标"，不等于"现在可以按"。
    /// 前台判定属于各输入通道自己的事 —— 手柄 Y 由输入服务按自己的上下文分发，
    /// 它并不要求攻略窗口是前台窗口（实测拿手柄开攻略后窗口常常不是前台，
    /// 把前台塞进这里会让长按 Y 永远无效）。
    /// </summary>
    internal bool CanSkip => skipAvailable && IsGuideVisible && !imageVisible && selected?.Completed == false && !skipping;
    /// <summary>测试与协调器读取按钮文案，确保它一直写着当前实际绑定的键。</summary>
    internal string SkipButtonText => skip.Content as string ?? string.Empty;
    /// <summary>跳过按住发生状态变化时回调一次，供协调器写出诊断（同状态不重复上报）。</summary>
    internal Action<string>? SkipDiagnostic { get; set; }
    /// <summary>
    /// 跳过输入通道的状态快照，用于诊断输出。
    ///
    /// 这里**不带**"攻略窗口是不是前台"：那正是 §7.2 被推翻的那个判定（把前台塞进资格会让长按 Y
    /// 永远无效）。上一个人的排查日志里留着这个字段，下一个人很容易照它再次误判，
    /// 所以它只以 <c>diagFg</c> 的名字出现，并明确标注不参与判定。
    /// </summary>
    internal string SkipInputSnapshot =>
        $"canSkip={CanSkip} avail={skipAvailable} visible={IsGuideVisible} image={imageVisible} diagFg={IsGuideForeground()} " +
        $"completed={selected?.Completed} skipping={skipping} kb={keyboardSkipHeld} gs={gamepadSkipHoldAction}";
    /// <summary>跳过入口是否可见/可用，测试用它断言"只有当前导航目标提供跳过"。</summary>
    internal bool SkipButtonVisible => skip.Visibility == Visibility.Visible;
    internal bool SkipButtonEnabled => skip.IsEnabled;
    /// <summary>键盘按住（快捷键或原生转交的按下）的进度条是否正在显示。</summary>
    internal bool SkipHoldVisible => skipHold.Visibility == Visibility.Visible;
    /// <summary>
    /// 按下跳过快捷键。攻略窗口自己收到键盘事件时直接调用；玩家在游戏里按键、窗口不是前台窗口时
    /// 由原生钩子转交（协调器从 markerGuideSkip 事件调进来）。
    /// </summary>
    internal void PressSkipHotkey() => RootKeyDown(skipHotkey);
    /// <summary>松开跳过快捷键，与 <see cref="PressSkipHotkey"/> 配对。</summary>
    internal void ReleaseSkipHotkey() => RootKeyUp(skipHotkey);
    /// <summary>
    /// 键盘按下入口：窗口的 PreviewKeyDown 与用例都走这里（同 <see cref="PressSkipHotkey"/> 的写法）。
    /// Enter/ESC 的图片路由、跳过键的长按判定都由 RootKeyDown 自己按纯函数决定。
    /// </summary>
    internal bool PressKey(int key) => RootKeyDown(key);
    /// <summary>「跳过」按钮的单击路径：像完成按钮一样直接提交一次跳过。</summary>
    internal Task ClickSkipButtonAsync() => SkipCurrentAsync();
    internal string GamepadViewToken => $"{generation}:{pictureIndex}:{(imageVisible ? "image" : "detail")}";
    internal Func<long, Task>? ContentDismiss { get; set; }

    internal void SetReturnState(string message)
    {
        CancelLoads();
        contentScroll.IsEnabled = false; completion.IsEnabled = refresh.IsEnabled = sourceLink.IsEnabled = false;
        status.Text = message;
    }

    public MarkerGuideWindow(MarkerDetailService details, Func<MarkerSelection, bool, long, Task<bool>> setCompletion,
        Func<MarkerSelection, long, Task<bool>> skipRouteTarget, Action<long> dismiss)
    {
        this.details = details;
        this.setCompletion = setCompletion;
        this.skipRouteTarget = skipRouteTarget;
        this.dismiss = dismiss;
        SetSkipHotkey(skipHotkey);
        nonClientProcedure = HandleNonClientMessage;
        Title = UiText.Get("收集物攻略 · IMao");
        GamepadWindowChrome.ApplyTheme(root);
        name.Foreground = description.Foreground = GamepadWindowChrome.Brush("IMaoTextBrush", 0xE7F0F7);
        metadata.Foreground = status.Foreground = GamepadWindowChrome.Brush("IMaoSecondaryTextBrush", 0x9DACBD);
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star) });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        var heading = new StackPanel { Spacing = 6 };
        heading.Children.Add(name);
        heading.Children.Add(metadata);
        // Keep the point heading as the drag area; no separate system title bar.
        heading.Background = new SolidColorBrush(Colors.Transparent);
        heading.PointerPressed += (_, e) =>
        {
            if (!e.GetCurrentPoint(heading).Properties.IsLeftButtonPressed) return;
            e.Handled = true;
            ReleaseCapture();
            SendMessageW(WinRT.Interop.WindowNative.GetWindowHandle(this), 0x00A1, (IntPtr)2, IntPtr.Zero);
        };
        var header = new Grid { ColumnSpacing = 8 };
        header.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        header.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        header.Children.Add(heading);
        var close = new Button { Content = new FontIcon { Glyph = "\uE8BB", FontSize = 14 },
            VerticalAlignment = VerticalAlignment.Top, Padding = new Thickness(8) };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(close, UiText.Get("关闭攻略"));
        ToolTipService.SetToolTip(close, UiText.Get("关闭攻略"));
        close.Click += async (_, _) =>
        {
            if (ContentDismiss is { } action) await action(generation);
            else dismiss(generation);
        };
        Grid.SetColumn(close, 1);
        header.Children.Add(close);
        root.Children.Add(header);

        var body = new StackPanel { Spacing = 16 };
        body.Children.Add(translation);
        translation.Click += (_, _) =>
        {
            if (translatedGuide is null || currentDetail is null) return;
            showOriginal = !showOriginal;
            ShowGuideText(currentDetail);
        };
        body.Children.Add(description);
        BuildGallery();
        body.Children.Add(imagePanel);
        body.Children.Add(guideLink);
        contentScroll = new ScrollViewer { Content = body, HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
        Grid.SetRow(contentScroll, 1);
        root.Children.Add(contentScroll);

        var footer = new StackPanel { Spacing = 8 };
        footer.Children.Add(gamepadHint);
        footer.Children.Add(gamepadHold);
        footer.Children.Add(completion);
        footer.Children.Add(skipHold);
        footer.Children.Add(skip);
        var links = new Grid { ColumnSpacing = 8, MinHeight = 32 };
        links.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        links.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        links.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        sourceLink.FontSize = 13;
        sourceLink.Padding = new Thickness(0);
        sourceLink.Foreground = GamepadWindowChrome.Brush("IMaoAccentBrush", 0xE5C17B);
        status.VerticalAlignment = VerticalAlignment.Center;
        status.TextAlignment = TextAlignment.Right;
        Grid.SetColumn(status, 1);
        Grid.SetColumn(refresh, 2);
        ToolTipService.SetToolTip(refresh, UiText.Get("刷新攻略"));
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(refresh, UiText.Get("刷新攻略"));
        links.Children.Add(sourceLink);
        links.Children.Add(status);
        links.Children.Add(refresh);
        footer.Children.Add(links);
        Grid.SetRow(footer, 2);
        root.Children.Add(footer);
        scaleHost = new OverlayScaleHost(root, 300, 420);
        Content = scaleHost;
        root.PreviewKeyDown += (_, e) => { if (RootKeyDown((int)e.Key)) e.Handled = true; };
        root.PreviewKeyUp += (_, e) => { if (RootKeyUp((int)e.Key)) e.Handled = true; };
        // 失去前台就不再算作"按住"：玩家已经切到游戏或别的窗口了。
        Activated += (_, e) =>
        {
            if (e.WindowActivationState != WindowActivationState.Deactivated) return;
            ResetSkipInputs();
            CancelSkipHold();
        };
        skipTimer.Tick += (_, _) => TickSkipHold();
        // 「跳过」按钮就是按钮：单击提交一次跳过。按住 600 毫秒只约束键盘快捷键与手柄 Y。
        skip.Click += async (_, _) => await ClickSkipButtonAsync();
        AppWindow.Resize(new SizeInt32(440, 660));
        if (AppWindow.Presenter is OverlappedPresenter presenter)
        {
            presenter.IsAlwaysOnTop = true;
            presenter.IsMaximizable = false;
            presenter.IsMinimizable = false;
            presenter.SetBorderAndTitleBar(false, false);
        }
        // SetBorderAndTitleBar(false, false) still reserves a visible resize strip
        // (9 physical pixels at 125% DPI). Make the entire HWND client area so
        // XAML paints the top edge as well; keep all other window messages intact.
        var handle = WinRT.Interop.WindowNative.GetWindowHandle(this);
        if (!SetWindowSubclass(handle, nonClientProcedure, 1, 0))
            throw new InvalidOperationException(UiText.Get("无法移除攻略窗口边缘"));
        SetWindowPos(handle, IntPtr.Zero, 0, 0, 0, 0, 0x0037); // FRAMECHANGED | NOMOVE | NOSIZE | NOZORDER | NOACTIVATE
        previous.Click += async (_, _) => await ChangePictureAsync(-1);
        next.Click += async (_, _) => await ChangePictureAsync(1);
        enlarge.Click += async (_, _) => await ShowEnlargedAsync();
        completion.Click += async (_, _) => await SaveCompletionAsync(selected?.Completed != true);
        refresh.Click += async (_, _) => { if (selected is { } selection) await LoadOnlineAsync(selection, true); };
        sourceLink.Click += async (_, _) => await OpenLinkAsync(currentDetail?.SourceUrl);
        guideLink.Click += async (_, _) => await OpenLinkAsync(currentDetail?.GuideUrl);
        Closed += (_, _) =>
        {
            RemoveWindowSubclass(handle, nonClientProcedure, 1);
            IsClosed = true; IsGuideVisible = false; CancelLoads();
            ResetSkipInputs();
            CancelSkipHold();
            // Destroy, not hide: a hidden picture window outlives this one and WinUI only exits
            // once the last window is gone, which left the process running with nothing on screen.
            CloseImageWindow(destroy: true);
            dismiss(generation);
        };
    }

    public async Task ShowMarkerAsync(MarkerSelection selection, long selectionGeneration, RectInt32? gameBounds = null, bool activate = true)
    {
        if (IsClosed) return;
        contentScroll.IsEnabled = true; refresh.IsEnabled = sourceLink.IsEnabled = true;
        sourceLink.Visibility = refresh.Visibility = selection.IsFree ? Visibility.Collapsed : Visibility.Visible;
        status.TextAlignment = selection.IsFree ? TextAlignment.Left : TextAlignment.Right;
        CancelLoads();
        HideImageDialog();
        generation = selectionGeneration;
        completing = false;
        skipping = false;
        skipAvailable = false;
        ResetSkipInputs();
        CancelSkipHold();
        lastGameBounds = gameBounds;
        SetGamepadHoldProgress(0);
        selectionCancellation = new CancellationTokenSource();
        var token = selectionCancellation.Token;
        selected = selection;
        currentDetail = null;
        showOriginal = false;
        translatedGuide = null;
        translation.Visibility = Visibility.Collapsed;
        pictureIndex = 0;
        picture.Source = null;
        enlarge.IsEnabled = false;
        imagePanel.Visibility = Visibility.Collapsed;
        guideLink.Visibility = Visibility.Collapsed;
        name.Text = selection.IsFree?UiText.Get("本地自由点"):UiText.Get("收集物攻略");
        description.Text = UiText.Get("正在读取点位说明…");
        metadata.Text = string.Empty;
        status.Text = UiText.Get("正在加载");
        UpdateCompletionButton();
        contentScroll.ChangeView(null, 0, null, true);
        PlaceAtGameLeft(selection, gameBounds);
        IsGuideVisible = true;
        if (activate) Activate();
        // 手柄开出的攻略默认不抢前台：窗口置顶显示，前台留在游戏上（handle 那侧会校验前台还在游戏）。
        // HideGuide 用的是 AppWindow.Hide，所以这里必须显式再显示一次，否则窗口会停在隐藏状态。
        // SW_SHOWNOACTIVATE = 4：显示但不激活，也不改变前台窗口。
        else ShowWindow(WinRT.Interop.WindowNative.GetWindowHandle(this), 4);
        try
        {
            var local = await details.GetLocalAsync(selection, token);
            if (!IsCurrent(selection, token)) return;
            ApplyDetail(local);
            if(selection.IsFree){status.Text=UiText.Get("本地自由点");refresh.IsEnabled=sourceLink.IsEnabled=false;}
            else {status.Text = UiText.Get("本地说明已就绪，正在加载图文攻略…");await LoadOnlineAsync(selection, false);}
        }
        catch (OperationCanceledException) { }
        catch (Exception)
        {
            if (IsCurrent(selection, token)) { description.Text = UiText.Get("暂时无法读取该点位的攻略。"); status.Text = UiText.Get("可以稍后刷新，或在库街区查看"); }
        }
    }

    public void UpdateCompletion(MarkerSelection selection, long selectionGeneration)
    {
        if (IsCurrent(selection, selectionGeneration))
        { selected = selected! with { Completed = selection.Completed }; UpdateCompletionButton(); }
    }

    public void HideGuide()
    {
        if (IsClosed) return;
        IsGuideVisible = false;
        selected = null;
        completing = false;
        skipping = false;
        skipAvailable = false;
        ResetSkipInputs();
        CancelSkipHold();
        CancelLoads();
        HideImageDialog();
        AppWindow.Hide();
    }

    private void HideImageDialog()
    {
        CloseImageWindow();
    }

    /// <summary>
    /// Hides the enlarged picture while the guide stays open - hiding is deliberate there, so the
    /// window can be reused without rebuilding its scroll state. It must not be hidden once this
    /// guide window is being destroyed: WinUI keeps the process alive until the LAST window is
    /// closed, so a hidden picture window left the app running with no window on screen.
    /// </summary>
    private void CloseImageWindow(bool destroy = false)
    {
        CancelOriginal();
        var window = imageWindow;
        if (window is null) return;
        imageVisible = false;
        // 关窗之前先记下"大图是不是当时的前台窗口"：只有那种情况下前台才该回到攻略窗口。
        // 交还前台那一路（LS / B 退出聚焦、LB+X 收起攻略）会先把前台还给游戏再收起大图，
        // 那一刻它已经不是前台了——前台必须留在游戏上，不能再被抢回攻略窗口。
        bool wasForeground = GetForegroundWindow() == WinRT.Interop.WindowNative.GetWindowHandle(window);
        if (destroy)
        {
            // Only here is the reference dropped, so the window really goes away.
            imageWindow = null;
            window.Close();
        }
        else
        {
            window.HideImage();
        }
        if (ImageWindowChanged is { } changed)
            changed(window, wasForeground ? GuideImageStage.ReturnToGuide : GuideImageStage.LeaveForeground);
    }

    private void BuildGallery()
    {
        // Keep the whole photo visible. The strip below it owns paging and enlargement.
        var panel = new StackPanel();
        var preview = new Grid { Height = 240 };
        picture.Tapped += async (_, _) => { if (enlarge.IsEnabled) await ShowEnlargedAsync(); };
        pictureStatus.VerticalAlignment = VerticalAlignment.Center;
        pictureStatus.IsHitTestVisible = false;
        preview.Children.Add(picture);
        preview.Children.Add(pictureStatus);
        panel.Children.Add(preview);
        var strip = new Grid { MinHeight = 48 };
        strip.ColumnDefinitions.Add(new ColumnDefinition());
        strip.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        strip.ColumnDefinitions.Add(new ColumnDefinition());
        pagingHint.Foreground = GamepadWindowChrome.Brush("IMaoSecondaryTextBrush", 0x9AA6B8);
        strip.Children.Add(pagingHint);
        SetPagingHotkeys(33, 34);
        var controls = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
        picturePage.Width = 60;
        picturePage.TextAlignment = TextAlignment.Center;
        controls.Children.Add(previous);
        controls.Children.Add(picturePage);
        controls.Children.Add(next);
        Grid.SetColumn(controls, 1);
        strip.Children.Add(controls);
        enlarge.HorizontalAlignment = HorizontalAlignment.Right;
        enlarge.Margin = new Thickness(0,0,8,0);
        enlarge.FontSize = 13;
        enlarge.Padding = new Thickness(4);
        enlarge.BorderThickness = new Thickness(0);
        enlarge.Background = new SolidColorBrush(Colors.Transparent);
        enlarge.Foreground = GamepadWindowChrome.Brush("IMaoAccentBrush", 0xE5C17B);
        ToolTipService.SetToolTip(enlarge, UiText.Get("放大图片（Enter）"));
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(enlarge, UiText.Get("放大图片"));
        strip.SizeChanged += (_, e) => enlarge.Content = e.NewSize.Width < 300 ? UiText.Get("放大") : UiText.Get("放大图片");
        Grid.SetColumn(enlarge, 2);
        strip.Children.Add(enlarge);
        panel.Children.Add(strip);
        imagePanel.Children.Add(new Border { Child = panel, CornerRadius = new CornerRadius(10),
            Background = GamepadWindowChrome.Brush("IMaoSurfaceBrush", 0x111722) });
    }

    private void SetPictureStatus(string message)
    {
        pictureStatus.Text = message;
        imageWindow?.SetStatus(message);
    }

    internal void SetPagingHotkeys(int previousKey, int nextKey)
    {
        string previousLabel = RuntimeConfiguration.HotkeyName(previousKey);
        string nextLabel = RuntimeConfiguration.HotkeyName(nextKey);
        pagingHint.Text = gamepadMode ? FormatGamepadButtons("LB / RB") : $"{previousLabel} / {nextLabel}";
        ToolTipService.SetToolTip(previous, UiText.Format($"上一张（{previousLabel}）"));
        ToolTipService.SetToolTip(next, UiText.Format($"下一张（{nextLabel}）"));
    }

    internal async Task ChangePictureAsync(int direction)
    {
        if (!IsGuideVisible || direction is not (-1 or 1) || currentDetail is null) return;
        int target = pictureIndex + direction;
        if (target < 0 || target >= currentDetail.PictureUrls.Length) return;
        pictureIndex = target;
        await ShowPictureAsync();
    }

    private async Task LoadOnlineAsync(MarkerSelection selection, bool force)
    {
        if (selectionCancellation is null || currentDetail is null) return;
        var token = selectionCancellation.Token;
        refresh.IsEnabled = false;
        if (force) status.Text = UiText.Get("正在刷新攻略…");
        try
        {
            var result = await details.GetOnlineAsync(selection, currentDetail, token, force);
            if (!IsCurrent(selection, token)) return;
            ApplyDetail(result.Detail);
            status.Text = result.Status;
            await ShowPictureAsync();
        }
        catch (OperationCanceledException) { }
        catch (Exception) { if (IsCurrent(selection, token)) status.Text = UiText.Get("在线攻略暂不可用，可以稍后刷新"); }
        finally { if (IsCurrent(selection, token)) refresh.IsEnabled = true; }
    }

    private void ShowGuideText(MarkerDetail detail)
    {
        var local = selected?.IsFree == true;
        name.Text = string.IsNullOrWhiteSpace(detail.Name) ? UiText.Get("收集物攻略")
            : local || showOriginal ? detail.Name : GameText.Display(detail.Name);
        translation.Visibility = translatedGuide is null ? Visibility.Collapsed : Visibility.Visible;
        translation.Content = showOriginal ? "Show English" : "Show Chinese original";
        description.Text = string.IsNullOrWhiteSpace(detail.Description) ? UiText.Get("该点位暂未提供文字攻略。")
            : showOriginal ? detail.Description : translatedGuide ?? detail.Description;
    }

    private void ApplyDetail(MarkerDetail detail)
    {
        currentDetail = detail;
        translatedGuide = selected?.IsFree == true ? null : GameText.Guide(detail.Description);
        ShowGuideText(detail);
        string layer = LayerText(detail);
        metadata.Text = layer.Length == 0 ? UiText.Get("攻略来源：库街区") : layer + UiText.Get(" · 攻略来源：库街区");
        if (selected?.IsFree == true) metadata.Text = UiText.Get("本地自由点");
        else if (translatedGuide is null && System.Globalization.CultureInfo.CurrentUICulture.TwoLetterISOLanguageName == "en"
            && detail.Description.Any(c => c is >= '\u3400' and <= '\u9fff')) metadata.Text += " · Original Chinese";
        sourceLink.IsEnabled = MarkerDetailService.TryGetExternalUri(detail.SourceUrl, out _);
        guideLink.Visibility = detail.GuideUrl is null ? Visibility.Collapsed : Visibility.Visible;
        imagePanel.Visibility = detail.PictureUrls.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        pictureIndex = Math.Clamp(pictureIndex, 0, Math.Max(0, detail.PictureUrls.Length - 1));
    }

    private async Task ShowPictureAsync()
    {
        CancelOriginal();
        pictureCancellation?.Cancel();
        pictureCancellation?.Dispose();
        pictureCancellation = null;
        if (currentDetail is null || currentDetail.PictureUrls.Length == 0 || selectionCancellation is null)
        {
            CancelNext();
            picture.Source = null;
            picturePage.Text = string.Empty;
            previous.IsEnabled = next.IsEnabled = enlarge.IsEnabled = false;
            HideImageDialog();
            return;
        }
        pictureCancellation = CancellationTokenSource.CreateLinkedTokenSource(selectionCancellation.Token);
        var token = pictureCancellation.Token;
        int index = pictureIndex;
        var detail = currentDetail;
        picture.Source = null;
        enlarge.IsEnabled = false;
        previous.IsEnabled = index > 0;
        next.IsEnabled = index + 1 < detail.PictureUrls.Length;
        picturePage.Text = $"{index + 1} / {detail.PictureUrls.Length}";
        // An already open picture follows the page the guide is on: title now, bitmap when
        // it arrives, blank in between instead of showing the previous page's image.
        if (imageVisible && imageWindow is { } openImage)
        {
            openImage.SetTitle(UiText.Format($"攻略图片 · {index + 1}/{detail.PictureUrls.Length}"));
            openImage.SetSource(null);
        }
        SetPictureStatus(UiText.Get("正在加载图片…"));
        try
        {
            string url = detail.PictureUrls[index];
            // Preserve an in-flight prefetch when it becomes the selected page.
            // The detail service serializes downloads sharing the same cache key.
            if (url != nextUrl) CancelNext();
            var file = imageVisible
                ? (Path: await details.GetPicturePathAsync(url, token), Preview: false)
                : await details.GetPreviewAsync(url, token);
            BitmapImage bitmap;
            try { bitmap = await DecodeAsync(file.Path, token); }
            catch (Exception ex) when (file.Preview && !token.IsCancellationRequested)
            {
                // Some Windows installations lack a WebP decoder.
                System.Diagnostics.Trace.TraceWarning("Guide preview decode failed ({0}).", ex.GetType().Name);
                file = (await details.GetPicturePathAsync(url, token), false);
                bitmap = await DecodeAsync(file.Path, token);
            }
            if (token.IsCancellationRequested || IsClosed || !ReferenceEquals(detail, currentDetail) || index != pictureIndex) return;
            showingThumbnail = file.Preview;
            picture.Source = bitmap;
            SetPictureStatus(string.Empty);
            enlarge.IsEnabled = true;
            CancelNext();
            if (UiLanguage.English && index + 1 < detail.PictureUrls.Length)
            {
                nextUrl = detail.PictureUrls[index + 1];
                nextCancellation = new CancellationTokenSource();
                _ = PrefetchNextAsync(nextUrl, nextCancellation.Token);
            }
            if (imageVisible && imageWindow is { } window)
            {
                if (showingThumbnail) _ = LoadOriginalAsync(url);
                else window.SetSource(bitmap);
            }
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { }
        catch (Exception) { if (!token.IsCancellationRequested && !IsClosed) SetPictureStatus(UiText.Get("图片暂时无法加载，可刷新或在库街区查看")); }
    }

    private void CancelNext()
    {
        nextCancellation?.Cancel();
        nextCancellation?.Dispose();
        nextCancellation = null;
        nextUrl = null;
    }

    private async Task PrefetchNextAsync(string url, CancellationToken token)
    {
        try { await details.PrefetchPreviewAsync(url, token); }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { }
        catch (Exception ex) { System.Diagnostics.Trace.TraceWarning("Guide prefetch failed ({0}).", ex.GetType().Name); }
    }

    private static async Task<BitmapImage> DecodeAsync(string path, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        var file = await Windows.Storage.StorageFile.GetFileFromPathAsync(path).AsTask(token);
        using var input = await file.OpenReadAsync().AsTask(token);
        var decoder = await Windows.Graphics.Imaging.BitmapDecoder.CreateAsync(input).AsTask(token);
        uint width = decoder.PixelWidth, height = decoder.PixelHeight;
        if (width is 0 or > 16384 || height is 0 or > 16384 || (long)width * height > 32L * 1024 * 1024)
            throw new InvalidDataException("Invalid guide image dimensions.");
        var bitmap = new BitmapImage();
        input.Seek(0);
        await bitmap.SetSourceAsync(input).AsTask(token);
        token.ThrowIfCancellationRequested();
        return bitmap;
    }

    private void CancelOriginal()
    {
        originalCancellation?.Cancel();
        originalCancellation?.Dispose();
        originalCancellation = null;
    }

    private async Task LoadOriginalAsync(string url)
    {
        if (imageWindow is not { } window || pictureCancellation is null) return;
        CancelOriginal();
        originalCancellation = CancellationTokenSource.CreateLinkedTokenSource(pictureCancellation.Token);
        var token = originalCancellation.Token;
        window.SetStatus(UiText.Get("正在加载图片…"));
        try
        {
            string path = await details.GetPicturePathAsync(url, token);
            var bitmap = await DecodeAsync(path, token);
            if (token.IsCancellationRequested || !imageVisible) return;
            window.SetSource(bitmap);
            window.SetStatus(string.Empty);
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { }
        catch (Exception)
        {
            if (token.IsCancellationRequested || !imageVisible) return;
            // The preview belongs to this page only. A page change cancels the token.
            window.SetSource(picture.Source as BitmapImage);
            window.SetStatus(UiText.Get("图片暂时无法加载，可刷新或在库街区查看"));
        }
    }

    private async Task ShowEnlargedAsync()
    {
        if (picture.Source is not BitmapImage bitmap || currentDetail is null || imageVisible) return;
        imageWindow ??= CreateImageWindow();
        imageVisible = true;
        imageWindow.ShowImage(bitmap, showingThumbnail,
            UiText.Format($"攻略图片 · {pictureIndex + 1}/{currentDetail.PictureUrls.Length}"),
            lastGameBounds, gamepadMode, layoutDpi);
        if (ImageWindowChanged is { } changed) changed(imageWindow, GuideImageStage.Opened);
        if (showingThumbnail) await LoadOriginalAsync(currentDetail.PictureUrls[pictureIndex]);
    }

    private GuideImageWindow CreateImageWindow()
    {
        var window = new GuideImageWindow { Dismissed = CloseImageWindow };
        return window;
    }

    /// <summary>Hides the enlarged picture and hands the front-window registration back to the`n    /// guide. The window is kept for reuse - see the field comment - so this must not drop the`n    /// reference, and destroying it is a separate call.</summary>
    private void CloseImageWindow()
    {
        CloseImageWindow(destroy: false);
    }

    internal Func<string, string> FormatGamepadButtons { get; set; } = text => text;

    internal void SetGamepadMode(bool enabled)
    {
        ResetSkipInputs();
        CancelSkipHold();
        gamepadMode = enabled;
        gamepadHint.Visibility = enabled ? Visibility.Visible : Visibility.Collapsed;
        // 提示里常驻"长按 Y 跳过"：跳过按钮本身就是"这一刻有没有资格"的唯一指示，
        // 让提示随资格变化会在窗口复用时留下上一状态的文字。
        // LS 切换聚焦也写在这里：手柄呼出的攻略默认把聚焦留给游戏，玩家得知道怎么切过来。
        // B 与 LS 同义（退出攻略聚焦、回到游戏），收起整份攻略是 LB+X——这三条都要写清楚，
        // 否则玩家在攻略窗口上按 B 会以为攻略坏了（它只是把聚焦还给了游戏）。
        gamepadHint.Text = FormatGamepadButtons(UiText.Get("LS / B 退出聚焦回到游戏 · A 确认 · X 放大图片 · LB/RB 翻图 · LB+X 收起攻略 · 长按 A 完成／取消完成 · 长按 Y 跳过当前目标"));
        if (!enabled && imageVisible) CloseImageWindow();
        SetGamepadHoldProgress(0);
        UpdateCompletionButton();
    }

    /// <summary>手柄长按进度由输入服务推进；progress 为 null 表示当前没有手柄按住。</summary>
    internal void SetGamepadHoldProgress(double value, GamepadAction? action = null)
    {
        gamepadSkipHoldAction = action == GamepadAction.SkipGuideStop ? action : null;
        if (action is not null) ReportSkipState("gamepad-hold");
        var progress = double.IsFinite(value) ? Math.Clamp(value, 0, 1) : 0;
        gamepadHold.Value = action == GamepadAction.Complete ? progress : 0;
        gamepadHold.Visibility = CanCompleteGamepad && gamepadHold.Value > 0 ? Visibility.Visible : Visibility.Collapsed;
        // 跳过进度条要按"这一份采样属于哪条长按"来归零：松开 Y 之后输入服务会送来
        // action=null / progress=0，旧写法在 gamepadSkipHoldAction 变成 null 时直接 return，
        // 于是值归零了、可见性却留在 Visible —— 表现就是松手后进度条不消失。
        skipHold.Value = action == GamepadAction.SkipGuideStop ? progress : 0;
        skipHold.Visibility = CanSkip && skipHold.Value > 0 ? Visibility.Visible : Visibility.Collapsed;
        if (gamepadSkipHoldAction is null && !keyboardSkipHeld) skipTimer.Stop();
    }

    internal void SetGamepadStatus(string value) { if (gamepadMode && IsGuideVisible) status.Text = value; }

    /// <summary>按键绑定只用于键盘输入判定；按钮文案固定为"跳过"（键名与手柄 Y 由使用指南说明）。</summary>
    internal void SetSkipHotkey(int key)
    {
        ResetSkipInputs();
        CancelSkipHold();
        skipHotkey = key;
        skip.Content = UiText.Get("跳过");
    }

    /// <summary>
    /// 资格由协调器按原生答复设置：只有"当前导航目标"的攻略才会打开跳过入口。
    /// 撤销资格必须同时清掉正在进行的按住，否则玩家会在资格消失后继续攒进度。
    ///
    /// <paramref name="reason"/> 由调用方给出，只在撤销时写进诊断。以前这里靠
    /// <see cref="System.Diagnostics.StackTrace"/> 现取调用方方法名，但异步方法上取到的常常是
    /// <c>MoveNext</c>／状态机类型，等于既付了取栈的代价又拿不到有用的名字。
    /// </summary>
    internal void SetSkipAvailability(bool available, string reason = "")
    {
        skipAvailable = available;
        if (!available) { ResetSkipInputs(); CancelSkipHold(); }
        skip.Visibility = available ? Visibility.Visible : Visibility.Collapsed;
        skip.IsEnabled = available && !skipping;
        // 撤销资格必须能追到调用方：实机出现过"资格成立后又被撤销、且没有任何诊断"的情况。
        if (!available && reason.Length > 0) SkipDiagnostic?.Invoke("revoked reason=" + reason);
        ReportSkipState(available ? "available" : "unavailable");
    }

    internal async Task SkipCurrentAsync()
    {
        if (!CanSkip || selected is not { } selection) return;
        long requestGeneration = generation;
        skipping = true;
        ResetSkipInputs();
        CancelSkipHold();
        skip.IsEnabled = false;
        try
        {
            if (!await skipRouteTarget(selection, requestGeneration) && IsCurrent(selection, requestGeneration))
                status.Text = UiText.Get("路线目标未跳过，请重试");
        }
        catch (Exception)
        {
            if (IsCurrent(selection, requestGeneration)) status.Text = UiText.Get("路线目标未跳过，请重试");
        }
        finally
        {
            if (IsCurrent(selection, requestGeneration)) { skipping = false; skip.IsEnabled = skipAvailable; }
        }
    }

    private bool IsGuideForeground() => GetForegroundWindow() == WinRT.Interop.WindowNative.GetWindowHandle(this);

    /// <summary>返回 true 表示这次按下属于跳过键并被消费。</summary>
    private bool RootKeyDown(int key)
    {
        // 图片键先判：Enter 开关大图、ESC 收起大图。规则全在纯函数里（见 GuidePictureKeys），
        // 这里不再加任何条件——外面多一个 `&&` 就等于绕开了那条用例。
        var picture = GuidePictureKeys.InGuide(key, imageVisible, enlarge.IsEnabled);
        if (picture == GuidePictureAction.OpenPicture) { _ = ShowEnlargedAsync(); return true; }
        if (picture == GuidePictureAction.ClosePicture) { CloseImageWindow(); return true; }
        if (gamepadMode && key is >= 195 and <= 218) return true;
        if (gamepadMode || skipHotkey == 0 || key != skipHotkey || !CanSkip) return false;
        // 自动重复的按下消息不算新的一次按住；但资格失效后的重复消息要能重新开始。
        // 这里不检查"攻略窗口是不是前台窗口"：玩家在游戏里长按这个键时窗口拿不到键盘焦点，
        // 按下/松开由原生钩子（攻略窗口可见且有一个前台窗口）转交过来，见 PressSkipHotkey。
        if (!keyboardSkipHandled)
        {
            keyboardSkipHandled = true;
            keyboardSkipHeld = true;
            ResolvePendingSkipInputs();
            keyboardSkipGesture.Begin(Environment.TickCount64, eligible: true);
            ShowSkipHold();
        }
        return true;
    }

    /// <summary>返回 true 表示这次抬起属于跳过键并被消费。</summary>
    private bool RootKeyUp(int key)
    {
        if (gamepadMode || skipHotkey == 0 || key != skipHotkey || !keyboardSkipHandled) return false;
        keyboardSkipHeld = false;
        keyboardSkipHandled = false;
        keyboardSkipGesture.Cancel();
        CancelSkipHoldIfIdle();
        return true;
    }

    /// <summary>
    /// 键盘通道独占地计时，满门槛提交一次。前台变化不再取消计时：这个通道的按下/松开已经由
    /// 原生钩子按"攻略窗口是否可见 + 有没有前台窗口"筛选过，窗口自己再查一次前台会把
    /// "游戏在前台、玩家在游戏里按键"这种正常情况直接判掉。
    /// </summary>
    private void TickSkipHold()
    {
        if (!CanSkip)
        { RevokeSkipHold(); ReportSkipState("revoked"); return; }
        ResolvePendingSkipInputs();
        if (!keyboardSkipHeld && gamepadSkipHoldAction is null)
        { CancelSkipHold(); ReportSkipState("idle"); return; }
        var now = Environment.TickCount64;
        var keyboard = 0.0;
        var keyboardDone = false;
        if (keyboardSkipHeld) keyboard = keyboardSkipGesture.Update(now, eligible: true, out keyboardDone);
        if (keyboardDone)
        {
            ResetSkipInputs();
            CancelSkipHold();
            // 手柄那一路的进度由输入服务推进；这次提交已经用完它，留着会让计时器一直空转。
            gamepadSkipHoldAction = null;
            _ = SkipCurrentAsync();
            return;
        }
        if (keyboard > 0 && gamepadSkipHoldAction is null)
        {
            skipHold.Value = keyboard;
            skipHold.Visibility = Visibility.Visible;
        }
    }

    private void ShowSkipHold()
    {
        skipHold.Value = 0;
        skipHold.Visibility = Visibility.Visible;
        skipTimer.Start();
    }

    /// <summary>资格消失：取消这一次按住，但手还按着就标记成"挂起"。</summary>
    private void RevokeSkipHold()
    {
        if (keyboardSkipHeld) { keyboardSkipGesture.Cancel(); pendingKeyboardSkip = true; }
        gamepadSkipHoldAction = null;
        skipTimer.Stop();
        skipHold.Value = 0;
        skipHold.Visibility = Visibility.Collapsed;
    }

    /// <summary>把挂起的通道重新起算，保证 600 毫秒只统计"资格有效"的时间。</summary>
    private void ResolvePendingSkipInputs()
    {
        if (pendingKeyboardSkip) { pendingKeyboardSkip = false; keyboardSkipGesture.Begin(Environment.TickCount64, eligible: keyboardSkipHeld); }
    }

    /// <summary>放弃正在进行的按住，但保留"手还按着"的通道状态（资格恢复后可以接着计时）。</summary>
    private void CancelSkipHold()
    {
        keyboardSkipGesture.Cancel();
        pendingKeyboardSkip = false;
        gamepadSkipHoldAction = null;
        skipTimer.Stop();
        skipHold.Value = 0;
        skipHold.Visibility = Visibility.Collapsed;
    }

    /// <summary>松开跳过键时调用：键盘通道已经结束就收起进度。</summary>
    private void CancelSkipHoldIfIdle()
    {
        if (keyboardSkipHeld) return;
        CancelSkipHold();
    }

    private void ResetSkipInputs()
    {
        keyboardSkipHeld = keyboardSkipHandled = false;
        pendingKeyboardSkip = false;
        keyboardSkipGesture.Cancel();
    }

    /// <summary>只在状态串变化时上报一次，避免 30 毫秒一次的计时器刷爆诊断日志。</summary>
    private void ReportSkipState(string stage)
    {
        if (SkipDiagnostic is not { } report) return;
        var state = $"{stage}|avail={skipAvailable}|visible={IsGuideVisible}|image={imageVisible}|" +
            $"fg={IsGuideForeground()}|kb={keyboardSkipHeld}|gs={gamepadSkipHoldAction}";
        if (state == lastSkipDiagnostic) return;
        lastSkipDiagnostic = state;
        report(state);
    }

    internal void CloseGamepadImage() => HideImageDialog();

    internal void HandleGamepadViewAction(GamepadAction action)
    {
        if (!gamepadMode || !IsGuideVisible) return;
        // X opens the enlarged picture; the triggers zoom it; the sticks and D-pad pan.
        if (action == GamepadAction.ExpandImage)
        {
            if (!imageVisible && enlarge.IsEnabled) _ = ShowEnlargedAsync();
            return;
        }
        if (action == GamepadAction.ZoomIn) { imageWindow?.ChangeZoom(1.4); return; }
        if (action == GamepadAction.ZoomOut) { imageWindow?.ChangeZoom(1 / 1.4); return; }
        var target = imageWindow?.View ?? contentScroll;
        double dx = action == GamepadAction.ScrollLeft ? -80 : action == GamepadAction.ScrollRight ? 80 : 0;
        double dy = action is GamepadAction.ScrollUp or GamepadAction.Up ? -90 : action is GamepadAction.ScrollDown or GamepadAction.Down ? 90 : 0;
        if (dx != 0 || dy != 0) target.ChangeView(Math.Clamp(target.HorizontalOffset + dx, 0, target.ScrollableWidth),
            Math.Clamp(target.VerticalOffset + dy, 0, target.ScrollableHeight), null, true);
    }

    internal Task CompleteCurrentAsync() => SaveCompletionAsync(selected?.Completed != true);

    private async Task SaveCompletionAsync(bool target)
    {
        if (!IsGuideVisible || selected is not { } selection || completing) return;
        long requestGeneration = generation;
        completing = true;
        UpdateCompletionButton();
        try
        {
            bool accepted = await setCompletion(selection, target, requestGeneration);
            if (!IsCurrent(selection, requestGeneration)) return;
            if (accepted) { selected = selected! with { Completed = target }; status.Text = target ? UiText.Get("已标记完成") : UiText.Get("已撤销完成"); }
            else status.Text = UiText.Get("完成状态未保存，请重试");
        }
        catch (Exception)
        {
            if (IsCurrent(selection, requestGeneration))
                status.Text = UiText.Get("完成状态未保存，请重试");
        }
        finally { if (IsCurrent(selection, requestGeneration)) { completing = false; UpdateCompletionButton(); } }
    }

    private async Task OpenLinkAsync(string? url)
    {
        if (!MarkerDetailService.TryGetExternalUri(url, out var uri)) return;
        try { if (!await Launcher.LaunchUriAsync(uri)) status.Text = UiText.Get("无法打开链接"); }
        catch (Exception) { if (!IsClosed) status.Text = UiText.Get("无法打开链接"); }
    }

    private void UpdateCompletionButton()
    {
        bool undo = selected?.Completed == true;
        completion.Background = undo ? GamepadWindowChrome.Brush("IMaoRaisedSurfaceBrush", 0x171F2E)
            : GamepadWindowChrome.Brush("IMaoAccentBrush", 0xE5C17B);
        completion.Foreground = undo ? GamepadWindowChrome.Brush("IMaoTextBrush", 0xF2EFE9)
            : new SolidColorBrush(ColorHelper.FromArgb(255,29,25,20));
        completion.Content = completing ? UiText.Get("正在保存…") : selected?.Completed == true ? UiText.Get("已完成 · 撤销标记") : UiText.Get("标记完成");
        completion.IsEnabled = selected is not null && !completing;
    }

    private static string LayerText(MarkerDetail detail)
    {
        // Prefer the name the game itself uses ("雾隐阁·下层"): the panel used to say "第 N 层",
        // which reads like an independent fact but is derived from the same level field as the
        // map badge, and that made a wrong upstream floor look like a contradiction.
        string name = Services.LayerFloorNames.NameFor(detail.Level);
        if (name.Length > 0) return UiText.Format($"分层区域 · {name}");
        // Official compound values such as -2/16 contain an internal group ID, not a display label.
        string value = detail.Level.Split('/')[0];
        if (int.TryParse(value, out int level) && level is >= -20 and <= 20 && level != 0)
            return UiText.Format($"分层区域 · 第 {Math.Abs(level)} 层");
        return !string.IsNullOrWhiteSpace(detail.FloorId) || !string.IsNullOrWhiteSpace(value) && value != "0" ? UiText.Get("分层区域") : string.Empty;
    }

    private bool IsCurrent(MarkerSelection selection, CancellationToken token) => !IsClosed && !token.IsCancellationRequested &&
        selected?.PointId == selection.PointId && selected?.StateId == selection.StateId && selected?.ProfileId == selection.ProfileId;

    private bool IsCurrent(MarkerSelection selection, long selectionGeneration) => !IsClosed && IsGuideVisible &&
        generation == selectionGeneration && selected?.PointId == selection.PointId &&
        selected?.StateId == selection.StateId && selected?.ProfileId == selection.ProfileId;

    internal void UpdateLayout(RectInt32? gameBounds, int percent)
    {
        bool changed = !Nullable.Equals(lastGameBounds, gameBounds) || scalePercent != percent ||
            layoutDpi != GetDpiForWindow(WinRT.Interop.WindowNative.GetWindowHandle(this));
        lastGameBounds = gameBounds; scalePercent = percent;
        if (changed && selected is { } selection && IsGuideVisible) PlaceAtGameLeft(selection, gameBounds);
    }

    internal void SetScalePercent(int percent) => UpdateLayout(lastGameBounds, percent);

    private void PlaceAtGameLeft(MarkerSelection selection, RectInt32? gameBounds)
    {
        int x = double.IsFinite(selection.ScreenX) ? (int)Math.Clamp(selection.ScreenX, -100000, 100000) : 0;
        int y = double.IsFinite(selection.ScreenY) ? (int)Math.Clamp(selection.ScreenY, -100000, 100000) : 0;
        var area = gameBounds is { } game ? DisplayArea.GetFromRect(game, DisplayAreaFallback.Nearest).WorkArea :
            DisplayArea.GetFromPoint(new PointInt32(x, y), DisplayAreaFallback.Nearest).WorkArea;
        var targetArea = gameBounds ?? area;
        // Move to the target monitor before asking Windows for its effective DPI.
        AppWindow.Move(new PointInt32(Math.Max(targetArea.X, area.X), Math.Max(targetArea.Y, area.Y)));
        layoutDpi = GetDpiForWindow(WinRT.Interop.WindowNative.GetWindowHandle(this));
        double scale = OverlayUiScale.Effective(layoutDpi, targetArea.Width, targetArea.Height, scalePercent);
        scaleHost.SetScale(scale);
        var placement = GuidePlacement.Calculate(targetArea, area, scale);
        AppWindow.MoveAndResize(placement);
    }

    [DllImport("user32.dll")]
    private static extern uint GetDpiForWindow(IntPtr window);
    [DllImport("user32.dll")]
    private static extern IntPtr GetForegroundWindow();
    private delegate IntPtr SubclassProcedure(IntPtr window, uint message, IntPtr wParam, IntPtr lParam, nuint id, nuint data);
    private IntPtr HandleNonClientMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam, nuint id, nuint data) =>
        message == 0x0083 ? IntPtr.Zero : DefSubclassProc(window, message, wParam, lParam); // WM_NCCALCSIZE
    [DllImport("comctl32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetWindowSubclass(IntPtr window, SubclassProcedure procedure, nuint id, nuint data);
    [DllImport("comctl32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool RemoveWindowSubclass(IntPtr window, SubclassProcedure procedure, nuint id);
    [DllImport("comctl32.dll")]
    private static extern IntPtr DefSubclassProc(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetWindowPos(IntPtr window, IntPtr insertAfter, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll")]
    private static extern bool ReleaseCapture();
    [DllImport("user32.dll")]
    private static extern IntPtr SendMessageW(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    /// <summary>SW_SHOWNOACTIVATE：显示但不激活。手柄呼出攻略时前台必须留在游戏上。</summary>
    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool ShowWindow(IntPtr window, int command);

    private void CancelLoads()
    {
        CancelNext();
        CancelOriginal();
        pictureCancellation?.Cancel();
        pictureCancellation?.Dispose();
        pictureCancellation = null;
        selectionCancellation?.Cancel();
        selectionCancellation?.Dispose();
        selectionCancellation = null;
        refresh.IsEnabled = true;
    }
}
