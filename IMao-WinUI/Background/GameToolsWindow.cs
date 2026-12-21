using IMao_WinUI.Core.Helpers;
#nullable enable
using IMao_WinUI.Models;
namespace IMao_WinUI.Services;

// Owned by the service thread. Buttons describe intent only: the exact same
// MapToolsController performs the operations and checks native canvas sessions.
internal sealed partial class GameToolsWindow : IMapToolsSurface
{
    private readonly SynchronizationContext? owner=SynchronizationContext.Current;
    internal void RefreshPadHints() { if (!IsClosed) Render(); }
    private string ButtonsForDevice(string text)
    {
        var layout=core.Configuration.GamepadButtonLayout;
        if (layout==GamepadButtonLayout.Auto && owner is GameServicePump pump) layout=pump.DetectedLayout;
        return GamepadLabels.Format(text,layout);
    }
    private readonly Func<FilterSelectionService> loadFilters;
    private FilterSelectionService? loaded;
    private FilterSelectionService filters => loaded ?? throw new InvalidOperationException(UiText.Get("筛选目录尚未初始化"));
    private readonly CoreHostService core;
    private readonly Func<string, Task> command;
    private Dictionary<string, FilterSelectionRow> byId = [];
    private RoutePlanningState state;
    private List<ToolEntry> entries = [];
    private List<string> visibleIds = [];
    private MapFilterGroup? category;
    private EnemyFilter enemyFilter = new();
    private EnemyFilter? enemyDraft;
    public bool EditingEnemy => Filtering && groupPage == "enemy";
    private EnemyPadFeedback enemyFeedback;
    public void SetEnemyPadFeedback(EnemyPadFeedback feedback)
    {
        enemyFeedback = feedback;
        if (!IsClosed && Filtering) Draw();
    }
    private string mode = "", groupPage = "", query = "", name = "", title = "", subtitle = "", notice = "", loan = "";
    private bool selectedOnly, busy, returnFailed;
    private int selected, columns=1, gridStart;
    private string gridReturn="categories";
    private bool usingPad;
    private string FilterHint => filters.GamepadHint(groupPage.Length==0 && selected>=gridStart ? selected-gridStart : -1,visibleIds.Count);
    private string SearchHint => mode is "characters" or "weapons" ? filters.PresetSearch : filters.ItemSearch;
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
        : this(()=>filters,core,command,page) { }
    internal GameToolsWindow(Func<FilterSelectionService> loadFilters, CoreHostService core, Func<string,Task> command, string page)
    {
        this.loadFilters = loadFilters;
        this.core = core;
        this.command = command;
        state = core.RoutePlanning;
        Page = page;
        CreatePanel();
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
    public void ShowPage(string page) { Page = page; CanvasTool = "pan"; groupPage = notice = ""; enemyDraft = null; Render(true); }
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
        loan = active ? UiText.Format($"导航中只显示「{routeName}」用到的 {count} 种点位，退出导航后会恢复原来的筛选。自由点一直显示为编号小圈。") : "";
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
    public Task<bool?> ChooseFarmAsync() => Ask(true, UiText.Get("为此路线开启刷怪采集模式？"), GameToolPages.FarmDescription);
    public async Task<bool> ConfirmDailyAsync(AutomaticRoute route) =>
        await Ask(false,UiText.Get("重置点位完成状态？"),GameToolPages.ResetDescription(route)) == true;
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
        ClearHover();
        var before = entries.ElementAtOrDefault(selected)?.Key;
        entries = [];
        if (prompt != null)
        {
            entries.Add(new("yes", farmQuestion ? UiText.Get("开启并绘制") : UiText.Get("重置")));
            if (farmQuestion) entries.Add(new("no", UiText.Get("不开启并绘制")));
            entries.Add(new("cancel", UiText.Get("取消")));
        }
        else if (returnFailed)
        {
            title = UiText.Get("返回游戏");
            subtitle = notice;
            entries.Add(new("back",UiText.Get("重试")));
        }
        else
        {
            title = GameToolPages.Title(Page);
            if (CanvasTool!="pan") entries.Add(new("back",UiText.Get("取消绘制")));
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
            else if (Filtering && !EditingEnemy && groupPage.Length>0 && entries.Count>gridStart)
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
        if (loaded is null)
        {
            var selection=loadFilters();
            byId=selection.Rows.ToDictionary(r=>r.Id,StringComparer.Ordinal);
            category=selection.Catalog.Categories.FirstOrDefault(g=>g.Name=="收集物");
            loaded=selection;
            selection.Changed+=FilterChanged;
        }
        title = filters.L(GameToolPages.Title("filter"),"Point filter");
        var isPreset = mode is "characters" or "weapons";
        var text = query.Trim();
        var groups = isPreset ? Groups(mode).Where(g => g.Matches(text)).ToArray() : [];
        if (isPreset && (category == null || !groups.Contains(category))) category = groups.FirstOrDefault();
        var items = category?.Items ?? (isPreset ? [] : filters.Catalog.Items);
        bool preset = isPreset && category != null && text.Length > 0 &&
            (category.Name.Contains(text,StringComparison.OrdinalIgnoreCase) ||
             GameText.InEnglish(category.Name).Contains(text,StringComparison.OrdinalIgnoreCase) ||
             category.Acronym.Contains(text,StringComparison.OrdinalIgnoreCase));
        bool enemy = category?.Key == EnemyFilter.CategoryKey && filters.Catalog.EnemyOptions.Count > 0;
        var candidates = items.Where(i => (preset || i.Matches(text)) && (!selectedOnly || byId[i.Id].IsEnabled));
        string enemyTitle = filters.L("敌人筛选", "Enemy filters");
        if (EditingEnemy && enemyDraft != null)
        {
            title = enemyTitle;
            gridStart = 0;
            foreach (var option in filters.Catalog.EnemyOptions)
                entries.Add(new("facet:" + option.Key, option.Label(filters.English), Active: enemyDraft.Contains(option), Icon: option.Icon));
            int count = candidates.Count(enemyDraft.Matches);
            entries.Add(new("resetEnemy", filters.L("长按重置", "Hold to reset")));
            entries.Add(new("applyEnemy", filters.L($"应用 · {count} 类敌人", $"Apply · {count} types"), Active: true));
            return;
        }
        if (enemy) candidates = candidates.Where(enemyFilter.Matches);
        visibleIds = candidates.Select(i => i.Id).ToList();
        subtitle = filters.Summary(visibleIds.Count);
        string label = mode switch { "characters" => filters.Characters, "weapons" => filters.Weapons, _ => category==null ? filters.AllCategories : filters.CategoryLabel(category.Name) };
        entries.Add(new("categories",label));
        if (enemy)
            entries.Add(new("enemy",enemyTitle + (enemyFilter.Count > 0 ? $" · {enemyFilter.Count}" : ""), Active: enemyFilter.Count > 0));
        if (isPreset) entries.Add(new("preset",category?.DisplayName ?? UiText.Get("无匹配预设"),"",groups.Length > 0,false,category?.IconPath));
        entries.Add(new("selected",filters.SelectedOnly,"",true,selectedOnly));
        entries.Add(new("gapFill",state.GapFillModeEnabled ? UiText.Get("查漏补缺：开") : UiText.Get("查漏补缺：关"),"",true,state.GapFillModeEnabled));
        if (enemy && enemyFilter.Count > 0)
        {
            foreach (var option in filters.Catalog.EnemyOptions.Where(enemyFilter.Contains))
                entries.Add(new("remove:" + option.Key, option.Label(filters.English) + " ×"));
            if (enemyFilter.Count > 1) entries.Add(new("clearEnemy",filters.L("清空条件","Clear filters")));
        }
        entries.Add(new("enable",filters.EnableResults,"",visibleIds.Any(id=>!byId[id].IsEnabled)));
        entries.Add(new("disable",filters.DisableResults,"",visibleIds.Any(id=>byId[id].IsEnabled)));
        if (filters.CatalogWarning.Length > 0) entries.Add(new("warning",UiText.Get("目录提示")));
        if (filters.IsSyncPending && !filters.IsSynchronizing) entries.Add(new("retry",filters.L("重试同步","Retry sync")));
        entries.Add(new("search",SearchHint));
        if (query.Length > 0) entries.Add(new("clear-search","×"));
        gridStart = entries.Count;
        if (groupPage=="categories")
        {
            entries.Add(new("all",filters.AllCategories,"",true,category==null && !isPreset));
            foreach (var group in Groups("categories"))
                entries.Add(new("group:"+group.Key,filters.CategoryLabel(group.Name),"",true,category==group));
            if (filters.Catalog.CharacterGroups.Count>0) entries.Add(new("characters",filters.Characters,"",true,mode=="characters"));
            if (filters.Catalog.WeaponGroups.Count>0) entries.Add(new("weapons",filters.Weapons,"",true,mode=="weapons"));
        }
        else if (groupPage=="preset")
        {
            foreach (var group in groups)
                entries.Add(new("group:"+group.Key,group.DisplayName,"",true,category==group,group.IconPath));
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
            if (slot.Pinned) { if (!EditingEnemy) scroll=0; }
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
            if (EditingEnemy)
            {
                int footer = entries.Count - 2;
                if (action is GamepadAction.Left or GamepadAction.Right)
                    return Math.Clamp(selected + delta, 0, entries.Count - 1);
                if (selected >= footer) return delta < 0 ? footer - 1 : entries.Count - 1;
                var currentSlot = slots[selected];
                var next = Enumerable.Range(0,footer).Where(i => (slots[i].Y-currentSlot.Y)*delta > 0)
                    .OrderBy(i => Math.Abs(slots[i].Y-currentSlot.Y)).ThenBy(i => Math.Abs(slots[i].X-currentSlot.X))
                    .FirstOrDefault(delta < 0 ? 0 : entries.Count - 1);
                return next;
            }
            if (groupPage.Length>0) return Math.Clamp(selected+delta,Math.Min(gridStart,entries.Count-1),entries.Count-1);
            if (selected>=gridStart)
            {
                int next=selected+delta*(action is GamepadAction.Left or GamepadAction.Right ? 1 : columns);
                return next<gridStart ? Math.Max(0,entries.FindIndex(e=>e.Key==gridReturn && e.Enabled)) : next;
            }
            if (action==GamepadAction.Down && entries.Count>gridStart)
            {
                gridReturn=entries[selected].Key;
                return gridStart;
            }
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
        usingPad=true;
        ClearHover();
        if (GetFocus()==edit) SetFocus(Handle);
        switch (action)
        {
            case GamepadAction.ResetEnemyFilters when EditingEnemy: return InvokeAsync("resetEnemy");
            case GamepadAction.ApplyEnemyFilters when EditingEnemy: return InvokeAsync("applyEnemy");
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
            var picker=groupPage;
            if (EditingEnemy && enemyDraft != null)
            {
                switch (key)
                {
                    case "resetEnemy": enemyDraft.Clear(); Render(); return;
                    case "applyEnemy": enemyFilter = enemyDraft; break;
                    case "back": case "close": break;
                    default:
                        if (key.StartsWith("facet:", StringComparison.Ordinal))
                            enemyDraft.Toggle(filters.Catalog.EnemyOptions.First(o => o.Key == key[6..]));
                        Render();
                        return;
                }
                groupPage = "";
                enemyDraft = null;
                Render(true);
                Select(entries.FindIndex(e => e.Key == "enemy"));
                return;
            }
            switch (key)
            {
                case "enemy": enemyDraft=enemyFilter.Copy(); groupPage="enemy"; break;
                case "clearEnemy": enemyFilter.Clear(); groupPage=""; break;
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
                    if (key.StartsWith("remove:", StringComparison.Ordinal))
                    {
                        enemyFilter.Toggle(filters.Catalog.EnemyOptions.First(o => o.Key == key[7..]));
                        groupPage="";
                        break;
                    }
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
            if (Filtering && picker.Length>0 && groupPage.Length==0 && (key=="back" || key.StartsWith("group:") || key is "characters" or "weapons" or "all"))
                Select(entries.FindIndex(e=>e.Key==picker));
        }
        catch (Exception error) { SetNotice(UiText.Get("操作未完成，") + error.Message); core.ReportGamepadDiagnostic("game-tools-ui",error.GetType().Name); }
    }
}
