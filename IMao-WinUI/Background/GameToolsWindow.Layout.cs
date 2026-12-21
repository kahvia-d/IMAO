using IMao_WinUI.Core.Helpers;
#nullable enable
using IMao_WinUI.Models;

namespace IMao_WinUI.Services;

internal sealed partial class GameToolsWindow
{
    // Logical coordinates, before scrolling. Navigation, hit testing and paint
    // consume the same slots, so a wrapped row never changes the command hit.
    private readonly record struct Slot(int X,int Y,int W,int H,bool Pinned=false)
    {
        public int End => X+W;
        public int Bottom => Y+H;
    }
    private readonly record struct Caption(Slot Area,string Text,int Size,bool Accent=false, string? Icon=null);
    private Slot[] slots=[];
    private readonly List<Caption> captions=[];
    private Slot editor,back,close;
    private int clipTop,limit,scroll,maxScroll;
    private bool layoutDirty=true;
    private int LogicalWidth => (int)Math.Round(width/scale);
    private int LogicalHeight => (int)Math.Round(height/scale);
    private static int Units(string text,int size) =>
        (int)Math.Ceiling(text.Sum(c=>c<=127 ? 0.57 : 1.0)*size);
    private Slot Visible(Slot s) => s.Pinned ? s : s with {Y=s.Y-scroll};

    private void Arrange()
    {
        layoutDirty=false;
        hover=-1;
        slots=new Slot[entries.Count];
        captions.Clear();
        editor=default;
        int w=LogicalWidth, right=w-19, available=right-19;
        back=new(19,19,42,40,true);
        close=new(right-42,19,42,40,true);
        clipTop=69;
        limit=LogicalHeight-48;
        int y=clipTop;
        void Line(string text,int size=15,int gap=9)
        {
            if (text.Length==0) return;
            int lines=text.Split('\n').Sum(part=>Math.Max(1,(Units(part,size)+available-1)/available));
            int h=lines*(size+6);
            captions.Add(new(new(19,y,available,h),text,size));
            y+=h+gap;
        }
        void Buttons(Func<string,bool> include)
        {
            int x=19;
            for(int i=0;i<entries.Count;i++)
            {
                var e=entries[i];
                if (!include(e.Key)) continue;
                int span=Math.Min(available,Units(e.Label,18)+30);
                if (x+span>right) { x=19; y+=48; }
                slots[i]=new(x,y,span,40);
                x+=span+8;
            }
            if (x>19) y+=49;
        }
        void Kinds(SavedAutomaticRoute saved,int indent)
        {
            int x=19+indent;
            if (saved.Kinds.Length==0)
            {
                captions.Add(new(new(x,y,available-indent*2,21),saved.HandDrawn ?
                    UiText.Get("自由点 · ")+(saved.RouteCategory=="collectible"?UiText.Get("收集物"):UiText.Get("每日刷新")) : UiText.Get("无点位类型"),13));
                y+=22;
                return;
            }
            foreach (var kind in saved.Kinds)
            {
                int span=Math.Min(available-indent*2,Units(kind.Label,13)+34);
                if (x+span>right-indent) { x=19+indent; y+=26; }
                captions.Add(new(new(x,y,span,24),kind.Label,13,false,kind.IconPath));
                x+=span;
            }
            y+=26;
        }

        if (prompt!=null || returnFailed)
        {
            Line(subtitle);
            Buttons(_=>true);
        }
        else if (Page=="home")
        {
            int span=Math.Min(254,available);
            bool stack=w<560;
            slots[0]=new(19,y,span,82);
            slots[1]=new(stack?19:19+span+12,y+(stack?94:0),span,82);
            y=slots[1].Bottom;
        }
        else if (Page=="route")
        {
            var (summary,status)=GameToolPages.Description(state,CanvasTool);
            Line(summary,18,CanvasTool=="pan"?10:6);
            Line(ButtonsForDevice(status),15,CanvasTool=="pan"?12:0);
            if (CanvasTool=="pan") Buttons(_=>true);
        }
        else if (Filtering)
        {
            y=EditingEnemy ? ArrangeEnemy(right) : ArrangeFilter(right);
        }
        else if (Page=="routes")
        {
            Line(GameToolPages.Current(state),18);
            Line(loan,14);
            if (state.CurrentRoute is { } current)
            {
                var saved=state.SavedRoutes.FirstOrDefault(s=>s.Id==current.Id);
                Line(UiText.Format($"{current.Stops.Length} 个点 · {saved?.KindLabel ?? UiText.Get("无点位类型")}"),14);
                if (saved?.Kinds.Length>0) Kinds(saved,0);
            }
            Buttons(k=>k is "list" or "page:route" or "saveCurrent" or "deleteCurrent" or "resetDaily" || k.StartsWith("edit:"));
            var group=state.Collections.FirstOrDefault(c=>c.Id==state.CurrentCollection);
            var mine=state.SavedRoutes.Where(r=>r.Collection==state.CurrentCollection).ToArray();
            int rest=state.SavedRoutes.Length-mine.Length;
            Line(UiText.Format($"「{group?.Name ?? UiText.Get("默认合集")}」里的路线（{mine.Length} 条）")+(rest>0?UiText.Format($" · 其它合集 {rest} 条"):""),16);
            if (mine.Length==0) Line(rest==0?UiText.Get("还没有保存的路线。生成预览后可以「保存这条路线」，或在大地图上手绘一条。"):UiText.Get("这个合集里还没有路线。"),14);
            Line(UiText.Get("合集"),16);
            Buttons(k=>k.StartsWith("collection:"));
            slots[entries.FindIndex(e=>e.Key=="autoRotate")]=new(19,y,Math.Min(270,available),32);
            y+=42;
            int at=entries.FindIndex(e=>e.Key=="autoRotate")+1;
            foreach (var saved in mine)
            {
                int start=y;
                y+=54;
                Kinds(saved,14);
                slots[at++]=new(19,start,available,y-start+8);
                y+=18;
            }
            Line(UiText.Get("手绘路线"),16);
            Line(GameToolPages.Drawing(state,RuntimeConfiguration.HotkeyName(core.Configuration.ManualRouteKey)),14);
            editor=new(19,y,Math.Min(280,available),34);
            y+=43;
            Buttons(k=>k.StartsWith("hand"));
        }
        maxScroll=Math.Max(0,y-limit);
        scroll=Math.Clamp(scroll,0,maxScroll);
    }

    private int ArrangeEnemy(int right)
    {
        int available = right - 19;
        int cols = Math.Clamp((available + 6) / (filters.English ? 205 : 158), 1, 4);
        if (!filters.English && available >= 258) cols = Math.Max(2, cols);
        int cell = (available + 6) / cols - 6;
        int height = filters.English ? 54 : cell < 148 ? 48 : 38;
        int i = 0, y = clipTop;
        foreach (var group in filters.Catalog.EnemyOptions.GroupBy(o => o.Facet))
        {
            captions.Add(new(new(19,y,available,28),EnemyFilter.Heading(group.Key,filters.English),15));
            y += 32;
            int offset = 0;
            foreach (var _ in group)
            {
                slots[i++] = new(19 + offset % cols * (cell + 6), y + offset / cols * (height + 6), cell, height);
                ++offset;
            }
            y += ((offset + cols - 1) / cols) * (height + 6) + 7;
        }
        limit -= 52;
        int reset = Math.Min(filters.English ? 168 : 144, (available-8)*45/100);
        slots[i++] = new(19,limit+8,reset,40,true);
        slots[i] = new(19+reset+8,limit+8,available-reset-8,40,true);
        return y;
    }

    private int ArrangeFilter(int right)
    {
        int x=19,y=75;
        void Tool(string key,int span)
        {
            int i=entries.FindIndex(e=>e.Key==key);
            if (i<0) return;
            if (x+span>right) { x=19; y+=39; }
            slots[i]=new(x,y,span,32,true);
            x+=span+8;
        }
        bool english=filters.English;
        Tool("search",Math.Min(english && mode.Length>0?320:260,right-19));
        editor=slots[entries.FindIndex(e=>e.Key=="search")];
        int clear=entries.FindIndex(e=>e.Key=="clear-search");
        if (clear>=0) slots[clear]=new(editor.End-30,editor.Y,30,32,true);
        bool enemy = entries.Any(e => e.Key == "enemy");
        Tool("categories",enemy && !english ? 134 : 196);
        Tool("enemy",english?164:120);
        Tool("preset",160);
        Tool("selected",english?115:80);
        Tool("gapFill",109);
        if (enemy && enemyFilter.Count > 0)
        {
            x=19; y+=39;
            foreach (var chip in entries.Where(e => e.Key.StartsWith("remove:",StringComparison.Ordinal) || e.Key=="clearEnemy"))
                Tool(chip.Key, Math.Min(right-19,Units(chip.Label,14)+24));
        }
        x=19; y+=39;
        Tool("enable",english?120:106);
        Tool("disable",english?120:106);
        int summaryWidth=english?225:195;
        if (x+summaryWidth+4>right) { x=19; y+=39; }
        captions.Add(new(new(x,y,summaryWidth,32,true),subtitle,13,true));
        x+=summaryWidth+8;
        Tool("warning",82);
        if (x+135>right) { x=19; y+=36; }
        int statusWidth=Math.Min(right-x,Math.Max(135,Units(filters.Message,13)+8));
        captions.Add(new(new(x,y,statusWidth,32,true),filters.Message,13));
        x+=statusWidth+8;
        Tool("retry",82);
        y+=45;
        if (state.GapFillModeEnabled)
        {
            string status=!state.GapFillCatalogAvailable?UiText.Get("查漏补缺名录不可用，普通点位已隐藏。关闭此模式可恢复显示。"):
                state.GapFillVisibleCount==0?UiText.Get("当前筛选下没有已收录的查漏补缺点位。"):UiText.Format($"查漏补缺 {state.GapFillVisibleCount} 个。");
            string explanation=status+UiText.Get("  查漏补缺点位取自 B 站 UP 主又肝又氪ya，欢迎大家关注催更。");
            int lines=(Units(explanation,13)+right-20)/(right-19);
            captions.Add(new(new(19,y,right-19,lines*21,true),explanation,13));
            y+=lines*21+7;
        }
        // On very small viewports scroll the whole page rather than cover the results.
        if (y>limit-89)
        {
            for (int i=0;i<gridStart;i++) slots[i]=slots[i] with {Pinned=false};
            editor=editor with {Pinned=false};
            for (int i=0;i<captions.Count;i++) captions[i]=captions[i] with {Area=captions[i].Area with {Pinned=false}};
        }
        else clipTop=y;
        bool menu=groupPage.Length>0;
        int span=right-19;
        columns=menu ? 1 : Math.Max(1,(span+8)/232);
        int cell=menu?Math.Min(340,span):Math.Min(224,(span+8)/columns-8);
        int start=menu ? Math.Min(right-cell,slots[entries.FindIndex(e=>e.Key==groupPage)].X) : 19;
        for (int i=gridStart;i<entries.Count;i++)
        {
            var offset=i-gridStart;
            slots[i]=new(start+offset%columns*(cell+8),y+offset/columns*(menu?42:96),cell,menu?38:88);
        }
        if (entries.Count>gridStart) return slots[^1].Bottom;
        captions.Add(new(new(19,y+12,span,32),filters.EmptyResults,15));
        return y+44;
    }
}
