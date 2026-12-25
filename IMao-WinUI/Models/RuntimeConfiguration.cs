using IMao_WinUI.Core.Helpers;
namespace IMao_WinUI.Models;

public sealed record RuntimeConfiguration
{
    // 坐标识别模式：0 = 默认通用（原生高清），1 = 云游戏增强（低码率压缩画面）。
    public int OcrProfile { get; init; } = 0;
    // Bumped when a stored default changes meaning, or when a new setting is introduced whose default a
    // stored file could not have chosen. Version 2 promoted the capture method; version 3 promoted the
    // overlay presentation to DirectComposition; version 4 takes that promotion back, because the
    // measurement behind it does not describe the presentation that shipped. Version 5 introduces the
    // guide skip key: a file written before it has no such field, so the default (G) is ours rather than
    // the player's and may be dropped when it collides with a binding they did choose. A file written
    // before a bump carries a value that was never a deliberate choice, so the store migrates it once
    // and a player who changes the setting afterwards is recorded with the current version and never
    // migrated again.
    // 版本 7 将性能与刷新档位精简为三档（0 = 流畅优先，1 = 均衡默认，2 = 自定义）；
    // 旧 v6 的低占用（2）迁移到均衡（1），旧 v6 的自定义（3）迁移到自定义（2）。
    // 版本 8 将默认叠加层呈现方式切换为 DirectComposition（1），并保留自动回退与手动切回分层窗口（0）。
    public const int CurrentSchemaVersion = 8;
    public int ConfigVersion { get; init; } = CurrentSchemaVersion;

    // 1 = Windows Graphics Capture: it never asks the game window to render into a device context, and
    // startup falls back to BitBlt (0) on its own when it cannot produce a first frame.
    public int CaptureWay { get; init; } = 1;
    // 叠加层呈现方式：0 = 分层窗口（兼容），1 = DirectComposition（默认，帧节奏更稳且失败时自动回退分层窗口）。
    public int OverlayPresentMode { get; init; } = 1;
    // 性能与刷新档位：0 = 流畅优先，1 = 均衡（默认），2 = 自定义。
    public int PerformanceProfile { get; init; } = 1;
    // 自定义档位下的采集帧率上限（FPS，5–60）。
    public int CaptureMaxFps { get; init; } = 20;
    // 自定义档位下的坐标 OCR 识别间隔（毫秒，50–1000）。
    public int OcrUpdateCycle { get; init; } = 150;
    public int MapUpdateCycle { get; init; } = 80;
    public int MinMapUpdateCycle { get; init; } = 80;
    public bool MapEnabled { get; init; } = true;
    public bool MinMapEnabled { get; init; } = true;
    public bool SavedPointsEnabled { get; init; } = true;
    public bool StatusBarEnabled { get; init; } = true;
    // The bar the big map gets, kept apart from the one above so the player can have either, both or
    // neither. The bar everywhere else - startup and the transitions included - is the one above.
    public bool MapStatusBarEnabled { get; init; } = true;
    // The minimal overlay has no bar, only a ball at the minimap's corner. Off by default: the minimal
    // style is meant to show the markers and nothing else unless the player asks for the state to be
    // visible in game.
    public bool StatusBallEnabled { get; init; }
    // 0 关闭，1 仅箭头，2 仅锚点，3 同时显示，4 混合显示。与原生 DirectionHud::Mode 一致。
    public int DirectionMode { get; init; }
    public bool AutoReplanEnabled { get; init; }
    public bool GapFillModeEnabled { get; init; }
    public int NearestCompletionKey { get; init; } = 90;
    public int ManualRouteKey { get; init; } = 81;
    public int CurrentTargetGuideKey { get; init; } = 119;
    // 攻略窗口内长按跳过当前导航目标（手柄对应长按 Y）。原生不做按键处理，只保存绑定、
    // 做冲突校验并同步给攻略窗口。
    public int GuideSkipKey { get; init; } = 71;
    public int GuidePreviousImageKey { get; init; } = 33;
    public int GuideNextImageKey { get; init; } = 34;
    // 工具总开关（手柄 LB+按下RS 是固定和弦，这是键盘那一半，默认 F9）。
    public int ToggleEnabledKey { get; init; } = 120;
    public bool GamepadEnabled { get; init; }
    public int GamepadControllerIndex { get; init; } = -1;
    public string GamepadDeviceId { get; init; } = "";
    public GamepadButtonLayout GamepadButtonLayout { get; init; } = GamepadButtonLayout.Auto;
    public GamepadButtons GamepadEntryButton { get; init; } = GamepadButtons.LB;
    // How far from the player arrow (in minimap screen pixels) the completion key and
    // the guide key look for the nearest point they act on. 15 is what the tool always
    // used; the two keys are measured separately because they do different things.
    public int CompletionRangePixels { get; init; } = 15;
    public int GuideRangePixels { get; init; } = 15;
    // How far from the player arrow a route target counts as reached by the farming mode
    // ("刷怪采集"). Deliberately wider than the two ranges above: a monster camp or a herb
    // cluster is several icons wide, and the mode is meant to mark the whole cluster as the
    // player arrives. Same unit, so the player tunes it the same way.
    public int FarmRangePixels { get; init; } = 30;
    public int MinimapStatusScalePercent { get; init; } = 100;
    public int MapStatusScalePercent { get; init; } = 100;
    public int ToolsScalePercent { get; init; } = 100;
    public int GuideScalePercent { get; init; } = 100;
    public int HintScalePercent { get; init; } = 100;
    public int MapMarkerScalePercent { get; init; } = 100;
    public int MinimapMarkerScalePercent { get; init; } = 100;
    public int HandPaletteScalePercent { get; init; } = 100;
    public int HandNodeScalePercent { get; init; } = 100;
    public int StatusBallScalePercent { get; init; } = 100;

    public int MarkerMergeOverlapPercent { get; init; } = 50;

    /// <summary>
    /// 参与冲突校验的全部快捷键。校验、界面保存与"新增绑定"的迁移都读这一份列表，
    /// 以后再加绑定就只改这里一处（旧写法在校验与设置页各抄一遍字段名）。
    /// </summary>
    public static int[] HotkeyFields(RuntimeConfiguration value) => new[]
    {
        value.NearestCompletionKey, value.ManualRouteKey, value.CurrentTargetGuideKey, value.GuideSkipKey,
        value.GuidePreviousImageKey, value.GuideNextImageKey, value.ToggleEnabledKey
    };

    public void Validate()
    {
        if (DirectionMode is < 0 or > 4) throw new ArgumentException(UiText.Get("请选择有效的导航提示方式。"));
        if (MinimapStatusScalePercent is < 50 or > 200) throw new ArgumentException(UiText.Get("MinimapStatus 缩放倍率必须在 50–200% 之间"));
        if (MapStatusScalePercent is < 50 or > 200) throw new ArgumentException(UiText.Get("MapStatus 缩放倍率必须在 50–200% 之间"));
        if (ToolsScalePercent is < 50 or > 200) throw new ArgumentException(UiText.Get("Tools 缩放倍率必须在 50–200% 之间"));
        if (GuideScalePercent is < 50 or > 200) throw new ArgumentException(UiText.Get("Guide 缩放倍率必须在 50–200% 之间"));
        if (HintScalePercent is < 50 or > 200) throw new ArgumentException(UiText.Get("Hint 缩放倍率必须在 50–200% 之间"));
        if (MapMarkerScalePercent is < 50 or > 200) throw new ArgumentException(UiText.Get("MapMarker 缩放倍率必须在 50–200% 之间"));
        if (MinimapMarkerScalePercent is < 50 or > 200) throw new ArgumentException(UiText.Get("MinimapMarker 缩放倍率必须在 50–200% 之间"));
        if (HandPaletteScalePercent is < 50 or > 200) throw new ArgumentException(UiText.Get("HandPalette 缩放倍率必须在 50–200% 之间"));
        if (HandNodeScalePercent is < 50 or > 200) throw new ArgumentException(UiText.Get("HandNode 缩放倍率必须在 50–200% 之间"));
        if (StatusBallScalePercent is < 50 or > 200) throw new ArgumentException(UiText.Get("StatusBall 缩放倍率必须在 50–200% 之间"));
        if (MarkerMergeOverlapPercent is < 1 or > 100)
            throw new ArgumentException(UiText.Get("图标合并重叠阈值必须在 1–100 之间"));
        if (CaptureWay is < 0 or > 1) throw new ArgumentException(UiText.Get("截图方式无效"));
        if (OverlayPresentMode is < 0 or > 1) throw new ArgumentException(UiText.Get("叠加层呈现方式无效"));
        if (OcrProfile is < 0 or > 1) throw new ArgumentException(UiText.Get("坐标识别模式无效"));
        if (PerformanceProfile is < 0 or > 2) throw new ArgumentException(UiText.Get("性能与刷新档位无效"));
        if (CaptureMaxFps is < 5 or > 60) throw new ArgumentException(UiText.Get("采集帧率上限必须在 5–60 FPS 之间"));
        if (OcrUpdateCycle is < 50 or > 1000) throw new ArgumentException(UiText.Get("坐标 OCR 识别间隔必须在 50–1000 毫秒之间"));
        if (MapUpdateCycle is < 16 or > 1000 || MinMapUpdateCycle is < 16 or > 1000)
            throw new ArgumentException(UiText.Get("刷新间隔必须在 16–1000 毫秒之间"));
        if (GamepadDeviceId is null || GamepadDeviceId.Length > 1024 || !Enum.IsDefined(GamepadButtonLayout))
            throw new ArgumentException(UiText.Get("手柄设备或提示布局无效"));
        if (GamepadControllerIndex is < -1 or > 3)
            throw new ArgumentException(UiText.Get("手柄编号必须为自动选择或 1–4"));
        if (CompletionRangePixels is < 5 or > 120 || GuideRangePixels is < 5 or > 120 || FarmRangePixels is < 5 or > 120)
            throw new ArgumentException(UiText.Get("触发范围必须在 5–120 像素之间"));
        if (GamepadEntryButton is not (GamepadButtons.LB or GamepadButtons.RB))
            throw new ArgumentException(UiText.Get("手柄助手入口仅支持 LB 或 RB"));
        var keys = HotkeyFields(this);
        if (keys.Any(key => !IsSupportedHotkey(key)))
            throw new ArgumentException(UiText.Get("快捷键支持字母、数字、F1–F12、PageUp、PageDown 或禁用；M 用于地图状态辅助，F10 用于诊断截图，不能分配。"));
        var enabledKeys = keys.Where(key => key != 0).ToArray();
        if (enabledKeys.Distinct().Count() != enabledKeys.Length)
            throw new ArgumentException(UiText.Get("启用的快捷键不能重复，请为每项功能选择不同按键。"));
    }

    public static bool IsSupportedHotkey(int key) => key is 0 or 33 or 34 || key is >= 48 and <= 57 ||
        (key is >= 65 and <= 90 && key != 77) || (key is >= 112 and <= 123 && key != 121);

    public static string HotkeyName(int key) => key switch
    {
        0 => UiText.Get("已禁用"),
        33 => "PageUp",
        34 => "PageDown",
        >= 48 and <= 57 or >= 65 and <= 90 => ((char)key).ToString(),
        >= 112 and <= 123 => "F" + (key - 111),
        _ => UiText.Get("未知按键")
    };

    /// <summary>
    /// 返回当前档位在界面上展示的生效摘要说明，便于玩家直观理解各场景的实际采集与识别频率。
    /// </summary>
    public string DescribePerformanceProfile() => PerformanceProfile switch
    {
        0 => UiText.Get("大地图 60 fps（4K 30 fps，拖动校准 400 ms）· 小地图 30 fps（校准 200 ms，OCR 100 ms）"),
        1 => UiText.Get("大地图 30 fps（4K 20 fps，拖动校准 500 ms）· 小地图 20 fps（校准 250 ms，OCR 150 ms）"),
        _ => UiText.Format($"自定义：像素粘合上限 {CaptureMaxFps} fps · 大地图前台 {MapUpdateCycle} ms · 小地图校准 {MinMapUpdateCycle} ms · OCR {OcrUpdateCycle} ms")
    };

    internal Dictionary<string, object?> ToPayload() => new()
    {
        ["minimapStatusScalePercent"] = MinimapStatusScalePercent,
        ["mapStatusScalePercent"] = MapStatusScalePercent,
        ["toolsScalePercent"] = ToolsScalePercent,
        ["guideScalePercent"] = GuideScalePercent,
        ["hintScalePercent"] = HintScalePercent,
        ["mapMarkerScalePercent"] = MapMarkerScalePercent,
        ["minimapMarkerScalePercent"] = MinimapMarkerScalePercent,
        ["handPaletteScalePercent"] = HandPaletteScalePercent,
        ["handNodeScalePercent"] = HandNodeScalePercent,
        ["statusBallScalePercent"] = StatusBallScalePercent,
        ["captureWay"] = CaptureWay, ["overlayPresentMode"] = OverlayPresentMode,
        ["performanceProfile"] = PerformanceProfile,
        ["captureMaxFps"] = CaptureMaxFps,
        ["ocrUpdateCycle"] = OcrUpdateCycle,
        ["mapUpdateCycle"] = MapUpdateCycle,
        ["minMapUpdateCycle"] = MinMapUpdateCycle, ["mapEnabled"] = MapEnabled,
        ["minMapEnabled"] = MinMapEnabled, ["savedPointsEnabled"] = SavedPointsEnabled,
        ["statusBarEnabled"] = StatusBarEnabled, ["mapStatusBarEnabled"] = MapStatusBarEnabled,
        ["statusBallEnabled"] = StatusBallEnabled,
        ["directionMode"] = DirectionMode,
        ["autoReplanEnabled"] = AutoReplanEnabled,
        ["gapFillModeEnabled"] = GapFillModeEnabled,
        ["nearestCompletionKey"] = NearestCompletionKey,
        ["manualRouteKey"] = ManualRouteKey, ["currentTargetGuideKey"] = CurrentTargetGuideKey,
        ["guideSkipKey"] = GuideSkipKey,
        ["guidePreviousImageKey"] = GuidePreviousImageKey, ["guideNextImageKey"] = GuideNextImageKey,
        ["toggleEnabledKey"] = ToggleEnabledKey,
        ["completionRangePixels"] = CompletionRangePixels, ["guideRangePixels"] = GuideRangePixels,
        ["farmRangePixels"] = FarmRangePixels,
        ["markerMergeOverlapPercent"] = MarkerMergeOverlapPercent
    };
}
