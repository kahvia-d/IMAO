#nullable enable
using IMao_WinUI.Models;
namespace IMao_WinUI.Services;

// Owned by the service thread. Buttons describe intent only: the exact same
// MapToolsController performs the operations and checks native canvas sessions.
internal sealed partial class GameToolsWindow : IMapToolsSurface
{
    private readonly FilterSelectionService filters;
    private readonly CoreHostService core;
    private readonly Func<string, Task> command;
    private readonly Dictionary<string, FilterSelectionRow> byId;
    private RoutePlanningState state;
    private List<ToolEntry> entries = [];
    private List<string> visibleIds = [];
    private MapFilterGroup? category;
    private string groupPage = "", query = "", name = "", title = "", subtitle = "", notice = "", loan = "";
    private bool selectedOnly, busy, returnFailed;
    private int selected, first, columns, lines;
    private TaskCompletionSource<bool?>? prompt;
    private bool farmQuestion;
    private nint game;
    public nint Handle { get; private set; }
    public string Page { get; private set; }
    public string CanvasTool { get; private set; } = "pan";
    public string HandRouteName => state.HandEditingRouteId.Length > 0 ? state.HandEditingRouteName : name;
    public bool HandFarmDialogOpen => prompt != null;
    public bool IsAnimating => false;
    public bool IsClosed => Handle == 0;
    public bool CanInteract => !IsClosed && (!busy || returnFailed);
    public event Action? GeometryChanged;
    public long SelectionVersion { get; private set; }

    internal GameToolsWindow(FilterSelectionService filters, CoreHostService core, Func<string,Task> command, string page)
    {
        this.filters = filters;
        this.core = core;
        this.command = command;
        state = core.RoutePlanning;
        byId = filters.Rows.ToDictionary(r => r.Id, StringComparer.Ordinal);
        Page = page;
        CreatePanel();
        filters.SelectionChanged += FilterChanged;
    }

    private void FilterChanged(object? sender, FilterSelectionChange e)
    {
        if (Page == "filter" && !IsClosed) Render();
    }
    public void Prepare(nint gameWindow) { game = gameWindow; Render(); }
    public Task<GamepadWindowActivationResult> ActivateAsync(nint source, CancellationToken token) =>
        GamepadWindowActivation.TryActivateAsync(Handle, source, () => ShowWindow(Handle, 5), token);
    public Task AnimateAsync(bool expanding, CancellationToken token) => Task.CompletedTask;
    public void SetBusy(bool value) { busy = value; Draw(); }
    public void SetNotice(string message) { notice = message; Draw(); }
    public void SetReturnFailed(string message) { returnFailed = true; notice = message; Render(true); }
    public void ShowPage(string page) { Page = page; groupPage = notice = ""; Render(true); }
    public void SetCanvas(string tool) { CanvasTool = tool; Render(true); }
    public void FocusCurrent() { if (!IsClosed && GetForegroundWindow() == Handle) SetFocus(Handle); }
    public void RenderRoute(RoutePlanningState next)
    {
        if (state == next) return;
        state = next;
        if (Page != "routes" || prompt != null) Render();
    }
    public void RenderRoutes(RoutePlanningState next, bool active, string routeName, int count)
    {
        state = next;
        loan = active && count > 0 ? $"导航筛选  ·  {routeName}  ·  {count} 种点位" : "";
        if (Page == "routes") Render();
    }
    private Task<bool?> Ask(bool farm, string label, string description)
    {
        if (prompt != null || IsClosed) return Task.FromResult<bool?>(null);
        var pending = prompt = new(TaskCreationOptions.RunContinuationsAsynchronously);
        farmQuestion = farm;
        title = label; subtitle = description;
        Render(true);
        return pending.Task;
    }
    public Task<bool?> ChooseFarmAsync() => Ask(true, "刷怪采集", "沿途自动处理范围内的目标，适合重复采集路线。");
    public async Task<bool> ConfirmDailyAsync(AutomaticRoute route) =>
        await Ask(false,"重置完成状态",$"仅重置「{route.Name}」中的 {route.RefreshableCount} 个可刷新点位，永久收集物保留。") == true;
    private void Answer(bool? value)
    {
        var pending = prompt;
        prompt = null;
        if (!IsClosed) Render(true);
        pending?.TrySetResult(value);
    }
    public void HandleHandFarmGamepad(GamepadAction action) => _ = HandleGamepadAsync(action);

    private void Render(bool reset = false)
    {
        if (IsClosed) return;
        var before = entries.ElementAtOrDefault(selected)?.Key;
        entries = [];
        if (prompt != null)
        {
            entries.Add(new("cancel", "取消"));
            if (farmQuestion) entries.Add(new("no", "普通路线"));
            entries.Add(new("yes", farmQuestion ? "开启刷怪采集" : "确认重置"));
        }
        else if (returnFailed || CanvasTool != "pan")
        {
            title = returnFailed ? "返回游戏" : CanvasTool switch
            { "lasso" => "自由套索", "box" => "矩形框选", "start" => "指定起点", _ => "单点选择" };
            subtitle = returnFailed ? notice : "在地图上操作，按 B 或 Esc 取消本次绘制。";
            entries.Add(new("back", returnFailed ? "重试" : "取消绘制"));
        }
        else if (Page == "route")
        {
            title = "路线规划";
            subtitle = state.Enabled ? $"已选 {state.SelectedCount} 个点  ·  视野外 {state.HiddenCount} 个  ·  " +
                (state.Start.Valid ? "起点已确认" : "请指定起点或返回游戏定位") :
                state.Active == null ? "选择地图上的点位，生成路线预览。" :
                $"{state.Active.Name}  ·  {state.NavigationLabel}  ·  {state.CurrentTarget?.DisplayName}  ·  {state.AutoReplanLabel}";
            entries = GameToolPages.Route(state);
        }
        else if (Page == "routes")
        {
            title = "路线列表";
            subtitle = $"{state.CurrentRoute?.Name ?? "尚未选择路线"}  ·  {state.CurrentRoute?.Stops.Length ?? 0} 个点   " + loan;
            entries = GameToolPages.Routes(state);
        }
        else if (Page == "filter") RenderFilter();
        else
        {
            title = "地图工具台";
            subtitle = state.Guiding ? $"正在导航  ·  {state.Active?.Name}" : "选择要在地图上使用的工具";
            entries.Add(new("page:route", "路线规划", "选点、手绘与已保存的路线"));
            entries.Add(new("page:filter", "点位筛选", $"已开启 {filters.Rows.Count(r => r.IsEnabled)} 种点位"));
        }
        var retained = entries.FindIndex(e => e.Key == before);
        if (reset || retained < 0) { ++SelectionVersion; selected = first = 0; }
        else selected = retained;
        if (pressed != null && entries.All(e => e.Key != pressed)) pressed = null;
        LayoutForGame();
        Select(selected);
    }
    private IEnumerable<MapFilterGroup> Groups(string group) => group switch
    {
        "characters" => filters.Catalog.CharacterGroups,
        "weapons" => filters.Catalog.WeaponGroups,
        _ => filters.Catalog.Categories
    };
    private void RenderFilter()
    {
        title = "点位筛选";
        if (groupPage.Length > 0)
        {
            subtitle = "选择分类或预设，按 B 返回结果。";
            entries.Add(new("all", "全部点位"));
            foreach (var group in Groups(groupPage).Where(g => g.Matches(query)))
                entries.Add(new("group:" + group.Key,group.Name,$"{group.Items.Count} 种点位",true,category == group,group.IconPath));
            return;
        }
        var items = category?.Items ?? filters.Catalog.Items;
        bool preset = category != null && query.Length > 0 && (category.Name.Contains(query,StringComparison.OrdinalIgnoreCase) ||
            category.Acronym.Contains(query,StringComparison.OrdinalIgnoreCase));
        visibleIds = items.Where(i => (preset || i.Matches(query)) && (!selectedOnly || byId[i.Id].IsEnabled)).Select(i => i.Id).ToList();
        subtitle = $"{category?.Name ?? "全部点位"}  ·  {visibleIds.Count} 种  ·  已选 {filters.Rows.Count(r => r.IsEnabled)} 种";
        if (state.GapFillModeEnabled)
            subtitle += !state.GapFillCatalogAvailable ? "  ·  名录不可用，普通点位已隐藏" :
                state.GapFillVisibleCount == 0 ? "  ·  没有符合查漏补缺的点位" : $"  ·  查漏补缺 {state.GapFillVisibleCount} 个";
        entries.Add(new("categories", "点位分类", category?.Name ?? "全部点位"));
        entries.Add(new("characters","角色预设"));
        entries.Add(new("weapons","武器预设"));
        entries.Add(new("selected","只看已选","",true,selectedOnly));
        entries.Add(new("enable","全选结果"));
        entries.Add(new("disable","清空结果"));
        entries.Add(new("gapFill", state.GapFillModeEnabled ? "查漏补缺 · 开" : "查漏补缺 · 关","仅显示探测仪无法发现的点位",true,state.GapFillModeEnabled));
        entries.Add(new("clear-search","重置搜索"));
        foreach (var id in visibleIds)
        {
            var row = byId[id];
            entries.Add(new("item:" + id,row.Name,row.IsEnabled ? "✓  已选" : row.Item.Category,true,row.IsEnabled,row.Item.IconPath));
        }
    }
    private void Select(int index)
    {
        selected = Math.Clamp(index,0,Math.Max(0,entries.Count-1));
        var row = selected / Math.Max(1,columns);
        first = Math.Clamp(first,Math.Max(0,row+1-lines),row);
        Draw();
    }
    public Task HandleGamepadAsync(GamepadAction action)
    {
        if (IsClosed || !CanInteract && prompt == null) return Task.CompletedTask;
        switch (action)
        {
            case GamepadAction.Back: return InvokeAsync("back");
            case GamepadAction.Accept: return InvokeAsync(entries.ElementAtOrDefault(selected)?.Key ?? "");
            case GamepadAction.Down: Select(selected+columns); break;
            case GamepadAction.Up: Select(selected-columns); break;
            case GamepadAction.Left: Select(selected-1); break;
            case GamepadAction.Right: Select(selected+1); break;
        }
        return Task.CompletedTask;
    }
    private async Task InvokeAsync(string key)
    {
        if (IsClosed || GetForegroundWindow()!=Handle) return;
        if (prompt != null)
        {
            if (key is "yes" or "no" or "cancel" or "back" or "close")
                Answer(key == "yes" ? true : key == "no" ? false : null);
            return;
        }
        if (!CanInteract || key.Length == 0) return;
        if (key is not ("close" or "back") && !entries.Any(e => e.Key == key && e.Enabled)) return;
        try
        {
            notice = "";
            switch (key)
            {
                case "back" when groupPage.Length > 0: groupPage = ""; query = ""; Render(true); return;
                case "categories": case "characters": case "weapons": groupPage = key; query = ""; break;
                case "all": category = null; query = groupPage = ""; break;
                case "clear-search": query = ""; selectedOnly = false; category = null; break;
                case "selected": selectedOnly = !selectedOnly; break;
                case "enable": case "disable":
                    if (!filters.SetEnabled(visibleIds,key == "enable")) SetNotice(filters.Message);
                    return;
                default:
                    if (key.StartsWith("item:",StringComparison.Ordinal))
                    {
                        var row = byId[key[5..]];
                        if (!filters.SetEnabled([row.Id],!row.IsEnabled)) SetNotice(filters.Message);
                        return;
                    }
                    if (key.StartsWith("group:",StringComparison.Ordinal))
                    {
                        category = Groups(groupPage).First(g => g.Key == key[6..]);
                        groupPage = query = "";
                        break;
                    }
                    await command(key); return;
            }
            Render(true);
        }
        catch (Exception error) { SetNotice("操作未完成，" + error.Message); core.ReportGamepadDiagnostic("game-tools-ui",error.GetType().Name); }
    }
}
