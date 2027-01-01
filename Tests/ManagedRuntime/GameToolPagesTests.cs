using IMao_WinUI.Services;
using IMao_WinUI.Models;

internal static class GameToolPagesTests
{
    internal static void Run(Action<bool, string> check)
    {
        // 选点规划页：彻底零中转，未开启选点与开启选点均直接呈现 6 个地图工具 + 顶栏实时规划开关，无重复路线列表入口。
        var idle = GameToolPages.Route(new() { Enabled = false });
        check(idle.Count(e => e.MapTool) == 6 &&
            idle.All(e => e.Key != "page:routes") &&
            idle.Single(e => e.Key == "end").Enabled == false,
            "未开启选点时直接露出 6 个地图工具、无重复路线列表并禁用退出选点");

        var empty = GameToolPages.Route(new() { Enabled = true });
        check(empty.Count(e => e.MapTool) == 6 &&
            empty.Where(e => e.MapTool).All(e => GameToolPages.Glyphs.ContainsKey(e.Key)) &&
            empty.Single(e => e.Key == "generate").Enabled == false &&
            empty.Single(e => e.Key == "activate").Enabled == false &&
            empty.Single(e => e.Key == "end").Enabled,
            "空选点页完整呈现 6 个工具轨且未就绪时禁用生成与指引");

        // 顶栏页签：无活跃导航时 3 签，有活跃导航时 4 签。
        check(GameToolPages.VisibleTabs(new()).SequenceEqual(["route", "routes", "filter"]),
            "无活跃导航时自动隐藏当前导航页签");
        var withNav = new RoutePlanningState
        {
            Enabled = true, SelectedCount = 4, Start = new() { Valid = true },
            Active = new() { Id = "nav", Stops = [new() { Key = "p", Completed = true }, new() { Key = "q" }] },
            NavigationStatus = "navigating", CurrentTarget = new() { Key = "q" }
        };
        check(GameToolPages.VisibleTabs(withNav).SequenceEqual(["route", "nav", "routes", "filter"]) &&
            GameToolPages.ActiveProgress(withNav) == "1/2",
            "活跃导航时显示 4 签并正确汇总进度");

        // 选点规划与当前导航保持 1020×196 零跳动，地图选点自动收拢为 54px 微条。
        var mRoute = GameToolPages.Measure("route", "pan", 1920, 1080, 1.0, withNav);
        var mNav = GameToolPages.Measure("nav", "pan", 1920, 1080, 1.0, withNav);
        var mHand = GameToolPages.Measure("hand", "pan", 1920, 1080, 1.0, withNav);
        var mPick = GameToolPages.Measure("route", "box", 1920, 1080, 1.0, withNav);
        check(mRoute.Width == 1020 && mRoute.Height == 196 && mNav.Height == 196 && mHand.Height == 196 &&
            mPick.Height == 54 && mPick.Width < mRoute.Width,
            "选点/导航/手绘同高 196px 零跳动，选点中收拢为 54px 微条");

        check(GameToolPages.Reveal(true, 0) == 0 && GameToolPages.Reveal(true, 1) == 1 &&
            GameToolPages.Reveal(false, 0) == 1 && GameToolPages.Reveal(false, 1) == 0 &&
            GameToolPages.Duration(false) < GameToolPages.Duration(true),
            "展开与收起动效端点准确且收起更快");

        var pending = new RoutePlanningState { Enabled = true, SelectedCount = 4, Start = new() { Valid = true }, Computing = true };
        check(!GameToolPages.Route(pending).Single(e => e.Key == "generate").Enabled,
            "计算中禁止重复提交生成预览");

        var ready = GameToolPages.Route(pending with { Computing = false, Preview = new(), AutoReplanEnabled = true });
        check(ready.Single(row => row.Primary).Key == "activate" &&
            ready.Single(row => row.Key == "autoReplan").Active &&
            ready.FindIndex(row => row.Key == "generate") == ready.FindIndex(row => row.Key == "activate") + 1,
            "预览就绪后唯一主推切换为开始指引且紧邻重新生成");

        // 导航页暂停状态恢复指引并抑制当前目标攻略，导航中放开目标攻略。
        var paused = new RoutePlanningState { Active = new() { Id = "one" }, NavigationStatus = "paused", CurrentTarget = new() { Key = "point" } };
        var pausedNav = GameToolPages.Nav(paused);
        check(pausedNav.Any(e => e.Key == "resume" && e.Enabled) &&
            !pausedNav.Single(e => e.Key == "guide").Enabled,
            "暂停导航提供继续指引并禁用当前目标攻略");
        check(GameToolPages.Nav(paused with { NavigationStatus = "navigating" }).Single(e => e.Key == "guide").Enabled,
            "活跃导航放开当前目标攻略");

        // 路线列表仅显示当前合集且禁用损坏路线；手绘草稿未就绪时禁止保存但允许放弃。
        var rows = GameToolPages.Routes(new()
        {
            CurrentCollection = "group",
            SavedRoutes = [new() { Id = "a", Collection = "group", Corrupt = true }, new() { Id = "b", Collection = "other" }],
            HandDrawnPending = true, HandCanCommit = false
        });
        check(rows.All(e => e.Key != "switch:b") && !rows.Single(e => e.Key == "switch:a").Enabled &&
            rows.Any(e => e.Key == "page:hand"),
            "路线列表严格按合集过滤、禁用损坏路线并保留手绘入口");
        var hand = GameToolPages.Hand(new() { HandDrawnPending = true, HandCanCommit = false, HandDrawnCount = 1 });
        check(!hand.Single(e => e.Key == "handCommit").Enabled && hand.Single(e => e.Key == "handDiscard").Enabled,
            "未完成手绘草稿禁止保存但允许放弃");
    }
}
