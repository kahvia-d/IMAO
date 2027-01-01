using System.Runtime.InteropServices;

namespace IMao_WinUI.Services;

// 始终保持底层 HWND 尺寸稳定，通过 SetWindowRgn 区域裁切驱动展开/收起与切签高度过渡：
// 避免动画期间反复重建显存纹理与文案重排闪烁，并配合 Win11 DONOTROUND + COLOR_NONE 彻底消除透明残影框。
internal static class GamePanelMotion
{
    internal static bool Conceal(nint window) =>
        Transfer(window, CreateRectRgn(0, 0, 0, 0), false);

    // 静止态应用与黑曜石自绘边界严丝合缝的微倒角区域（默认 4px）。
    internal static bool ApplyRestRegion(nint window, int width, int height, int radius, bool redraw = true)
    {
        if (window == 0 || width < 1 || height < 1) return false;
        int r = Math.Clamp(radius, 0, Math.Min(width, height) / 2);
        nint region = r > 0
            ? CreateRoundRectRgn(0, 0, width + 1, height + 1, r * 2, r * 2)
            : CreateRectRgn(0, 0, width, height);
        return Transfer(window, region, redraw);
    }

    // 工具台展开/收起帧：宽度与高度同步采用顺滑曲线，圆角从底部圆钮自然过渡至黑曜石微倒角。
    internal static bool ShowFrame(nint window, int width, int height, int diameter, double progress,
        int offsetX = 0, int offsetY = 0, int restRadius = 0)
    {
        if (window == 0 || width < 1 || height < 1) return false;
        if (progress >= 1)
        {
            int r = Math.Clamp(restRadius, 0, Math.Min(width, height) / 2);
            if (offsetX == 0 && offsetY == 0)
                return r > 0 ? ApplyRestRegion(window, width, height, r) : SetWindowRgn(window, 0, true) != 0;
            nint full = r > 0
                ? CreateRoundRectRgn(offsetX, offsetY, offsetX + width + 1, offsetY + height + 1, r * 2, r * 2)
                : CreateRectRgn(offsetX, offsetY, offsetX + width, offsetY + height);
            return Transfer(window, full, true);
        }
        double p = Math.Clamp(progress, 0, 1);
        int d = Math.Clamp(diameter, 1, Math.Min(width, height));
        // 宽度略先舒展、高度紧随展开，呈现饱满自然的卡片浮出节奏。
        double wp = 1 - Math.Pow(1 - p, 1.85);
        double hp = 1 - Math.Pow(1 - p, 1.35);
        int w = d + (int)Math.Round((width - d) * wp);
        int h = d + (int)Math.Round((height - d) * hp);
        int left = offsetX + (width - w) / 2, bottom = offsetY + height;
        int endCorner = restRadius > 0 ? restRadius * 2 : Math.Max(2, (int)Math.Round(d * 0.25));
        int corner = Math.Max(endCorner, (int)Math.Round(d + (endCorner - d) * p));
        return Transfer(window, CreateRoundRectRgn(left, bottom - h, left + w + 1, bottom + 1, corner, corner), true);
    }

    // 切签高度平滑过渡帧：贴紧底边锚点上下伸缩，redraw=false 配合调用方紧随的 RedrawWindow(RDW_UPDATENOW)
    // 做到单帧原子提交，彻底杜绝顶栏与裁切区错帧闪失。
    internal static bool MorphHeightFrame(nint window, int width, int backingHeight, int visibleHeight, int radius, bool redraw = true)
    {
        if (window == 0 || width < 1 || backingHeight < 1) return false;
        int vh = Math.Clamp(visibleHeight, 1, backingHeight);
        int top = backingHeight - vh;
        int r = Math.Clamp(radius, 0, Math.Min(width, vh) / 2);
        nint region = r > 0
            ? CreateRoundRectRgn(0, top, width + 1, backingHeight + 1, r * 2, r * 2)
            : CreateRectRgn(0, top, width, backingHeight);
        return Transfer(window, region, redraw);
    }

    private static bool Transfer(nint window, nint region, bool redraw)
    {
        if (region == 0) return false;
        // 仅在 SetWindowRgn 成功后将句柄所有权移交 USER，失败立即释放防止 GDI 泄漏。
        if (SetWindowRgn(window, region, redraw) != 0) return true;
        DeleteObject(region);
        return false;
    }

    [DllImport("user32.dll")] private static extern int SetWindowRgn(nint window, nint region, bool redraw);
    [DllImport("gdi32.dll")] private static extern nint CreateRectRgn(int left, int top, int right, int bottom);
    [DllImport("gdi32.dll")] private static extern nint CreateRoundRectRgn(int left, int top, int right, int bottom, int x, int y);
    [DllImport("gdi32.dll")] private static extern bool DeleteObject(nint handle);
}
