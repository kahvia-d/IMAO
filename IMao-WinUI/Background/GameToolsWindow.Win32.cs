using IMao_WinUI.Core.Helpers;
#nullable enable
using IMao_WinUI.Models;
using System.Runtime.InteropServices;
using System.Text;
namespace IMao_WinUI.Services;

internal sealed partial class GameToolsWindow
{
    private const string WindowClass = "IMao.GameTools";
    private static readonly WindowProcedure procedure = Dispatch;
    [ThreadStatic] private static GameToolsWindow? active;
    private readonly Dictionary<string,nint> images = new(StringComparer.OrdinalIgnoreCase);
    private nint imaging, edit, editFont, backgroundBrush;
    private int iconPixels;
    private bool reportedShapeFailure;
    private double scale = 1;
    private int width, height, fontPixels, hover = -1;
    private string? pressed;
    private bool tooltip;
    private bool HasTooltip(int hit) => Filtering && hit>=0 && hit<entries.Count &&
        (entries[hit].Key=="gapFill" || groupPage.Length==0 && hit>=gridStart);
    private string TooltipText => !tooltip || !HasTooltip(hover) ? "" :
        entries[hover].Key=="gapFill" ? GameToolPages.GapFillDescription : byId[visibleIds[hover-gridStart]].Detail;
    [StructLayout(LayoutKind.Sequential)]
    private struct MouseTracking { public uint Size,Flags; public nint Window; public uint Delay; }
    [DllImport("user32.dll",ExactSpelling=true)] private static extern bool TrackMouseEvent(ref MouseTracking data);
    private void ClearHover() { hover=-1; tooltip=false; }
    private void Hover(int hit)
    {
        if (hover==hit) return;
        hover=hit;
        tooltip=false;
        var tracking=new MouseTracking
        {
            Size=(uint)Marshal.SizeOf<MouseTracking>(), Window=Handle,
            Flags=HasTooltip(hit)?3u:2u, Delay=450
        };
        if (!TrackMouseEvent(ref tracking)) core.ReportGamepadDiagnostic("game-tools-hover-failed");
        Draw();
    }
    private bool syncing;
    private Rect position;
    private int S(int value) => (int)Math.Round(value*scale);
    private void CreatePanel()
    {
        if (active != null) throw new InvalidOperationException(UiText.Get("已有工具台窗口"));
        var cls = new Class { Instance = GetModuleHandleW(null), Cursor = LoadCursorW(0,32512),
            Name = WindowClass, Proc = Marshal.GetFunctionPointerForDelegate(procedure) };
        if (RegisterClassW(ref cls)==0 && Marshal.GetLastWin32Error()!=1410) throw new InvalidOperationException(UiText.Get("无法登记工具台"));
        Handle = CreateWindowExW(0x88,WindowClass,UiText.Get("地图工具台 · IMao"),0x82000000,0,0,1,1,0,0,cls.Instance,0);
        if (Handle==0) throw new InvalidOperationException(UiText.Get("无法创建工具台"));
        active = this;
        int round = 2;
        DwmSetWindowAttribute(Handle,33,ref round,4);
        edit = CreateWindowExW(0,"EDIT","",0x40000080,0,0,1,1,Handle,101,cls.Instance,0);
        if (edit==0) { Close(); throw new InvalidOperationException(UiText.Get("无法创建输入框")); }
        SendMessageW(edit,0xc5,80,0);
        backgroundBrush = CreateSolidBrush(Color(0x181f2c));
    }
    public void Close()
    {
        if (IsClosed) return;
        if (loaded is not null) loaded.Changed -= FilterChanged;
        var old = Handle;
        Handle = 0;
        active = null;
        if (prompt != null) Answer(null);
        DestroyWindow(old);
        if (editFont!=0) DeleteObject(editFont);
        if (backgroundBrush!=0) DeleteObject(backgroundBrush);
        ReleaseImages();
        if (imaging!=0) GdiplusShutdown(imaging);
    }
    private void ReleaseImages()
    {
        foreach (var image in images.Values) if (image!=0) GdipDisposeImage(image);
        images.Clear();
    }
    public object PhysicalBounds()
    {
        if (!GetWindowRect(Handle,out var r)) throw new InvalidOperationException(UiText.Get("无法读取工具台位置"));
        return new { left=r.X, top=r.Y, right=r.Right, bottom=r.Bottom };
    }
    public bool LayoutForGame()
    {
        if (game==0 || IsClosed || !GetClientRect(game,out var rect)) return false;
        Point p=default;
        if (!ClientToScreen(game,ref p) || rect.Right<100 || rect.Bottom<100) return false;
        var oldScale=scale;
        scale=Math.Min(OverlayUiScale.Effective(GetDpiForWindow(game),rect.Right,rect.Bottom,core.Configuration.ToolsScalePercent),
            Math.Min(rect.Right/480.0,rect.Bottom/420.0));
        (width,height,int bottomInset)=GameToolPages.Measure(prompt!=null?"home":Page,CanvasTool,rect.Right,rect.Bottom,scale);
        if (prompt!=null) height=Math.Min(S(310),rect.Bottom-bottomInset);
        var next=new Rect(p.X+(rect.Right-width)/2,p.Y+rect.Bottom-bottomInset-height,width,height);
        bool changed=position!=next || scale!=oldScale;
        if (!changed && !layoutDirty) return false;
        Arrange();
        if (changed)
        {
            position=next;
            if (!IsAnimating) ApplyBounds(next);
        }
        Select(selected);
        return changed;
    }
    // Bounds here are x,y,width,height, like SetWindowPos, not a screen RECT.
    private void ApplyBounds(Rect bounds)
    {
        if (!SetWindowPos(Handle,-1,bounds.X,bounds.Y,bounds.Right,bounds.Bottom,0x10))
            throw new InvalidOperationException(UiText.Get("无法放置工具台"));
        GeometryChanged?.Invoke();
    }
    public async Task AnimateAsync(bool expanding,CancellationToken token)
    {
        if (IsClosed || !SystemParametersInfoW(0x1042,0,out var enabled,0) || enabled==0) return;
        IsAnimating=true;
        ShowWindow(edit,0);
        var start=Environment.TickCount64;
        try
        {
            while (!IsClosed)
            {
                token.ThrowIfCancellationRequested();
                double t=Math.Min(1,(Environment.TickCount64-start)/(expanding?180.0:160.0));
                double progress=expanding ? 1-Math.Pow(1-t,3) : Math.Pow(1-t,3);
                int span=S(56);
                int w=span+(int)Math.Round((width-span)*progress), h=span+(int)Math.Round((height-span)*progress);
                ApplyBounds(new(position.X+(width-w)/2,position.Y+height-h,w,h));
                Draw();
                if (t>=1) break;
                await Task.Delay(16,token);
            }
        }
        finally
        {
            IsAnimating=false;
            if (!IsClosed && expanding) { ApplyBounds(position); PlaceEditor(); Draw(); }
        }
    }
    private void ActivateEditor()
    {
        PlaceEditor(true);
        SetFocus(edit);
    }
    private void PlaceEditor(bool activate=false)
    {
        var r=Visible(editor);
        if (IsClosed) return;
        string text=Filtering?query:HandRouteName;
        bool show=!IsAnimating && editor.W>0 && (editor.Pinned || r.Y>=clipTop && r.Bottom<=limit) &&
            (activate || GetFocus()==edit || text.Length!=0);
        if (show)
        {
            if (editFont==0 || fontPixels!=S(14))
            {
                fontPixels=S(14);
                var font=Font(14,false);
                SendMessageW(edit,0x30,font,1);
                if (editFont!=0) DeleteObject(editFont);
                editFont=font;
            }
            SetWindowPos(edit,0,S(r.X+9),S(r.Y+(r.H-20)/2),S(r.W-(Filtering && query.Length>0?40:18)),S(20),0x14);
            if (EditText()!=text)
            {
                syncing=true;
                try { SetWindowTextW(edit,text); }
                finally { syncing=false; }
            }
            SendMessageW(edit,0xcf,Page=="routes" && state.HandEditingRouteId.Length>0?1:0,0);
        }
        if (show!=IsWindowVisible(edit)) ShowWindow(edit,show?4:0);
    }
    private string EditText()
    {
        var value=new StringBuilder(82);
        GetWindowTextW(edit,value,value.Capacity);
        return value.ToString();
    }
    private int Hit(nint at)
    {
        int x=unchecked((short)at), y=unchecked((short)(at>>16));
        bool Inside(Slot r) => x>=S(r.X) && x<S(r.End) && y>=S(r.Y) && y<S(r.Bottom);
        if (Inside(close)) return -2;
        if (Inside(back)) return -3;
        if (!Filtering && editor.W>0 && y>=S(clipTop) && y<S(limit) && Inside(Visible(editor))) return -4;
        for (int i=slots.Length-1;i>=0;i--)
        {
            var r=Visible(slots[i]);
            if (r.W>0 && (r.Pinned || y>=S(clipTop) && y<S(limit)) && Inside(r)) return i;
        }
        return -1;
    }
    private string? At(int hit) => hit switch
    {
        -2=>"close", -3=>"back", >=0=>entries.ElementAtOrDefault(hit)?.Key, _=>null
    };
    private void Wheel(int direction)
    {
        scroll=Math.Clamp(scroll+direction*(Filtering && groupPage.Length==0?96:48),0,maxScroll);
        ClearHover(); pressed=null;
        PlaceEditor();
        Draw();
    }
    private void Draw() { if (!IsClosed) InvalidateRect(Handle,0,false); }

    private static nint Dispatch(nint h,uint msg,nint w,nint l)
    {
        if (active is { } self && self.Handle==h) try
        {
            switch (msg)
            {
                case 0x0f:
                    var dc=BeginPaint(h,out var info);
                    try { self.Paint(dc); } finally { EndPaint(h,ref info); }
                    return 0;
                case 0x318: self.Paint(w); return 0;
                case 0x14: return 1;
                case 0x10: _=self.InvokeAsync("close");return 0;
                case 0x138: case 0x133:
                    SetTextColor(w,Color(0xf2efe9)); SetBkColor(w,Color(0x181f2c));return self.backgroundBrush;
                case 0x111 when l==self.edit && (w>>16)==0x200:
                    if (self.EditText().Length==0) ShowWindow(self.edit,0);
                    self.Draw();
                    return 0;
                case 0x111 when l==self.edit && (w>>16)==0x300 && !self.syncing:
                    if (self.Filtering) { self.query=self.EditText(); self.groupPage=""; self.Render(true); }
                    else self.name=self.EditText();
                    return 0;
                case 0x200:
                    self.Hover(self.Hit(l));
                    return 0;
                case 0x2a1: // WM_MOUSEHOVER
                    if (self.HasTooltip(self.hover) && self.Hit(l)==self.hover)
                    {
                        self.tooltip=true;
                        self.Draw();
                    }
                    return 0;
                case 0x2a3: // WM_MOUSELEAVE
                    self.ClearHover(); self.Draw(); return 0;
                case 0x201:
                    self.usingPad=false;
                    self.ClearHover();
                    SetFocus(h);
                    if (self.Hit(l)==-4 && self.CanInteract) { self.ActivateEditor(); return 0; }
                    self.pressed=self.At(self.Hit(l));
                    SetCapture(h);
                    return 0;
                case 0x215: self.pressed=null;return 0;
                case 0x202:
                    var index=self.Hit(l); var key=self.pressed;
                    self.pressed=null;
                    if (GetCapture()==h) ReleaseCapture();
                    if (key!=null && key==self.At(index))
                    {
                        if (index>=0) self.Select(index);
                        _=self.InvokeAsync(key);
                    }
                    return 0;
                case 0x20a: self.Wheel((short)(w>>16)>0?-1:1);return 0;
                case 0x100:
                    if ((w==13 || w==27) && (l&(1<<30))!=0) return 0;
                    var action=(int)w switch {13=>GamepadAction.Accept,27=>GamepadAction.Back,37=>GamepadAction.Left,
                        38=>GamepadAction.Up,39=>GamepadAction.Right,40=>GamepadAction.Down,_=>(GamepadAction?)null};
                    if (action.HasValue) _=self.HandleGamepadAsync(action.Value);
                    return 0;
            }
        }
        catch (Exception ex) { self.core.ReportGamepadDiagnostic("game-tools-window",ex.GetType().Name); }
        return DefWindowProcW(h,msg,w,l);
    }
    internal static bool LeaveEditor(nint h, uint msg, nuint key)
    {
        if (active==null || h!=active.edit || msg!=0x100 || key is not (13 or 27)) return false;
        SetFocus(active.Handle);
        return true;
    }

    private static uint Color(uint rgb) => ((rgb&255)<<16)|(rgb&0xff00)|(rgb>>16);
    private nint Font(int size,bool bold) => CreateFontW(-S(size),0,0,0,bold?600:400,0,0,0,1,0,0,4,0,"Microsoft YaHei UI");
    private void Paint(nint target)
    {
        if (width<=0 || height<=0 || target==0) return;
        var dc=CreateCompatibleDC(target);
        var bitmap=CreateCompatibleBitmap(target,width,height);
        if (dc==0 || bitmap==0)
        {
            if (dc!=0) DeleteDC(dc);
            if (bitmap!=0) DeleteObject(bitmap);
            throw new InvalidOperationException(UiText.Get("无法创建工具台画布"));
        }
        var original=SelectObject(dc,bitmap);
        Dictionary<(int,bool),nint> fonts=[];
        var oldFont=SelectObject(dc,GetStockObject(17));
        SelectObject(dc,GetStockObject(8)); SelectObject(dc,GetStockObject(18)); SetBkMode(dc,1);
        const uint gold=0xe5c17b, ink=0xf2f3f5, dim=0x9baec2, canvas=0x090c12, card=0x171f2e;
        void Box(Slot r,uint color,int radius=0,int inset=0)
        {
            // Quantize the outer bounds once. Both sides use the same physical
            // border width even at fractional DPI or a custom game UI scale.
            int border=inset>0?Math.Max(1,S(inset)):0;
            int x=S(r.X)+border,y=S(r.Y)+border,end=S(r.End)-border,bottom=S(r.Bottom)-border;
            if (end<=x || bottom<=y) return;
            int round=Math.Min(S(radius)-border,Math.Min(end-x,bottom-y)/2);
            if (round>0)
            {
                if (SmoothBox(dc,x,y,end,bottom,round,color)) return;
                if (!reportedShapeFailure) core.ReportGamepadDiagnostic("game-tools-smoothing-unavailable");
                reportedShapeFailure=true;
            }
            SetDCBrushColor(dc,Color(color));
            RoundRect(dc,x,y,end+1,bottom+1,Math.Max(0,round*2),Math.Max(0,round*2));
        }
        void Text(string value,Slot area,int size,uint color,bool center=false,bool bold=false,bool wrap=false)
        {
            if (value.Length==0 || area.W<=0) return;
            var r=new Rect(S(area.X),S(area.Y),S(area.End),S(area.Bottom));
            if (!fonts.TryGetValue((size,bold),out var font)) fonts[(size,bold)]=font=Font(size,bold);
            SelectObject(dc,font); SetTextColor(dc,Color(color));
            DrawTextW(dc,value,-1,ref r,(wrap?0x8810u:0x8824u)|(center?1u:0u));
        }
        static Slot Inset(Slot r,int n) => new(r.X+n,r.Y+n,r.W-2*n,r.H-2*n);
        static Slot Pad(Slot r,int n) => new(r.X+n,r.Y,r.W-2*n,r.H);
        void Chrome(Slot r,string label,int id)
        {
            Box(r,hover==id?0x283344u:card,9);
            Text(label,r,18,hover==id?gold:ink,true);
        }
        void CheckBox(Slot r,bool active)
        {
            Box(r,active?gold:0x677283u,4);
            if (active) Text("✓",r,15,canvas,true,true);
            else Box(r,canvas,4,1);
        }
        void EditBox(Slot r,bool focus)
        {
            Box(r,0x181f2c,6);
            if (!IsWindowVisible(edit))
                Text(Filtering?SearchHint:UiText.Get("手绘路线名称"),Pad(r,10),14,dim);
            Box(new(r.X+2,r.Bottom-2,r.W-4,2),focus?gold:0x596372u);
        }
        void EnemyShortcut(Slot r, ToolEntry e, bool focus, bool hot)
        {
            bool reset = e.Key == "resetEnemy";
            bool holding = reset && enemyFeedback.Phase == EnemyPadPhase.HoldingReset;
            bool done = reset && enemyFeedback.Phase == EnemyPadPhase.ResetDone;
            bool pressed = !reset && enemyFeedback.Phase == EnemyPadPhase.PressingApply;
            string glyph = ButtonsForDevice(reset ? "X" : "Y");
            uint tint = glyph switch { "□" => 0xff97cd, "△" => 0x64e2cd, "X" => 0x83c7ff, _ => 0xffd36d };
            const uint success = 0x67dfbc;
            uint edge = done ? success : holding ? tint : focus || pressed ? ink : hot ? 0x63768cu : 0x304052u;
            uint fill = reset ? done ? 0x14332du : holding || hot ? 0x24334bu : card : pressed || hot ? 0xffdf99u : gold;
            Box(r,edge,9);
            Box(r,fill,9,focus || pressed ? 2 : 1);
            string label = done ? filters.L("已重置","Reset") : e.Label;
            if (r.W < Units(label,14)+44)
                label = reset ? filters.L("重置","Reset") : filters.L("应用","Apply");
            int span = Math.Min(Units(label,14)+6, r.W-40);
            int x = r.X + (r.W-span-29)/2;
            int y = r.Y + (r.H-22)/2 - (holding ? 1 : 0);
            Box(new(x,y,22,22),done ? success : canvas,11);
            int glyphSize = !done && glyph is "□" or "△" ? 18 : 15;
            Text(done ? "✓" : glyph,new(x,y,22,22),glyphSize,done ? canvas : tint,true,true);
            Text(label,new(x+29,y,span,22),14,done ? success : reset ? ink : canvas,true,true);
            if (holding)
            {
                var track = new Slot(r.X+9,r.Bottom-6,r.W-18,3);
                Box(track,0x42536cu,1);
                Box(track with { W=(int)Math.Round(track.W*enemyFeedback.Progress) },tint,1);
            }
        }
        void Button(int i,Slot r)
        {
            var e=entries[i];
            bool focus=selected==i, hot=hover==i && e.Enabled;
            if (e.Key is "resetEnemy" or "applyEnemy") { EnemyShortcut(r,e,focus,hot); return; }
            if (e.Key=="enemy" && enemyFeedback.Phase==EnemyPadPhase.Applied)
            {
                Box(r,focus?ink:0x67dfbcu,9);
                Box(r,0x14332d,9,focus?2:1);
                Text(filters.L("✓ 已应用","✓ Applied"),r,14,0x67dfbc,true,true);
                return;
            }
            bool item=e.Key.StartsWith("item:"), saved=e.Key.StartsWith("switch:");
            bool bright=e.Enabled && e.Active && !item && !saved && e.Key!="autoRotate";
            if (e.Key=="search") { EditBox(r,focus); return; }
            if (e.Key=="clear-search") { Text("×",r,17,hot?gold:dim,true); return; }
            uint fill=!e.Enabled?0x141820u:bright?gold:hot?0x243044u:
                item && e.Active?0x1d222cu:Page is "home" or "route" || item ? 0x111721u:card;
            uint color=!e.Enabled?0x747c89u:bright?canvas:ink;
            Box(r,focus?gold:hot?0x536378u:0x202a3bu,item?12:9);
            Box(r,fill,item?12:9,focus?2:1);
            if (bright && focus)
            {
                Box(r,canvas,9,2);
                Box(r,fill,9,3);
            }
            if (item)
            {
                CheckBox(new(r.X+11,r.Y+r.H/2-10,20,20),e.Active);
                Box(new(r.X+45,r.Y+26,36,36),canvas,8);
                if (e.Icon!=null) Icon(dc,e.Icon,S(r.X+47),S(r.Y+28),32);
                bool multiline=Units(e.Label,14)>r.W-99;
                Text(e.Label,new(r.X+89,r.Y+(multiline?23:0),r.W-99,multiline?44:r.H),14,color,false,true,multiline);
            }
            else if (saved)
            {
                Text(e.Label,new(r.X+14,r.Y+6,r.W-28,25),17,e.Active?gold:color);
                Text(e.Detail,new(r.X+14,r.Y+31,r.W-28,22),13,dim);
            }
            else if (e.Key=="autoRotate")
            {
                CheckBox(new(r.X+7,r.Y+6,20,20),e.Active);
                Text(e.Label,new(r.X+34,r.Y,r.W-37,r.H),14,color);
            }
            else if (e.Key.StartsWith("facet:",StringComparison.Ordinal))
            {
                int left=8;
                if (e.Icon is {Length:>0} path && Icon(dc,path,S(r.X+7),S(r.Y+(r.H-22)/2),22)) left+=27;
                if (e.Active) Text("✓",new(r.End-22,r.Y,20,r.H),14,color,true);
                int span = r.W-left-(e.Active?22:6);
                bool wrap=Units(e.Label,13)>span;
                Text(e.Label,new(r.X+left,r.Y+(wrap?3:0),span,r.H-(wrap?4:0)),13,color,false,false,wrap);
            }
            else if (e.Key is "categories" or "preset" || e.Key.StartsWith("group:"))
            {
                int left=13;
                if (e.Icon is {Length:>0} icon && Icon(dc,icon,S(r.X+10),S(r.Y+(r.H-22)/2),22)) left+=27;
                bool combo=e.Key is "categories" or "preset";
                Text(e.Label,new(r.X+left,r.Y,r.W-left-(combo?32:10),r.H),14,color);
                if (combo) Text(groupPage==e.Key?"⌃":"⌄",new(r.End-32,r.Y,26,r.H),15,color,true);
            }
            else Text(e.Label,Pad(r,6),Filtering?14:Page=="home" && prompt==null?21:18,color,true);
        }
        try
        {
            Box(new(0,0,LogicalWidth+1,LogicalHeight+1),canvas);
            Chrome(back,"‹",-3);
            Chrome(close,"×",-2);
            Text(title,new(72,19,LogicalWidth-146,40),22,ink);

            void Layer(bool pinned)
            {
                if (!pinned) IntersectClipRect(dc,0,S(clipTop),width,S(limit));
                for (int i=0;i<slots.Length;i++)
                {
                    var r=Visible(slots[i]);
                    if (r.W>0 && r.Pinned==pinned && (pinned || r.Bottom>clipTop && r.Y<limit)) Button(i,r);
                }
                foreach (var c in captions)
                {
                    var r=Visible(c.Area);
                    if (r.Pinned!=pinned || !pinned && (r.Bottom<=clipTop || r.Y>=limit)) continue;
                    if (c.Accent) Box(Inset(r,3),0x30291e,13);
                    if (c.Icon is {Length:>0} path && Icon(dc,path,S(r.X),S(r.Y+1),22))
                        r=r with {X=r.X+25,W=r.W-25};
                    bool pending=Filtering && c.Size==13 && !c.Accent && (filters.HasSaveError || filters.IsSyncPending) && c.Text==filters.Message;
                    Text(c.Text,r,c.Size,c.Accent || pending?gold:c.Size<=13?dim:ink,c.Accent,c.Accent,r.H>32 || !pinned && r.H>30);
                }
                if (editor.W>0 && !Filtering && !pinned) EditBox(Visible(editor),false);
                if (!pinned) SelectClipRgn(dc,0);
            }
            Layer(false);
            Layer(true);
            if (maxScroll>0)
            {
                int track=limit-clipTop, thumb=Math.Max(14,track*track/(track+maxScroll));
                Box(new(LogicalWidth-11,clipTop+(track-thumb)*scroll/maxScroll,3,thumb),0x627087,2);
            }
            string hint=notice.Length>0 ? notice : prompt!=null?UiText.Get("左摇杆选择 · A 确认 · B 取消"):
                EditingEnemy?filters.L("方向键移动 · A 选择 · B 取消","Move · A select · B cancel"):
                Filtering && groupPage.Length>0?filters.L("左摇杆选择 · A 确认 · B 收起","Move · A confirm · B close"):
                Filtering && usingPad?FilterHint:
                Filtering && filters.English && !state.GapFillModeEnabled?"Changes save automatically · Move · A confirm · B back":
                Page!="route"?GameToolPages.Hint(Page):state.Computing?UiText.Get("正在计算路线，请稍候…"):
                !string.IsNullOrWhiteSpace(state.Message)?state.Message:UiText.Get("左摇杆选择 · A 确认 · B 返回上一级");
            bool authored=notice.Length==0 && !(Page=="route" && prompt==null && !string.IsNullOrWhiteSpace(state.Message));
            var footer=authored?ButtonsForDevice(hint):hint;
            bool wrapped=Units(footer,14)>LogicalWidth-38;
            Text(footer,new(19,LogicalHeight-44,LogicalWidth-38,40),wrapped?12:14,notice.Length>0?gold:dim,wrap:wrapped);
            if (TooltipText is { Length:>0 } detail)
            {
                var item=Visible(slots[hover]);
                int w=Math.Min(Math.Min(LogicalWidth-38,460), Math.Max(160,detail.Split('\n').Max(line=>Units(line,14))+28));
                int x=Math.Clamp(item.X+26,19,LogicalWidth-w-19);
                int y=item.Bottom+84<=LogicalHeight?item.Bottom+3:Math.Max(4,item.Y-84);
                var box=new Slot(x,y,w,80);
                Box(box,0x586578,8);
                Box(box,0x222c3c,8,1);
                Text(detail,Inset(box,9),14,ink,wrap:true);
            }
            if (IsAnimating && GetClientRect(Handle,out var area))
            {
                int mode=SetStretchBltMode(target,4);
                StretchBlt(target,0,0,area.Right,area.Bottom,dc,0,0,width,height,0xcc0020);
                if (mode!=0) SetStretchBltMode(target,mode);
            }
            else BitBlt(target,0,0,width,height,dc,0,0,0xcc0020);
        }
        finally
        {
            SelectObject(dc,oldFont); SelectObject(dc,original);
            foreach (var font in fonts.Values) DeleteObject(font);
            DeleteObject(bitmap); DeleteDC(dc);
        }
    }

    [DllImport("user32.dll",ExactSpelling=true)] private static extern bool SystemParametersInfoW(uint action,uint param,out int result,uint flags);
    [DllImport("user32.dll")] private static extern nint GetFocus();
    [DllImport("gdi32.dll")] private static extern int SelectClipRgn(nint dc,nint region);
    [DllImport("gdi32.dll")] private static extern int IntersectClipRect(nint dc,int x,int y,int end,int bottom);
    [DllImport("gdi32.dll")] private static extern bool StretchBlt(nint dest,int x,int y,int w,int h,nint source,int sx,int sy,int sw,int sh,uint op);

    [DllImport("gdi32.dll")] private static extern int SetStretchBltMode(nint dc,int mode);
    [DllImport("gdi32.dll")] private static extern int GetClipBox(nint dc,out Rect area);
    [DllImport("gdiplus.dll")] private static extern int GdipSetClipRectI(nint g,int x,int y,int w,int h,int mode);
    [DllImport("gdiplus.dll")] private static extern int GdipSetSmoothingMode(nint g,int mode);
    [DllImport("gdiplus.dll")] private static extern int GdipSetPixelOffsetMode(nint g,int mode);
    [DllImport("gdiplus.dll")] private static extern int GdipCreatePath(int mode,out nint path);
    [DllImport("gdiplus.dll")] private static extern int GdipAddPathArcI(nint path,int x,int y,int w,int h,float start,float sweep);
    [DllImport("gdiplus.dll")] private static extern int GdipClosePathFigure(nint path);
    [DllImport("gdiplus.dll")] private static extern int GdipCreateSolidFill(uint argb,out nint brush);
    [DllImport("gdiplus.dll")] private static extern int GdipFillPath(nint g,nint brush,nint path);
    [DllImport("gdiplus.dll")] private static extern int GdipDeletePath(nint path);
    [DllImport("gdiplus.dll")] private static extern int GdipDeleteBrush(nint brush);
    [DllImport("gdiplus.dll")] private static extern int GdipCreateBitmapFromScan0(int w,int h,int stride,int format,nint data,out nint image);
    [DllImport("gdiplus.dll")] private static extern int GdipGetImageGraphicsContext(nint image,out nint g);
    [DllImport("gdiplus.dll")] private static extern int GdipSetInterpolationMode(nint g,int mode);

    private bool ImagingReady()
    {
        if (imaging!=0) return true;
        Startup input=new() { Version=1 };
        return GdiplusStartup(out imaging,ref input,0)==0;
    }
    private static bool Clip(nint dc,nint g) => GetClipBox(dc,out Rect r)!=0 &&
        GdipSetClipRectI(g,r.X,r.Y,r.Right-r.X,r.Bottom-r.Y,0)==0;

    private bool SmoothBox(nint dc,int x,int y,int end,int bottom,int radius,uint rgb)
    {
        if (!ImagingReady() || GdipCreateFromHDC(dc,out var g)!=0) return false;
        nint path=0,brush=0;
        try
        {
            int d=radius*2;
            return Clip(dc,g) && GdipSetSmoothingMode(g,4)==0 && GdipSetPixelOffsetMode(g,4)==0 &&
                GdipCreatePath(0,out path)==0 && GdipCreateSolidFill(rgb|0xff000000,out brush)==0 &&
                GdipAddPathArcI(path,x,y,d,d,180,90)==0 && GdipAddPathArcI(path,end-d,y,d,d,270,90)==0 &&
                GdipAddPathArcI(path,end-d,bottom-d,d,d,0,90)==0 && GdipAddPathArcI(path,x,bottom-d,d,d,90,90)==0 &&
                GdipClosePathFigure(path)==0 && GdipFillPath(g,brush,path)==0;
        }
        finally
        {
            if (brush!=0) GdipDeleteBrush(brush);
            if (path!=0) GdipDeletePath(path);
            GdipDeleteGraphics(g);
        }
    }
    // Keep only the destination pixels, never the full decoded source or a file lock.
    private static nint Thumbnail(string path,int size)
    {
        if (GdipLoadImageFromFile(path,out var source)!=0) return 0;
        nint image=0,g=0;
        bool ok=false;
        try
        {
            const int pargb32=0xe200b;
            ok=GdipCreateBitmapFromScan0(size,size,0,pargb32,0,out image)==0 &&
                GdipGetImageGraphicsContext(image,out g)==0 && GdipSetInterpolationMode(g,7)==0 &&
                GdipSetPixelOffsetMode(g,4)==0 && GdipDrawImageRectI(g,source,0,0,size,size)==0;
            return ok?image:0;
        }
        finally
        {
            if (g!=0) GdipDeleteGraphics(g);
            if (!ok && image!=0) GdipDisposeImage(image);
            GdipDisposeImage(source);
        }
    }
    private bool Icon(nint dc,string path,int x,int y,int size)
    {
        if (!ImagingReady()) return false;
        if (iconPixels!=S(size)) { ReleaseImages(); iconPixels=S(size); }
        if (!images.TryGetValue(path,out var image))
        {
            if (images.Count>=80 || (images.Count+1L)*iconPixels*iconPixels*4>2*1024*1024) ReleaseImages();
            image=Thumbnail(path,iconPixels);
            if (image==0) core.ReportGamepadDiagnostic("game-tools-icon-unavailable");
            images[path]=image;
        }
        if (image==0 || GdipCreateFromHDC(dc,out var graphics)!=0) return false;
        try { return Clip(dc,graphics) && GdipDrawImageRectI(graphics,image,x,y,iconPixels,iconPixels)==0; }
        finally { GdipDeleteGraphics(graphics); }
    }

    [StructLayout(LayoutKind.Sequential)] private readonly record struct Rect(int X,int Y,int Right,int Bottom);
    [StructLayout(LayoutKind.Sequential)] private struct Point { public int X,Y; }
    [StructLayout(LayoutKind.Sequential)] private struct PaintInfo { public nint DC; public int Erase; public Rect Bounds; public int Restore,Update; public long Reserved1,Reserved2,Reserved3,Reserved4; }
    [StructLayout(LayoutKind.Sequential)] private struct Startup { public uint Version; public nint Callback; public int Thread,Codecs; }
    [StructLayout(LayoutKind.Sequential,CharSet=CharSet.Unicode)] private struct Class
    {
        public uint Style; public nint Proc; public int ClassExtra,WindowExtra; public nint Instance,Icon,Cursor,Brush,Menu;
        public string Name;
    }
    private delegate nint WindowProcedure(nint h,uint msg,nint w,nint l);
    [DllImport("kernel32.dll",ExactSpelling=true,CharSet=CharSet.Unicode)] private static extern nint GetModuleHandleW(string? name);
    [DllImport("user32.dll",ExactSpelling=true,CharSet=CharSet.Unicode,SetLastError=true)] private static extern ushort RegisterClassW(ref Class cls);
    [DllImport("user32.dll",ExactSpelling=true,CharSet=CharSet.Unicode)] private static extern nint CreateWindowExW(uint ex,string cls,string name,uint style,int x,int y,int width,int height,nint parent,nint menu,nint instance,nint param);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern nint DefWindowProcW(nint h,uint msg,nint w,nint l);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern bool DestroyWindow(nint h);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern bool IsWindowVisible(nint h);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern nint LoadCursorW(nint instance,nint cursor);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern nint GetForegroundWindow();
    [DllImport("user32.dll",ExactSpelling=true)] private static extern nint SetFocus(nint h);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern nint SetCapture(nint h);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern nint GetCapture();
    [DllImport("user32.dll",ExactSpelling=true)] private static extern bool ReleaseCapture();
    [DllImport("user32.dll",ExactSpelling=true)] private static extern bool ShowWindow(nint h,int command);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern uint GetDpiForWindow(nint h);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern bool GetClientRect(nint h,out Rect rect);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern bool GetWindowRect(nint h,out Rect rect);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern bool ClientToScreen(nint h,ref Point point);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern bool SetWindowPos(nint h,nint after,int x,int y,int width,int height,uint flags);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern nint BeginPaint(nint h,out PaintInfo ps);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern bool EndPaint(nint h,ref PaintInfo ps);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern bool InvalidateRect(nint h,nint rect,bool erase);
    [DllImport("user32.dll",ExactSpelling=true,CharSet=CharSet.Unicode)] private static extern int DrawTextW(nint dc,string text,int count,ref Rect bounds,uint format);
    [DllImport("user32.dll",ExactSpelling=true)] private static extern nint SendMessageW(nint h,uint msg,nint w,nint l);
    [DllImport("user32.dll",ExactSpelling=true,CharSet=CharSet.Unicode)] private static extern bool SetWindowTextW(nint h,string text);
    [DllImport("user32.dll",ExactSpelling=true,CharSet=CharSet.Unicode)] private static extern int GetWindowTextW(nint h,StringBuilder value,int length);
    [DllImport("dwmapi.dll",ExactSpelling=true)] private static extern int DwmSetWindowAttribute(nint h,int attribute,ref int value,int size);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern nint CreateCompatibleDC(nint dc);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern nint CreateCompatibleBitmap(nint dc,int w,int h);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern bool DeleteDC(nint dc);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern bool DeleteObject(nint obj);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern nint SelectObject(nint dc,nint obj);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern nint GetStockObject(int id);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern nint CreateSolidBrush(uint color);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern uint SetDCBrushColor(nint dc,uint color);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern uint SetTextColor(nint dc,uint color);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern uint SetBkColor(nint dc,uint color);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern int SetBkMode(nint dc,int mode);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern bool RoundRect(nint dc,int x,int y,int right,int bottom,int w,int h);
    [DllImport("gdi32.dll",ExactSpelling=true)] private static extern bool BitBlt(nint dc,int x,int y,int width,int height,nint src,int sx,int sy,uint operation);
    [DllImport("gdi32.dll",ExactSpelling=true,CharSet=CharSet.Unicode)] private static extern nint CreateFontW(int height,int width,int direction,int orientation,int weight,uint italic,uint underline,uint strike,uint charset,uint precision,uint clip,uint quality,uint family,string face);
    [DllImport("gdiplus.dll",ExactSpelling=true)] private static extern int GdiplusStartup(out nint token,ref Startup input,nint output);
    [DllImport("gdiplus.dll",ExactSpelling=true)] private static extern void GdiplusShutdown(nint token);
    [DllImport("gdiplus.dll",ExactSpelling=true,CharSet=CharSet.Unicode)] private static extern int GdipLoadImageFromFile(string path,out nint image);
    [DllImport("gdiplus.dll",ExactSpelling=true)] private static extern int GdipCreateFromHDC(nint dc,out nint graphics);
    [DllImport("gdiplus.dll",ExactSpelling=true)] private static extern int GdipDrawImageRectI(nint graphics,nint image,int x,int y,int width,int height);
    [DllImport("gdiplus.dll",ExactSpelling=true)] private static extern int GdipDeleteGraphics(nint graphics);
    [DllImport("gdiplus.dll",ExactSpelling=true)] private static extern int GdipDisposeImage(nint image);
}
