#nullable enable
using IMao_WinUI.Models;
namespace IMao_WinUI.Services;

// UI-independent menu projection. Keys are the same commands used on desktop.
// Never switch a route by a row index, even after a background list refresh.
internal sealed record ToolEntry(string Key, string Label, string Detail = "", bool Enabled = true,
    bool Active = false, string? Icon = null);

internal static class GameToolPages
{
    internal static List<ToolEntry> Route(RoutePlanningState state)
    {
        var rows = new List<ToolEntry>();
        void Add(string key, string label, bool enabled = true, bool active = false) =>
            rows.Add(new(key, label, "", enabled, active));
        if (state.Enabled)
        {
            Add("tool:pan", "移动地图"); Add("tool:point", "单点选择"); Add("tool:box", "矩形框选");
            Add("tool:lasso", "自由套索"); Add("tool:start", "指定起点"); Add("addVisible", "加入当前视野");
            Add("undo", "撤销"); Add("clear", "清空", state.SelectedCount > 0);
            Add("generate", "生成预览", !state.Computing && state.Start.Valid && state.SelectedCount > 0, true);
            Add("activate", "开始指引", !state.Computing && state.Preview is not null, true);
            Add("end", "退出选点");
        }
        else
        {
            Add(state.SelectedCount > 0 ? "tool:edit" : "new", state.SelectedCount > 0 ? "继续选点" : "开始选点", true, state.Active is null);
            if (state.SelectedCount > 0 || state.Active is not null) Add("new", "新建路线");
        }
        if (state.Active is { } route)
        {
            Add(state.Guiding ? "pause" : "resume", state.Guiding ? "暂停导航" : "继续指引", state.CurrentTarget is not null);
            Add("guide", "当前目标攻略", state.Guiding && state.CurrentTarget is not null);
            Add("skip", "跳过目标", state.CurrentTarget is not null);
            Add("undoSkip", "撤销跳过", route.Stops.Any(s => s.Skipped));
            Add("replan", "重新规划", !state.Computing); Add("stop", "退出导航");
        }
        Add("farm", state.FarmMode ? "刷怪采集：开" : "刷怪采集：关", state.Active is not null, state.FarmMode);
        Add("autoReplan", state.AutoReplanEnabled ? "实时规划：开" : "实时规划：关", true, state.AutoReplanEnabled);
        Add("routes", "路线列表");
        return rows;
    }

    internal static List<ToolEntry> Routes(RoutePlanningState state)
    {
        var result = new List<ToolEntry>();
        var current = state.CurrentRoute;
        if (current is not null)
        {
            result.Add(state.CurrentRouteIsPreview ? new("saveCurrent", "保存这条路线", current.Name) :
                new("deleteCurrent", "删除这条路线", current.Name));
            bool editing = state.HandDrawnActive || state.HandDrawnPending;
            result.Add(new("edit:" + current.Id, "修改路线", "编辑当前手绘路线",
                !state.CurrentRouteIsPreview && !editing && state.SavedRoutes.Any(r => r.Id == current.Id && r.HandDrawn && !r.Corrupt)));
            result.Add(new("resetDaily", "重置完成状态", $"可重置 {current.RefreshableCount} 个点位",
                !state.CurrentRouteIsPreview && !editing && current.RefreshableCount > 0 && !state.Computing));
        }
        result.Add(new("page:route", "返回路线规划"));
        result.Add(new("list", "刷新列表"));
        var group = state.Collections.FirstOrDefault(c => c.Id == state.CurrentCollection);
        result.Add(new("autoRotate", group?.AutoRotate == true ? "自动轮换 · 开" : "自动轮换 · 关",
            "完成后导航下一条路线", group != null, group?.AutoRotate == true));
        foreach (var collection in state.Collections)
            result.Add(new("collection:" + collection.Id, collection.Name, $"合集  ·  {collection.RouteCount} 条路线", true, collection.Current));
        foreach (var saved in state.SavedRoutes.Where(row => row.Collection == state.CurrentCollection))
            result.Add(new("switch:" + saved.Id, saved.Label, saved.Corrupt ? "路线文件无法读取" :
                $"{saved.StopCount} 个点  ·  " + string.Join("、", saved.Kinds.Select(k => k.Label).Append(saved.FreePointSummary).Where(v => v.Length > 0)),
                !saved.Corrupt, current?.Id == saved.Id, saved.Kinds.FirstOrDefault()?.IconPath));
        if (state.HandDrawnActive)
        {
            result.Add(new("handUndo", "撤销最近编辑", $"已绘制 {state.HandDrawnCount} 个点", state.HandCanUndo));
            result.Add(new("handFinish", "结束手绘", "保留草稿"));
        }
        else if (state.HandDrawnPending)
        {
            bool editing = state.HandEditingRouteId.Length > 0;
            result.Add(new("handStart", "继续绘制", $"已绘制 {state.HandDrawnCount} 个点"));
            result.Add(new("handCommit", editing ? "保存修改" : $"保存到「{group?.Name ?? "默认合集"}」", "", state.HandCanCommit));
            result.Add(new("handDiscard", editing ? "放弃修改" : "放弃这次手绘"));
        }
        else
        {
            result.Add(new("handStart:collectible", "绘制收集物路线", "在地图上添加点位与连线"));
            result.Add(new("handStart:daily", "绘制非收集物路线", "可选择刷怪采集模式"));
        }
        return result;
    }
}
