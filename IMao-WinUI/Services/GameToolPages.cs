using IMao_WinUI.Core.Helpers;
#nullable enable
using IMao_WinUI.Models;
namespace IMao_WinUI.Services;

// UI-independent menu projection. Keys are the same commands used on desktop.
// Never switch a route by a row index, even after a background list refresh.
internal sealed record ToolEntry(string Key, string Label, string Detail = "", bool Enabled = true,
    bool Active = false, string? Icon = null);

internal static class GameToolPages
{
    internal static string GapFillDescription => UiText.Get("仅显示当前筛选中已确认无法被探测仪发现的点位。查漏补缺点位取自B站up主：又肝又氪ya，欢迎大家关注催更。");
    // Both surfaces use physical bounds computed from the same logical viewport.
    internal static (int Width,int Height,int BottomInset) Measure(string page,string canvas,
        int viewportWidth,int viewportHeight,double scale)
    {
        double availableWidth = Math.Max(1, viewportWidth / scale - 32);
        double width = Math.Min(page == "home" ? 600 : 1000, availableWidth);
        double wantedHeight = canvas != "pan" ? 190 : page switch
        {
            "home" => width < 560 ? 320 : 225,
            "filter" => 520,
            // The list is the one page that is meant to be big: it holds the collection bar, the
            // current route, every saved route of the collection and the controls that act on them.
            "routes" => 700,
            _ => 370
        };
        double height = Math.Min(wantedHeight, Math.Max(1, viewportHeight / scale - 96));
        int w = Math.Clamp((int)Math.Round(width * scale), 1, Math.Max(1, viewportWidth));
        int bottomInset = Math.Min((int)Math.Round(24 * scale), Math.Max(0, viewportHeight / 4));
        int h = Math.Clamp((int)Math.Round(height * scale), 1, Math.Max(1, viewportHeight - bottomInset));
        return (w,h,bottomInset);
    }

    internal static string Title(string page) => page switch { "route" => UiText.Get("路径自动规划"), "filter" => UiText.Get("点位筛选"), "routes" => UiText.Get("路线列表"), _ => UiText.Get("地图工具") };
    internal static string Hint(string page) => page switch
        {
            "filter" => UiText.Get("勾选后即时保存 · 左摇杆选择 · A 确认 · B 返回"),
            "routes" => UiText.Get("选择一条路线应用 · A 确认 · B 返回"),
            _ => UiText.Get("选择一个工具 · 左摇杆选择 · A 确认 · B 返回游戏")
        };
    internal static (string Summary,string Status) Description(RoutePlanningState next,string tool)
    {
        if (tool != "pan")
        {
            var name = tool switch { "point" => UiText.Get("单点选择"), "box" => UiText.Get("矩形框选"), "lasso" => UiText.Get("自由套索"), _ => UiText.Get("指定起点") };
            return (name, tool == "point"
                ? UiText.Get("左摇杆移动光标 · A 切换点位 · B 返回路线工具栏")
                : UiText.Get("左摇杆移动光标 · 按住 A 绘制，松开提交\n也可直接用鼠标拖动地图选区 · B 取消"));
        }
        return (next.Enabled ? UiText.Format($"已选 {next.SelectedCount} 个点 · 视野外 {next.HiddenCount} 个") :
            next.Active is { } active ? $"{active.Name} · {next.NavigationLabel}" : UiText.Get("选择点位，规划你的探索路线"),
            next.Enabled
            ? next.Start.Valid ? UiText.Get("起点已确认 · 可框选或套索追加点位") : UiText.Get("起点尚未确认，请指定起点或返回游戏定位")
            : next.CurrentTarget is { } target ? UiText.Format($"当前目标：{target.DisplayName} · {next.AutoReplanLabel}") : UiText.Get("已有导航与新路线预览会分别保留"));
    }
    internal static string FarmDescription => UiText.Get("导航时，接近当前目标并停留片刻会自动标记完成，然后指引下一个目标；无需逐个手动标记。此模式不会代替游戏内的战斗或拾取操作。");
    internal static string ResetDescription(AutomaticRoute current) =>
        UiText.Format($"是否重置路线「{current.Name}」中以下点位的完成状态？\n\n范围包含当前路线中的：{string.Join("、", current.ResetGroups.Select(group => UiText.Format($"{group.Count} 个{group.Name}")))}。");

    internal static string Current(RoutePlanningState next) => next.CurrentRoute is { } route
            ? UiText.Format($"当前路线：{(string.IsNullOrWhiteSpace(route.Name) ? route.Id : route.Name)}") +
              (next.CurrentRouteIsPreview ? UiText.Get("（尚未开始的预览）") : "")
            : UiText.Get("当前路线：还没有路线。可以先生成预览，或在大地图上手绘一条。");
    internal static string Drawing(RoutePlanningState next,string hotkey) => next.HandDrawnActive
            ? UiText.Format($"正在{(next.HandEditingRouteId.Length>0?UiText.Get("修改路线"):UiText.Get("手绘"))}：画布有 {next.HandDrawnCount} 个点。点击创建或选择点位，按住点位拖到另一点连接；") +
              UiText.Get("Ctrl+Z 撤销编辑；悬停点位并按两次 Backspace 删除；Esc 结束编辑，保留草稿。")
            : next.HandDrawnPending
                ? UiText.Format($"编辑草稿有 {next.HandDrawnCount} 个点：可以继续编辑、保存或放弃。未连接的点会保留，不参与导航。")
                : UiText.Format($"选择路线类型后回到大地图：点击创建点位，按住点位拖拽产生带方向的连线；也可以按 {hotkey} 加点。") +
                  UiText.Get("数字随连接顺序实时更新，非收集物图标在大地图左侧选择。");

    internal static List<ToolEntry> RouteHeader(RoutePlanningState state)
    {
        var result = new List<ToolEntry>();
        var current = state.CurrentRoute;
        if (current is not null)
            result.Add(state.CurrentRouteIsPreview ? new("saveCurrent",UiText.Get("保存这条路线")) : new("deleteCurrent",UiText.Get("删除这条路线")));
        result.Add(new("list",UiText.Get("刷新列表")));
        result.Add(new("page:route",UiText.Get("返回路线规划")));
        bool mutable = current is not null && !state.CurrentRouteIsPreview && !state.HandDrawnActive && !state.HandDrawnPending;
        result.Add(new("edit:" + current?.Id, UiText.Get("修改路线"), UiText.Get("修改当前选中的手绘路线"),
            mutable && state.SavedRoutes.Any(r => r.Id == current?.Id && r.HandDrawn && !r.Corrupt)));
        result.Add(new("resetDaily", UiText.Get("重置完成状态"), UiText.Get("重置当前路线中指定点位的完成状态"),
            mutable && current is { RefreshableCount: > 0 } && !state.Computing));
        return result;
    }

    internal static List<ToolEntry> Route(RoutePlanningState state)
    {
        var rows = new List<ToolEntry>();
        void Add(string key, string label, bool enabled = true, bool active = false) =>
            rows.Add(new(key, label, "", enabled, active));
        if (state.Enabled)
        {
            Add("tool:pan", UiText.Get("移动地图")); Add("tool:point", UiText.Get("单点选择")); Add("tool:box", UiText.Get("矩形框选"));
            Add("tool:lasso", UiText.Get("自由套索")); Add("tool:start", UiText.Get("指定起点")); Add("addVisible", UiText.Get("加入当前视野"));
            Add("undo", UiText.Get("撤销")); Add("clear", UiText.Get("清空"), state.SelectedCount > 0);
            Add("generate", UiText.Get("生成预览"), !state.Computing && state.Start.Valid && state.SelectedCount > 0, true);
            Add("activate", UiText.Get("开始指引"), !state.Computing && state.Preview is not null, true);
            Add("end", UiText.Get("退出选点"));
        }
        else
        {
            Add(state.SelectedCount > 0 ? "tool:edit" : "new", state.SelectedCount > 0 ? UiText.Get("继续选点") : UiText.Get("开始选点"), true, state.Active is null);
            if (state.SelectedCount > 0 || state.Active is not null) Add("new", UiText.Get("新建路线"));
        }
        if (state.Active is { } route)
        {
            Add(state.Guiding ? "pause" : "resume", state.Guiding ? UiText.Get("暂停导航") : UiText.Get("继续指引"), state.CurrentTarget is not null);
            Add("guide", UiText.Get("当前目标攻略"), state.Guiding && state.CurrentTarget is not null);
            Add("skip", UiText.Get("跳过目标"), state.CurrentTarget is not null);
            Add("undoSkip", UiText.Get("撤销跳过"), route.Stops.Any(s => s.Skipped));
            Add("replan", UiText.Get("重新规划"), !state.Computing); Add("stop", UiText.Get("退出导航"));
        }
        Add("farm", state.FarmMode ? UiText.Get("刷怪采集：开") : UiText.Get("刷怪采集：关"), state.Active is not null, state.FarmMode);
        Add("autoReplan", state.AutoReplanEnabled ? UiText.Get("实时规划：开") : UiText.Get("实时规划：关"), true, state.AutoReplanEnabled);
        Add("routes", UiText.Get("路线列表"));
        return rows;
    }

    internal static List<ToolEntry> Routes(RoutePlanningState state)
    {
        var result = RouteHeader(state);
        var current = state.CurrentRoute;
        var group = state.Collections.FirstOrDefault(c => c.Id == state.CurrentCollection);
        foreach (var collection in state.Collections)
            result.Add(new("collection:" + collection.Id, collection.Name + (collection.RouteCount > 0 ? $"（{collection.RouteCount}）" : ""),
                "", true, collection.Current));
        result.Add(new("autoRotate", UiText.Get("自动轮换（完成后导航下一条路线）"), "", group != null, group?.AutoRotate == true));
        foreach (var saved in state.SavedRoutes.Where(row => row.Collection == state.CurrentCollection))
            result.Add(new("switch:" + saved.Id, (current?.Id == saved.Id ? "● " : "") +
                (string.IsNullOrWhiteSpace(saved.Name) ? saved.Id : saved.Name), saved.DetailLabel, !saved.Corrupt, current?.Id == saved.Id));
        if (state.HandDrawnActive)
        {
            result.Add(new("handUndo", UiText.Get("撤销最近编辑"), UiText.Format($"已绘制 {state.HandDrawnCount} 个点"), state.HandCanUndo));
            result.Add(new("handFinish", UiText.Get("结束手绘"), UiText.Get("保留草稿")));
        }
        else if (state.HandDrawnPending)
        {
            bool editing = state.HandEditingRouteId.Length > 0;
            result.Add(new("handStart", UiText.Get("继续绘制"), UiText.Format($"已绘制 {state.HandDrawnCount} 个点")));
            result.Add(new("handCommit", editing ? UiText.Get("保存修改") : UiText.Format($"保存到「{group?.Name ?? UiText.Get("默认合集")}」"), "", state.HandCanCommit));
            result.Add(new("handDiscard", editing ? UiText.Get("放弃修改") : UiText.Get("放弃这次手绘")));
        }
        else
        {
            result.Add(new("handStart:collectible", UiText.Get("绘制收集物路线"), UiText.Get("在地图上添加点位与连线")));
            result.Add(new("handStart:daily", UiText.Get("绘制非收集物路线"), UiText.Get("可选择刷怪采集模式")));
        }
        return result;
    }
}
