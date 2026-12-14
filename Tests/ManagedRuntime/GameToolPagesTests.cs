using IMao_WinUI.Services;
using IMao_WinUI.Models;

internal static class GameToolPagesTests
{
    internal static void Run(Action<bool,string> check)
    {
        var pending = new RoutePlanningState { Enabled=true, SelectedCount=4, Start=new(){Valid=true}, Computing=true };
        check(!GameToolPages.Route(pending).Single(e=>e.Key=="generate").Enabled,
            "do not allow a second generation while computing");
        var paused = new RoutePlanningState { Active=new(){Id="one"}, NavigationStatus="paused", CurrentTarget=new(){Key="point"} };
        check(GameToolPages.Route(paused).Any(e=>e.Key=="resume" && e.Enabled) &&
            !GameToolPages.Route(paused).Single(e=>e.Key=="guide").Enabled,
            "paused navigation offers resume and withholds guide");
        check(GameToolPages.Route(paused with {NavigationStatus="navigating"}).Single(e=>e.Key=="guide").Enabled,
            "a live target opens the route guide");
        var rows = GameToolPages.Routes(new() {CurrentCollection="group", SavedRoutes=[
            new(){Id="a",Collection="group",Corrupt=true}, new(){Id="b",Collection="other"}],
            HandDrawnPending=true, HandCanCommit=false });
        check(rows.All(e=>e.Key!="switch:b") && !rows.Single(e=>e.Key=="switch:a").Enabled,
            "route choice excludes other collections and rejects damaged routes");
        check(!rows.Single(e=>e.Key=="handCommit").Enabled && rows.Any(e=>e.Key=="handDiscard"),
            "unfinished hand drawing can be discarded but cannot be saved");
    }
}
