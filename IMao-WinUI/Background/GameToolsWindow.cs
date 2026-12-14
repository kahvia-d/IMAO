#nullable enable
using IMao_WinUI.Models;
namespace IMao_WinUI.Services;

// Owned by the service thread. Buttons describe intent only: the exact same
// MapToolsController performs the operations and checks native canvas sessions.
internal sealed partial class GameToolsWindow : IMapToolsSurface
{
    private readonly SynchronizationContext? owner=SynchronizationContext.Current;
    private string ButtonsForDevice(string text)
    {
        var layout=core.Configuration.GamepadButtonLayout;
        if (layout==GamepadButtonLayout.Auto && owner is GameServicePump pump) layout=pump.DetectedLayout;
        return GamepadLabels.Format(text,layout);
    }
    private readonly FilterSelectionService filters;
    private readonly CoreHostService core;
    private readonly Func<string, Task> command;
    private readonly Dictionary<string, FilterSelectionRow> byId;
    private RoutePlanningState state;
    private List<ToolEntry> entries = [];
    private List<string> visibleIds = [];
    private MapFilterGroup? category;
    private string mode = "", groupPage = "", query = "", name = "", title = "", subtitle = "", notice = "", loan = "";
    private bool selectedOnly, busy, returnFailed;
    private int selected, columns=1, gridStart;
    private bool Filtering => Page=="filter" && !returnFailed && prompt==null && CanvasTool=="pan";
    private TaskCompletionSource<bool?>? prompt;
    private bool farmQuestion;
    private nint game;
    public nint Handle { get; private set; }
    public string Page { get; private set; }
    public string CanvasTool { get; private set; } = "pan";
    public string HandRouteName => state.HandEditingRouteId.Length > 0 ? state.HandEditingRouteName : name;
    public bool HandFarmDialogOpen => prompt != null;
    public bool IsAnimating { get; private set; }
    public bool IsClosed => Handle == 0;
    public bool CanInteract => !IsClosed && !IsAnimating && (!busy || returnFailed);
    public event Action? GeometryChanged;
    public long SelectionVersion { get; private set; }

    internal GameToolsWindow(FilterSelectionService filters, CoreHostService core, Func<string,Task> command, string page)
    {
        this.filters = filters;
        this.core = core;
        this.command = command;
        state = core.RoutePlanning;
        byId = filters.Rows.ToDictionary(r => r.Id, StringComparer.Ordinal);
        category = filters.Catalog.Categories.FirstOrDefault(g => g.Name=="收集物");
        Page = page;
        CreatePanel();
        filters.Changed += FilterChanged;
    }

    private void FilterChanged(object? sender, EventArgs e)
    {
        void Update() { if (Filtering && !IsClosed) Render(); }
        if (owner!=null && owner!=SynchronizationContext.Current) owner.Post(_=>Update(),null);
        else Update();
    }
    public void Prepare(nint gameWindow) { game = gameWindow; Render(); }
    public Task<GamepadWindowActivationResult> ActivateAsync(nint source, CancellationToken token) =>
        GamepadWindowActivation.TryActivateAsync(Handle, source, () => ShowWindow(Handle, 5), token);
    public void SetBusy(bool value) { busy = value; Draw(); }
    public void SetNotice(string message) { notice = message; Draw(); }
    public void SetReturnFailed(string message) { returnFailed = true; notice = message; Render(true); }
    public void ShowPage(string page) { Page = page; CanvasTool = "pan"; groupPage = notice = ""; Render(true); }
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
        loan = active ? $"导航中只显示「{routeName}」用到的 {count} 种点位，退出导航后会恢复原来的筛选。自由点一直显示为编号小圈。" : "";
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
    public Task<bool?> ChooseFarmAsync() => Ask(true, "为此路线开启刷怪采集模式？", GameToolPages.FarmDescription);
    public async Task<bool> ConfirmDailyAsync(AutomaticRoute route) =>
        await Ask(false,"重置点位完成状态？",GameToolPages.ResetDescription(route)) == true;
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
            entries.Add(new("yes", farmQuestion ? "开启并绘制" : "重置"));
            if (farmQuestion) entries.Add(new("no", "不开启并绘制"));
            entries.Add(new("cancel", "取消"));
        }
        else if (returnFailed)
        {
            title = "返回游戏";
            subtitle = notice;
            entries.Add(new("back","重试"));
        }
        else
        {
            title = GameToolPages.Title(Page);
            if (CanvasTool!="pan") entries.Add(new("back","取消绘制"));
            else if (Page=="route") entries=GameToolPages.Route(state);
            else if (Page=="routes") entries=GameToolPages.Routes(state);
            else if (Page=="filter") RenderFilter();
            else
            {
                entries.Add(new("page:route",GameToolPages.Title("route")));
                entries.Add(new("page:filter",GameToolPages.Title("filter")));
            }
        }
        var retained = entries.FindIndex(e => e.Key == before);
        if (reset || retained < 0)
        {
            ++SelectionVersion; selected = scroll = 0;
            if (prompt!=null && !farmQuestion) selected=entries.FindIndex(e=>e.Key=="cancel");
            else if (Filtering && groupPage.Length>0 && entries.Count>gridStart)
                selected=Math.Max(gridStart,entries.FindIndex(gridStart,e=>e.Active));
            else selected=Math.Max(0,entries.FindIndex(e=>e.Enabled));
        }
        else selected = retained;
        if (pressed != null && entries.All(e => e.Key != pressed)) pressed = null;
        layoutDirty=true;
        LayoutForGame();
    }
    private IEnumerable<MapFilterGroup> Groups(string group) => group switch
    {
        "characters" => filters.Catalog.CharacterGroups,
        "weapons" => filters.Catalog.WeaponGroups,
        _ => filters.Catalog.Categories
    };
    private void RenderFilter()
    {
        title = GameToolPages.Title("filter");
        var isPreset = mode is "characters" or "weapons";
        var text = query.Trim();
        var groups = isPreset ? Groups(mode).Where(g => g.Matches(text)).ToArray() : [];
        if (isPreset && (category == null || !groups.Contains(category))) category = groups.FirstOrDefault();
        var items = category?.Items ?? (isPreset ? [] : filters.Catalog.Items);
        bool preset = isPreset && category != null && text.Length > 0 &&
            (category.Name.Contains(text,StringComparison.OrdinalIgnoreCase) ||
             category.Acronym.Contains(text,StringComparison.OrdinalIgnoreCase));
        visibleIds = items.Where(i => (preset || i.Matches(text)) && (!selectedOnly || byId[i.Id].IsEnabled)).Select(i => i.Id).ToList();
        subtitle = $"已选 {filters.Rows.Count(r => r.IsEnabled)} / {filters.Rows.Count} 类 · 当前 {visibleIds.Count} 类";
        string label = mode switch { "characters" => "角色预设", "weapons" => "武器预设", _ => category?.Name ?? "全部类型" };
        entries.Add(new("categories",label));
        if (isPreset) entries.Add(new("preset",category?.Name ?? "无匹配预设","",groups.Length > 0,false,category?.IconPath));
        entries.Add(new("selected","仅看已选","",true,selectedOnly));
        entries.Add(new("gapFill",state.GapFillModeEnabled ? "查漏补缺：开" : "查漏补缺：关","",true,state.GapFillModeEnabled));
        entries.Add(new("enable","全选当前结果","",visibleIds.Count > 0));
        entries.Add(new("disable","取消当前结果","",visibleIds.Count > 0));
        if (filters.CatalogWarning.Length > 0) entries.Add(new("warning","目录提示"));
        if (filters.IsSyncPending && !filters.IsSynchronizing) entries.Add(new("retry","重试同步"));
        entries.Add(new("search","搜索点位或材料名称"));
        if (query.Length > 0) entries.Add(new("clear-search","×"));
        gridStart = entries.Count;
        if (groupPage=="categories")
        {
            entries.Add(new("all","全部类型","",true,category==null && !isPreset));
            foreach (var group in Groups("categories"))
                entries.Add(new("group:"+group.Key,group.Name,"",true,category==group));
            entries.Add(new("characters","角色预设","",true,mode=="characters"));
            entries.Add(new("weapons","武器预设","",true,mode=="weapons"));
        }
        else if (groupPage=="preset")
        {
            foreach (var group in groups)
                entries.Add(new("group:"+group.Key,group.Name,"",true,category==group,group.IconPath));
        }
        else foreach (var id in visibleIds)
        {
            var row = byId[id];
            entries.Add(new("item:"+id,row.Name,"",true,row.IsEnabled,row.Item.IconPath));
        }
    }

    private void Select(int index)
    {
        selected = Math.Clamp(index,0,Math.Max(0,entries.Count-1));
        if (selected<slots.Length)
        {
            var slot=slots[selected];
            if (slot.Pinned) scroll=0;
            else
            {
                if (slot.Y+slot.H-scroll>limit) scroll=slot.Y+slot.H-limit;
                if (slot.Y-scroll<clipTop) scroll=slot.Y-clipTop;
                scroll=Math.Clamp(scroll,0,maxScroll);
            }
            PlaceEditor();
        }
        Draw();
    }
    private int Neighbor(GamepadAction action)
    {
        int delta=action is GamepadAction.Left or GamepadAction.Up ? -1 : 1;
        if (prompt!=null) return selected+delta;
        if (Filtering)
        {
            if (groupPage.Length>0) return Math.Clamp(selected+delta,Math.Min(gridStart,entries.Count-1),entries.Count-1);
            if (selected>=gridStart)
            {
                int next=selected+delta*(action is GamepadAction.Left or GamepadAction.Right ? 1 : columns);
                return next<gridStart ? 0 : next;
            }
            if (action==GamepadAction.Down && entries.Count>gridStart) return gridStart;
            var tools=Enumerable.Range(0,gridStart).Where(i=>entries[i].Enabled && entries[i].Key!="clear-search")
                .OrderBy(i=>entries[i].Key=="search"?-1:i).ToList();
            return tools[Math.Clamp(tools.IndexOf(selected)+delta,0,tools.Count-1)];
        }
        if (selected>=slots.Length) return 0;
        var current=slots[selected];
        var offsets=slots.Select((s,i)=>entries[i].Enabled ?
            (s.X-current.X+(s.W-current.W)/2.0,s.Y-current.Y+(s.H-current.H)/2.0) : (0d,0d)).ToArray();
        int at=GamepadDirectionSelection.Select(offsets,action,selected);
        if (at>=0) return at;
        for (int i=selected+delta;i>=0 && i<entries.Count;i+=delta) if (entries[i].Enabled) return i;
        return selected;
    }
    public Task HandleGamepadAsync(GamepadAction action)
    {
        if (IsClosed || !CanInteract && prompt == null) return Task.CompletedTask;
        if (GetFocus()==edit) SetFocus(Handle);
        switch (action)
        {
            case GamepadAction.Back: return InvokeAsync("back");
            case GamepadAction.Accept: return InvokeAsync(entries.ElementAtOrDefault(selected)?.Key ?? "");
            case GamepadAction.Down: case GamepadAction.Up: case GamepadAction.Left: case GamepadAction.Right:
                Select(Neighbor(action)); break;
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
        if (key is not ("close" or "back") && !(Filtering && (key is "characters" or "weapons" or "clear-search")) &&
            !entries.Any(e => e.Key == key && e.Enabled)) return;
        try
        {
            notice = "";
            switch (key)
            {
                case "back" when groupPage.Length>0: groupPage=""; break;
                case "categories": case "preset": groupPage=groupPage==key?"":key; break;
                case "characters": case "weapons": mode=key; category=null; groupPage=""; break;
                case "all": category=null; groupPage=mode=""; break;
                case "search": ActivateEditor(); return;
                case "retry": filters.RetrySynchronization(); return;
                case "warning": SetNotice(filters.CatalogWarning); return;
                case "clear-search": query=""; break;
                case "selected": groupPage=""; selectedOnly = !selectedOnly; break;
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
                        if (groupPage=="categories") mode="";
                        category=Groups(mode).First(g=>g.Key==key[6..]);
                        groupPage="";
                        break;
                    }
                    await command(key); return;
            }
            Render(key!="selected");
            if (Filtering && groupPage.Length==0 && (key=="back" || key.StartsWith("group:")) && mode.Length>0)
                Select(entries.FindIndex(e=>e.Key=="preset"));
        }
        catch (Exception error) { SetNotice("操作未完成，" + error.Message); core.ReportGamepadDiagnostic("game-tools-ui",error.GetType().Name); }
    }
}
