using IMao_WinUI.Core.Helpers;
using IMao_WinUI.Models;
using IMao_WinUI.Services;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.Graphics;

namespace IMao_WinUI.Views;

/// <summary>
/// The enlarged guide picture. It is a window of its own rather than a dialog inside the
/// guide because a dialog is clipped to the guide's frame — which is exactly the size the
/// picture needed to escape. This one takes half of the work area, centred, always on top.
/// It is created once and hidden between uses, so opening and closing never flickers.
/// </summary>
public sealed class GuideImageWindow : Window
{
    private readonly ScrollViewer scroll;
    private readonly Image picture;
    private readonly TextBlock title;
    private readonly TextBlock hint;
    private readonly TextBlock status;
    private readonly GamepadWindowChrome chrome;
    private bool closed;
    private Windows.Foundation.Point? dragStart;

    internal ScrollViewer View => scroll;
    internal nint Handle => WinRT.Interop.WindowNative.GetWindowHandle(this);
    internal string HeaderText => title.Text;
    internal string StatusText => status.Text;
    internal bool IsPictureVisible => !closed && AppWindow.IsVisible;
    /// <summary>Raised when the player closes the picture from its own chrome, with Enter or with Esc.</summary>
    internal Action? Dismissed { get; set; }

    public GuideImageWindow()
    {
        Title = UiText.Get("攻略图片 · IMao");
        var root = new Grid { Padding = new Thickness(16), RowSpacing = 10 };
        GamepadWindowChrome.ApplyTheme(root);
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star) });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

        title = new TextBlock { FontSize = 17, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
            Foreground = GamepadWindowChrome.Brush("IMaoTextBrush", 0xE7F0F7), VerticalAlignment = VerticalAlignment.Center };
        root.Children.Add(GamepadWindowChrome.Header(this, title, CloseFromChromeAsync, UiText.Get("关闭大图")));

        picture = new Image { Stretch = Stretch.Uniform, HorizontalAlignment = HorizontalAlignment.Center };
        scroll = new ScrollViewer
        {
            Content = picture,
            ZoomMode = ZoomMode.Enabled,
            MinZoomFactor = 1,
            MaxZoomFactor = 6,
            HorizontalScrollMode = ScrollMode.Enabled,
            VerticalScrollMode = ScrollMode.Enabled,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Hidden,
            VerticalScrollBarVisibility = ScrollBarVisibility.Hidden,
            HorizontalContentAlignment = HorizontalAlignment.Center,
            VerticalContentAlignment = VerticalAlignment.Center,
        };
        // AppWindow coordinates are physical pixels. Size the content only from
        // the measured XAML viewport (DIPs), including after a DPI or footer change.
        scroll.SizeChanged += (_, _) => FitToViewport();
        picture.PointerWheelChanged += (_, e) =>
        {
            var delta = e.GetCurrentPoint(picture).Properties.MouseWheelDelta;
            if (delta == 0) return;
            ChangeZoom(Math.Pow(1.2, delta / 120.0));
            e.Handled = true;
        };
        picture.PointerPressed += (_, e) =>
        {
            var point = e.GetCurrentPoint(scroll);
            if (scroll.ZoomFactor <= 1 || !point.Properties.IsLeftButtonPressed || !picture.CapturePointer(e.Pointer)) return;
            dragStart = point.Position;
            e.Handled = true;
        };
        picture.PointerMoved += (_, e) =>
        {
            if (dragStart is not { } from) return;
            var to = e.GetCurrentPoint(scroll).Position;
            scroll.ChangeView(Math.Clamp(scroll.HorizontalOffset + from.X - to.X, 0, scroll.ScrollableWidth),
                Math.Clamp(scroll.VerticalOffset + from.Y - to.Y, 0, scroll.ScrollableHeight), null, true);
            dragStart = to;
            e.Handled = true;
        };
        picture.PointerReleased += (_, e) => picture.ReleasePointerCapture(e.Pointer);
        picture.PointerCaptureLost += (_, _) => dragStart = null;
        Grid.SetRow(scroll, 1);
        root.Children.Add(scroll);

        hint = new TextBlock { FontSize = 12, Opacity = 0.75, TextWrapping = TextWrapping.Wrap,
            Foreground = GamepadWindowChrome.Brush("IMaoSecondaryTextBrush", 0x9DACBD) };
        status = new TextBlock { FontSize = 12, MinHeight = 18, Opacity = 0.8, TextWrapping = TextWrapping.Wrap,
            Foreground = GamepadWindowChrome.Brush("IMaoSecondaryTextBrush", 0x9DACBD) };
        var footer = new StackPanel { Spacing = 4 };
        footer.Children.Add(hint);
        footer.Children.Add(status);
        Grid.SetRow(footer, 2);
        root.Children.Add(footer);

        Content = root;
        root.PreviewKeyDown += (_, e) => { if (PressKey((int)e.Key)) e.Handled = true; };
        chrome = new GamepadWindowChrome(this);
        AppWindow.Resize(new SizeInt32(960, 720));
        Closed += (_, _) => { closed = true; chrome.Dispose(); };
    }

    /// <summary>
    /// 大图窗口自己的按键入口：**Enter 与 ESC 都收起大图**，规则本身在纯函数
    /// <see cref="GuidePictureKeys.InPicture"/> 里（窗口的 PreviewKeyDown 与用例都走这里，
    /// 外面不允许再加条件）。返回 true 表示这个键被消费、不再传给别的控件。
    /// </summary>
    internal bool PressKey(int key)
    {
        if (GuidePictureKeys.InPicture(key) != GuidePictureAction.ClosePicture) return false;
        _ = CloseFromChromeAsync();
        return true;
    }

    /// <summary>
    /// Shows one picture. <paramref name="gameBounds"/> is the game's client rectangle when
    /// the core knows it, so the picture lands on the monitor the player is looking at.
    /// </summary>
    internal void ShowImage(BitmapImage bitmap, bool thumbnail, string header, RectInt32? gameBounds, bool gamepad, uint dpi)
    {
        if (closed) return;
        title.Text = header;
        status.Text = thumbnail ? UiText.Get("正在加载图片…") : string.Empty;
        hint.Text = gamepad
            ? UiText.Get("LT 缩小 · RT 放大 · 右摇杆/方向键平移 · B 返回攻略")
            : UiText.Get("滚轮缩放 · 拖动平移 · Enter / Esc 关闭大图");
        var workArea = gameBounds is { } game
            ? DisplayArea.GetFromRect(game, DisplayAreaFallback.Nearest).WorkArea
            : DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Nearest).WorkArea;
        // Choose the outer frame once. A full-resolution download or page turn
        // only changes the content inside it.
        var scale = dpi == 0 ? 1.0 : dpi / 96.0;
        var layout = GuidePlacement.PictureFrame(gameBounds, workArea, bitmap.PixelWidth, bitmap.PixelHeight,
            (int)Math.Round(32 * scale), (int)Math.Round(132 * scale));
        AppWindow.MoveAndResize(layout.Window);
        SetSource(thumbnail ? null : bitmap);
        Activate();
    }

    internal void SetStatus(string value) => status.Text = value;
    internal void SetTitle(string value) => title.Text = value;

    internal void SetSource(BitmapImage? source)
    {
        dragStart = null;
        picture.ReleasePointerCaptures();
        scroll.ChangeView(0, 0, 1f, true);
        picture.Source = source;
        FitToViewport();
    }

    private void FitToViewport()
    {
        if (closed || picture.Source is not BitmapImage bitmap || scroll.ActualWidth <= 0 || scroll.ActualHeight <= 0) return;
        var fit = GuidePlacement.FitInViewport(scroll.ActualWidth, scroll.ActualHeight, bitmap.PixelWidth, bitmap.PixelHeight);
        picture.Width = fit.Width;
        picture.Height = fit.Height;
    }

    internal void ChangeZoom(double factor)
    {
        if (closed || scroll.ZoomFactor <= 0) return;
        var scale = (float)Math.Clamp(scroll.ZoomFactor * factor, 1, 6);
        if (scale == 1) scroll.ChangeView(0, 0, 1, true);
        else scroll.ChangeView(null, null, scale, true);
    }

    internal void HideImage()
    {
        if (closed) return;
        AppWindow.Hide();
        SetSource(null);
    }

    private Task CloseFromChromeAsync()
    {
        HideImage();
        Dismissed?.Invoke();
        return Task.CompletedTask;
    }
}
