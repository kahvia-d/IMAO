using IMao_WinUI.Core.Helpers;
#nullable enable
using IMao_WinUI.Models;
namespace IMao_WinUI.Services;

// 界面无关的菜单命令模型，桌面端与轻量后台共享同一套命令键。
// 禁止按列表行下标切换路线，必须始终按稳定路线 ID 寻址。
internal sealed record ToolEntry(string Key, string Label, string Detail = "", bool Enabled = true,
    bool Active = false, string? Icon = null, bool Primary = false, bool Secondary = false)
{
    public bool Destructive => Key is "deleteFocused" or "handDiscard" or "stop";
    public bool PreviewAction => Key is "generate" or "activate";
    public bool MapTool => Key is "tool:pan" or "tool:box" or "tool:point" or "tool:lasso" or "tool:start" or "addVisible";
    public bool Travel => Key is "pause" or "resume" or "skip" or "undoSkip" or "guide" or "replan" or "farm" or "stop";
}

internal static class GameToolPages
{
    internal static string GapFillDescription => UiText.Get("仅显示当前筛选中已确认无法被探测仪发现的点位。查漏补缺点位取自B站up主：又肝又氪ya，欢迎大家关注催更。");

    // 统一按逻辑视口测算物理尺寸，保证 1020×196 选点/导航/手绘零跳动与 54px 选点微条，适配 4 级黑曜石字号标尺。
    internal static (int Width, int Height, int BottomInset) Measure(string page, string canvas,
        int viewportWidth, int viewportHeight, double scale, RoutePlanningState? state = null, bool editingEnemy = false)
    {
        double availableWidth = Math.Max(1, viewportWidth / scale - 32);
        double targetWidth = canvas != "pan" ? (UiText.IsEnglish ? 760 : 700)
            : page == "prompt" ? 520
            : 1020;
        double width = Math.Min(targetWidth, availableWidth);

        double wantedHeight;
        if (canvas != "pan")
        {
            wantedHeight = width < 540 ? 78 : 54;
        }
        else if (page == "prompt")
        {
            wantedHeight = 208;
        }
        else if (page == "filter")
        {
            wantedHeight = editingEnemy ? 436 : 476;
        }
        else if (page == "routes")
        {
            wantedHeight = 460;
        }
        else if (page == "hand")
        {
            wantedHeight = width >= 820 ? 196 : 284;
        }
        else if (page == "nav")
        {
            wantedHeight = width >= 820 ? 196 : 284;
        }
        else // "route"
        {
            wantedHeight = width >= 820 ? 196 : width >= 500 ? 286 : 356;
        }

        double maxLogicalHeight = Math.Max(1, viewportHeight / scale - 64);
        double height = Math.Min(wantedHeight, maxLogicalHeight);
        int w = Math.Clamp((int)Math.Round(width * scale), 1, Math.Max(1, viewportWidth));
        int bottomInset = Math.Min((int)Math.Round(24 * scale), Math.Max(0, viewportHeight / 4));
        int h = Math.Clamp((int)Math.Round(height * scale), 1, Math.Max(1, viewportHeight - bottomInset));
        return (w, h, bottomInset);
    }

    internal static string Title(string page) => page switch
    {
        "route" => UiText.Get("选点规划"),
        "nav" => UiText.Get("当前导航"),
        "routes" => UiText.Get("路线列表"),
        "filter" => UiText.Get("点位筛选"),
        "hand" => UiText.Get("手绘路线"),
        _ => UiText.Get("地图工具")
    };

    internal static string Hint(string page) => page switch
    {
        "filter" => UiText.Get("勾选即时生效并自动保存"),
        "routes" => UiText.Get("选择一条路线开始指引，或新建手绘路线"),
        "hand" => UiText.Get("大地图点击加点 · 按住拖拽连线 · 悬停双击 Backspace 删点"),
        "nav" => UiText.Get("选点草稿与当前导航互不干扰"),
        _ => UiText.Get("选择工具后即可在地图上操作")
    };

    internal static (string Name, string PadGuide, string MouseGuide) CanvasPrompt(string tool) => tool switch
    {
        "point" => (UiText.Get("单点选择"), UiText.Get("左摇杆移动光标"), UiText.Get("点击地图点位切换选中")),
        "box" => (UiText.Get("矩形框选"), UiText.Get("左摇杆移动光标"), UiText.Get("在地图上拖动框选区域")),
        "lasso" => (UiText.Get("自由套索"), UiText.Get("左摇杆移动光标"), UiText.Get("在地图上拖动圈选区域")),
        _ => (UiText.Get("指定起点"), UiText.Get("左摇杆移动光标"), UiText.Get("点击地图确认路线起点"))
    };

    internal static string CanvasPrimaryVerb(string tool) => tool switch
    {
        "point" => UiText.Get("切换点位"),
        "start" => UiText.Get("确认起点"),
        _ => UiText.Get("按住拖拽选区")
    };

    internal static string FarmDescription => UiText.Get("导航时，接近当前目标并停留片刻会自动标记完成，然后指引下一个目标；无需逐个手动标记。此模式不会代替游戏内的战斗或拾取操作。");
    internal static string DeleteDescription(AutomaticRoute route)
    {
        string displayName = string.IsNullOrWhiteSpace(route.Name) ? route.Id : route.Name;
        var details = new List<string>();
        if (route.Stops.Length > 0) details.Add(UiText.Format($"{route.Stops.Length} 个点"));
        if (!string.IsNullOrWhiteSpace(route.SceneName)) details.Add(GameText.Display(route.SceneName));
        if (route.HandDrawn) details.Add(UiText.Get("手绘"));
        else if (details.Count > 0) details.Add(UiText.Get("自动"));
        string meta = details.Count > 0 ? UiText.Format($"（{string.Join(" · ", details)}）") : "";
        return UiText.Format($"确定删除路线「{displayName}」{meta}？此操作不可撤销。\n官方图鉴点位的完成进度会保留；该路线专属自由点的完成记录与未保存编辑草稿将一并清除。");
    }

    internal static string DeleteDescription(SavedAutomaticRoute route)
    {
        string displayName = string.IsNullOrWhiteSpace(route.Name) ? route.Id : route.Name;
        string shortId = route.Id.Length > 6 ? route.Id[^6..] : route.Id;
        string kind = route.HandDrawn ? UiText.Get("手绘") : UiText.Get("自动");
        string scene = string.IsNullOrWhiteSpace(route.SceneName) ? UiText.Get("未知地图") : GameText.Display(route.SceneName);
        string corrupt = route.Corrupt ? UiText.Get(" · 文件损坏") : "";
        string meta = UiText.Format($"（{route.StopCount} 个点 · {scene} · {kind}{corrupt} · #{shortId}）");
        return UiText.Format($"确定删除路线「{displayName}」{meta}？此操作不可撤销。\n官方图鉴点位的完成进度会保留；该路线专属自由点的完成记录与未保存编辑草稿将一并清除。");
    }

    internal static string HandDiscardDescription(bool editingExisting, int pointCount) => editingExisting
        ? UiText.Format($"确定放弃本次对路线的未保存修改（当前草稿共 {pointCount} 个点）？\n已保存的原路线不会受影响，但本次编辑将立即清除且无法撤销。")
        : UiText.Format($"确定放弃当前手绘草稿（已绘制 {pointCount} 个点）？\n放弃后将清空本次绘制的全部点位与编辑历史，且无法撤销。");

    internal static string ResetDescription(AutomaticRoute current) =>
        UiText.Format($"是否重置路线「{current.Name}」中以下点位的完成状态？\n范围包含：{string.Join("、", current.ResetGroups.Select(group => UiText.Format($"{group.Count} 个{group.Name}")))}。");

    internal static string ActiveProgress(RoutePlanningState state)
    {
        if (state.Active is not { } active || active.Stops.Length == 0) return "";
        int done = active.Stops.Count(s => s.Completed || s.Skipped);
        return $"{done}/{active.Stops.Length}";
    }

    internal static string RouteTelemetry(RoutePlanningState state)
    {
        if (state.Computing) return UiText.Get("正在计算路线…");
        string start = state.Start.Valid ? UiText.Get("起点就绪") : UiText.Get("请指定起点");
        if (state.HiddenCount > 0)
            return UiText.Format($"已选 {state.SelectedCount} 点（视野外 {state.HiddenCount}）· {start}");
        return UiText.Format($"已选 {state.SelectedCount} 点 · {start}");
    }

    internal static bool IsDefaultMessage(string text) => string.IsNullOrWhiteSpace(text) ||
        text == UiText.Get("打开游戏大地图后开始选点：键鼠点底部中央的圆钮，手柄按 LB。");

    // 24 单位矢量笔划，覆盖全部黑曜石工作台图标，无系统字体依赖。
    internal static readonly Dictionary<string, int[][]> Glyphs = new()
    {
        ["tool:pan"] = [[3,12,21,12],[12,3,12,21],[6,9,3,12,6,15],[18,9,21,12,18,15],[9,6,12,3,15,6],[9,18,12,21,15,18]],
        ["tool:point"] = [[12,21,6,14,5,11,5,8,7,5,10,3,14,3,17,5,19,8,19,11,18,14,12,21],[12,7,15,10,12,13,9,10,12,7]],
        ["tool:box"] = [[4,9,4,4,9,4],[15,4,20,4,20,9],[4,15,4,20,9,20],[15,20,20,20,20,15],[8,12,10,12],[14,12,16,12]],
        ["tool:lasso"] = [[7,15,4,13,3,10,4,7,7,5,12,4,17,5,20,7,21,10,20,13,17,15,12,16,11,16],[7,15,8,13,11,14,11,17,8,18,7,15],[9,18,9,20,12,21,15,20]],
        ["tool:start"] = [[5,21,5,3,12,3,14,6,21,6,18,10,21,14,13,14,11,11,5,11]],
        ["addVisible"] = [[3,8,3,5,8,5],[16,5,21,5,21,8],[3,16,3,19,8,19],[16,19,21,19,21,16],[8,12,16,12],[12,8,12,16]],
        ["nav:pause"] = [[8,5,8,19],[16,5,16,19]],
        ["nav:play"] = [[7,4,19,12,7,20,7,4]],
        ["nav:guide"] = [[3,5,10,5,12,7,14,5,21,5,21,19,14,19,12,21,10,19,3,19,3,5],[12,7,12,21]],
        ["nav:skip"] = [[5,5,14,12,5,19,5,5],[18,5,18,19]],
        ["nav:undoSkip"] = [[9,7,4,12,9,17],[4,12,15,12,18,14,19,17,18,20,15,21,11,21]],
        ["cmd:undo"] = [[8,7,3,12,8,17],[3,12,16,12,19,14,20,17,19,20,16,21]],
        ["cmd:clear"] = [[4,7,20,7],[9,7,9,4,15,4,15,7],[6,7,7,20,17,20,18,7],[10,11,10,16],[14,11,14,16]],
        ["cmd:exit"] = [[13,4,5,4,5,20,13,20],[10,12,20,12],[16,8,20,12,16,16]],
        ["pen"] = [[4,20,9,19,20,8,16,4,5,15,4,20],[13,7,17,11]],
        ["search"] = [[10,4,14,4,16,6,16,10,14,13,10,13,7,10,7,6,10,4],[15,12,20,18]],
        ["refresh"] = [[19,12,18,7,14,4,9,4,5,8,5,13,8,18,13,20,18,18],[19,5,19,12,13,11]],
        ["warn"] = [[12,3,22,20,2,20,12,3],[12,9,12,14],[12,17,12,18]],
        ["check"] = [[4,12,10,18,20,6]]
    };

    internal static double Reveal(bool expanding, double fraction)
    {
        double t = Math.Clamp(fraction, 0, 1);
        return expanding ? 1 - Math.Pow(1 - t, 3) : 1 - Math.Pow(t, 2.2);
    }
    internal static int Duration(bool expanding) => expanding ? 170 : 125;

    // 顶栏页签顺序：无活跃导航时自动省略「当前导航」，避免空签占空间。
    internal static string[] VisibleTabs(RoutePlanningState state) =>
        state.Active is not null
            ? ["route", "nav", "routes", "filter"]
            : ["route", "routes", "filter"];

    // 选点规划页：彻底零中转，无论当前是否已启用选点模式，均直接呈献单排 6 工具轨 + 右侧执行双钮 + 沉降命令底座；
    // 点击任意地图工具或「加入当前视野」会自动启用选点并一步进入操作，彻底消除重复的路线列表与空白过渡页。
    internal static List<ToolEntry> Route(RoutePlanningState state)
    {
        var rows = new List<ToolEntry>();
        void Add(string key, string label, bool enabled = true, bool active = false, bool primary = false) =>
            rows.Add(new(key, label, "", enabled, active, Primary: primary && enabled));

        Add("tool:pan", UiText.Get("移动地图"));
        Add("tool:point", UiText.Get("单点选择"));
        Add("tool:box", UiText.Get("矩形框选"));
        Add("tool:lasso", UiText.Get("自由套索"));
        Add("tool:start", UiText.Get("指定起点"));
        Add("addVisible", UiText.Get("加入当前视野"));

        bool hasPreview = state.Preview is not null;
        bool canGenerate = !state.Computing && state.Start.Valid && state.SelectedCount > 0;
        bool canActivate = !state.Computing && hasPreview;
        // 有预览时主推「开始指引」，无预览时主推「生成预览」；始终保证全场唯一香槟金 CTA。
        if (hasPreview)
        {
            Add("activate", UiText.Get("开始指引"), canActivate, primary: true);
            Add("generate", state.Computing ? UiText.Get("生成中…") : UiText.Get("重新生成"), canGenerate);
        }
        else
        {
            Add("generate", state.Computing ? UiText.Get("生成中…") : UiText.Get("生成预览"), canGenerate, primary: true);
            Add("activate", UiText.Get("开始指引"), false);
        }

        // 撤销始终由核心校验真实历史栈（清空无起点选点后依然需要可撤销恢复），不再用当前点数猜测。
        Add("undo", UiText.Get("撤销"), !state.Computing);
        Add("clear", UiText.Get("长按清空"), state.SelectedCount > 0);
        Add("end", UiText.Get("退出选点"), state.Enabled);

        Add("autoReplan", UiText.Get("实时规划"), true, state.AutoReplanEnabled);
        return rows;
    }

    // 当前导航页：与选点规划同高 188px，4 个大导航槽 + 右侧重新规划/退出导航 + 底部刷怪采集。
    internal static List<ToolEntry> Nav(RoutePlanningState state)
    {
        var rows = new List<ToolEntry>();
        void Add(string key, string label, bool enabled = true, bool active = false, bool primary = false) =>
            rows.Add(new(key, label, "", enabled, active, Primary: primary && enabled));

        var active = state.Active;
        bool hasTarget = active is not null && state.CurrentTarget is not null;
        Add(state.Guiding ? "pause" : "resume",
            state.Guiding ? UiText.Get("暂停导航") : UiText.Get("继续指引"),
            hasTarget);
        Add("guide", UiText.Get("当前目标攻略"), state.Guiding && hasTarget);
        Add("skip", UiText.Get("跳过目标"), hasTarget);
        Add("undoSkip", UiText.Get("撤销跳过"), active is not null && active.Stops.Any(s => s.Skipped));
        Add("replan", UiText.Get("重新规划"), active is not null && !state.Computing);
        Add("stop", UiText.Get("退出导航"), active is not null);
        Add("farm", state.FarmMode ? UiText.Get("刷怪采集：开") : UiText.Get("刷怪采集：关"),
            active is not null, state.FarmMode);
        Add("autoReplan", UiText.Get("实时规划"), true, state.AutoReplanEnabled);
        return rows;
    }

    // 路线列表页：合集顶条 + 自动轮换/刷新 + 双列路线卡片 + 沉降底座操作与新建手绘入口。
    internal static List<ToolEntry> Routes(RoutePlanningState state)
    {
        var result = new List<ToolEntry>();
        var current = state.CurrentRoute;
        var group = state.Collections.FirstOrDefault(c => c.Id == state.CurrentCollection);

        foreach (var collection in state.Collections)
            result.Add(new("collection:" + collection.Id,
                collection.Name + (collection.RouteCount > 0 ? $"  {collection.RouteCount}" : ""),
                "", true, collection.Current));
        result.Add(new("autoRotate", UiText.Get("完成后自动轮换"), "", group != null, group?.AutoRotate == true));
        result.Add(new("list", UiText.Get("刷新")));

        foreach (var saved in state.SavedRoutes.Where(row => row.Collection == state.CurrentCollection))
            result.Add(new("switch:" + saved.Id,
                string.IsNullOrWhiteSpace(saved.Name) ? saved.Id : saved.Name,
                saved.DetailLabel, !saved.Corrupt, current?.Id == saved.Id));

        if (current is not null && state.CurrentRouteIsPreview)
            result.Add(new("saveCurrent", UiText.Get("保存预览"), "", true, Primary: true));

        // 键鼠与手柄统一收口：重置/修改/删除全部经由卡片「⋯」/右键或手柄 X 锁定目标后的管理底栏执行，
        // 浏览态底栏不再挂出无明确目标归属的旧操作按钮。
        string handLabel = state.HandDrawnActive ? UiText.Get("继续手绘")
            : state.HandDrawnPending ? UiText.Get("处理手绘草稿")
            : UiText.Get("新建手绘路线");
        result.Add(new("page:hand", handLabel, "", true, state.HandDrawnActive || state.HandDrawnPending));
        return result;
    }

    // 手绘路线专属工作台：188px 与选点/导航同高，左侧基线命名、中间绘制槽、右侧保存/放弃。
    internal static List<ToolEntry> Hand(RoutePlanningState state)
    {
        var rows = new List<ToolEntry>();
        bool editing = state.HandEditingRouteId.Length > 0;
        var group = state.Collections.FirstOrDefault(c => c.Id == state.CurrentCollection);
        if (state.HandDrawnActive)
        {
            rows.Add(new("handFinish", UiText.Get("结束手绘并保留草稿"), UiText.Format($"当前已有 {state.HandDrawnCount} 个点")));
            rows.Add(new("handUndo", UiText.Get("撤销最近编辑"), "", state.HandCanUndo));
            rows.Add(new("handCommit", editing ? UiText.Get("保存修改") : UiText.Get("保存这条路线"),
                group?.Name ?? "", state.HandCanCommit, Primary: state.HandCanCommit));
            rows.Add(new("handDiscard", editing ? UiText.Get("放弃修改") : UiText.Get("放弃这次手绘"), "", true));
        }
        else if (state.HandDrawnPending)
        {
            rows.Add(new("handStart", UiText.Get("继续在大地图绘制"), UiText.Format($"草稿共 {state.HandDrawnCount} 个点")));
            rows.Add(new("handUndo", UiText.Get("撤销最近编辑"), "", state.HandCanUndo));
            rows.Add(new("handCommit", editing ? UiText.Get("保存修改") : UiText.Get("保存这条路线"),
                group?.Name ?? "", state.HandCanCommit, Primary: state.HandCanCommit));
            rows.Add(new("handDiscard", editing ? UiText.Get("放弃修改") : UiText.Get("放弃这次手绘"), "", true));
        }
        else
        {
            rows.Add(new("handStart:collectible", UiText.Get("绘制收集物路线"), UiText.Get("一次性收集 · 长期保留")));
            rows.Add(new("handStart:daily", UiText.Get("绘制非收集物路线"), UiText.Get("每日刷新 · 可选刷怪采集")));
            rows.Add(new("handCommit", UiText.Get("保存这条路线"), "", false));
            rows.Add(new("handDiscard", UiText.Get("放弃这次手绘"), "", false));
        }
        return rows;
    }
}
