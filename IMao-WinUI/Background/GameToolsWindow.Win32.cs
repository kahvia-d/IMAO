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
    private double scale = 1;
    private int width, height, gridTop, cellWidth, cellHeight, hover = -1;
    private string? pressed;
    private bool syncing;
    private Rect position;
    private int S(int value) => (int)Math.Round(value*scale);
    private bool HasEditor => !returnFailed && CanvasTool == "pan" && prompt == null && Page is "filter" or "routes";

    private void CreatePanel()
    {
        if (active != null) throw new InvalidOperationException("已有工具台窗口");
        var cls = new Class { Instance = GetModuleHandleW(null), Cursor = LoadCursorW(0,32512),
            Name = WindowClass, Proc = Marshal.GetFunctionPointerForDelegate(procedure) };
        if (RegisterClassW(ref cls)==0 && Marshal.GetLastWin32Error()!=1410) throw new InvalidOperationException("无法登记工具台");
        Handle = CreateWindowExW(0x88,WindowClass,"地图工具台 · IMao",0x82000000,0,0,1,1,0,0,cls.Instance,0);
        if (Handle==0) throw new InvalidOperationException("无法创建工具台");
        active = this;
        int round = 2;
        DwmSetWindowAttribute(Handle,33,ref round,4);
        edit = CreateWindowExW(0,"EDIT","",0x40800080,0,0,1,1,Handle,101,cls.Instance,0);
        if (edit==0) { Close(); throw new InvalidOperationException("无法创建输入框"); }
        SendMessageW(edit,0xc5,80,0);
        backgroundBrush = CreateSolidBrush(Color(0x171f2e));
    }
    public void Close()
    {
        if (IsClosed) return;
        filters.SelectionChanged -= FilterChanged;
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
        if (!GetWindowRect(Handle,out var r)) throw new InvalidOperationException("无法读取工具台位置");
        return new { left=r.X, top=r.Y, right=r.Right, bottom=r.Bottom };
    }
    public bool LayoutForGame()
    {
        if (game==0 || IsClosed || !GetClientRect(game,out var rect)) return false;
        Point p=default;
        if (!ClientToScreen(game,ref p) || rect.Right<100 || rect.Bottom<100) return false;
        var oldScale=scale;
        scale=Math.Min(OverlayUiScale.Effective(GetDpiForWindow(game),rect.Right,rect.Bottom,core.Configuration.ToolsScalePercent),
            Math.Min(rect.Right/480.0,rect.Bottom/340.0));
        columns = Page=="home" ? 2 : Page=="routes" || prompt!=null ? 3 : 4;
        if (CanvasTool!="pan" || returnFailed) columns=1;
        var compact = prompt!=null || Page=="home" || columns==1;
        width=Math.Min(S(compact ? 620 : 980),rect.Right-S(32));
        if (width<S(770) && !compact) columns=2;
        cellWidth=(width-S(32))/columns;
        cellHeight=S(Page=="home"?79:60);
        gridTop=S(HasEditor ? 130 : 88);
        lines=Math.Clamp((entries.Count+columns-1)/columns,1,
            Math.Max(1,Math.Min(8,(rect.Bottom-gridTop-S(112))/cellHeight)));
        height=gridTop+lines*cellHeight+S(56);
        var next=new Rect(p.X+(rect.Right-width)/2,p.Y+rect.Bottom-S(24)-height,width,height);
        bool changed=position!=next || scale!=oldScale;
        if (changed)
        {
            if (!SetWindowPos(Handle,-1,next.X,next.Y,width,height,0x10)) throw new InvalidOperationException("无法放置工具台");
            position=next;
            GeometryChanged?.Invoke();
            Select(selected);
        }
        if (HasEditor)
        {
            if (changed || editFont==0)
            {
                var font=Font(14,false);
                SendMessageW(edit,0x30,font,1);
                if (editFont!=0) DeleteObject(editFont);
                editFont=font;
                SetWindowPos(edit,0,S(125),S(86),width-S(150),S(31),0x14);
            }
            string text=Page=="filter"?query:HandRouteName;
            if (EditText()!=text) { syncing=true; SetWindowTextW(edit,text); syncing=false; }
            SendMessageW(edit,0xcf,Page=="routes" && state.HandEditingRouteId.Length>0?1:0,0);
        }
        if (HasEditor!=IsWindowVisible(edit)) ShowWindow(edit,HasEditor?4:0);
        return changed;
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
        if (x>=width-S(65) && y>=S(10) && y<=S(53)) return -2;
        if (x<S(16) || x>=S(16)+cellWidth*columns || y<gridTop || y>=gridTop+lines*cellHeight || columns==0) return -1;
        var index=((y-gridTop)/cellHeight+first)*columns+(x-S(16))/cellWidth;
        return index<entries.Count?index:-1;
    }
    private string? At(int hit) => hit==-2?"back":hit>=0?entries.ElementAtOrDefault(hit)?.Key:null;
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
                case 0x133:
                    SetTextColor(w,Color(0xf2efe9)); SetBkColor(w,Color(0x171f2e));return self.backgroundBrush;
                case 0x111 when l==self.edit && (w>>16)==0x300 && !self.syncing:
                    if (self.Page=="filter") { self.query=self.EditText(); self.Render(true); }
                    else self.name=self.EditText();
                    return 0;
                case 0x200:
                    var hit=self.Hit(l);
                    if (self.hover!=hit) { self.hover=hit; self.Draw(); }
                    return 0;
                case 0x201:
                    SetFocus(h); self.pressed=self.At(self.Hit(l)); SetCapture(h);return 0;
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
                case 0x20a: self.Select(self.selected+self.columns*((short)(w>>16)>0?-1:1));return 0;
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
    private nint Font(int size,bool bold) => CreateFontW(-S(size),0,0,0,bold?600:400,0,0,0,1,0,0,5,0,"Microsoft YaHei UI");
    private void Paint(nint target)
    {
        if (width<=0 || height<=0 || target==0) return;
        var dc=CreateCompatibleDC(target);
        var bitmap=CreateCompatibleBitmap(target,width,height);
        if (dc==0 || bitmap==0)
        {
            if (dc!=0) DeleteDC(dc);
            if (bitmap!=0) DeleteObject(bitmap);
            throw new InvalidOperationException("无法创建工具台画布");
        }
        var original=SelectObject(dc,bitmap);
        var headline=Font(20,true); var normal=Font(15,true); var small=Font(12,false);
        var oldFont=SelectObject(dc,headline);
        SelectObject(dc,GetStockObject(8)); SelectObject(dc,GetStockObject(18)); SetBkMode(dc,1);
        void Box(int x,int y,int right,int bottom,uint color,int radius=0)
        {
            SetDCBrushColor(dc,Color(color));
            RoundRect(dc,x,y,right,bottom,S(radius)*2,S(radius)*2);
        }
        void Text(string value,int x,int y,int right,int bottom,nint font,uint color,bool center=false)
        {
            if (value.Length==0 || right<=x) return;
            var r=new Rect(x,y,right,bottom);
            SelectObject(dc,font); SetTextColor(dc,Color(color));
            DrawTextW(dc,value,-1,ref r,0x8824u|(center?1u:0u));
        }
        try
        {
            const uint gold=0xe5c17b, ink=0xf2efe9, dim=0x9ba8bb;
            Box(0,0,width,height,0x090c12);
            Box(S(21),S(22),S(25),S(46),gold,2);
            Text(title,S(36),S(12),width-S(180),S(54),headline,ink);
            Text($"{Math.Min(selected+1,entries.Count)} / {entries.Count}",width-S(166),S(12),width-S(66),S(54),small,dim,true);
            Text("×",width-S(63),S(12),width-S(10),S(54),headline,hover==-2?gold:ink,true);
            Text(subtitle,S(22),S(50),width-S(23),S(81),small,dim);
            if (HasEditor) Text(Page=="routes"?"手绘路线名称":"搜索点位",S(22),S(86),S(125),S(118),small,gold);
            for (int at=first*columns;at<Math.Min(entries.Count,(first+lines)*columns);at++)
            {
                var row=entries[at]; int x=S(18)+(at%columns)*cellWidth, y=gridTop+(at/columns-first)*cellHeight;
                int right=x+cellWidth-S(7),bottom=y+cellHeight-S(7);
                Box(x,y,right,bottom,at==selected?0x352d22u:at==hover?0x283344u:row.Active?0x183635u:0x171f2eu,8);
                if (at==selected) Box(x,y+S(11),x+S(3),bottom-S(11),gold,2);
                x+=S(13);
                if (row.Icon is { Length:>0 } icon && Icon(dc,icon,x,(y+bottom-S(33))/2)) x+=S(39);
                var split=(y+bottom)/2;
                Text(row.Label,x,y+S(3),right-S(9),row.Detail.Length>0?split+S(4):bottom-S(3),normal,
                    !row.Enabled?0x718092u:at==selected?gold:row.Active?0x85e0c2u:ink);
                Text(row.Detail,x,split+S(2),right-S(9),bottom-S(3),small,dim);
            }
            string hint=Page=="filter" && state.GapFillModeEnabled ? "查漏补缺点位取自 B 站 UP 主又肝又氪ya，欢迎大家关注催更。" :
                Page=="routes" ? "手绘时点击创建点位，拖拽连线，Ctrl+Z 撤销，Esc 保留草稿。" : "方向键选择    A 确认    B 返回    ·    鼠标滚轮翻阅";
            if (notice.Length>0) hint=notice;
            else if (Page=="filter" && (filters.HasSaveError || filters.IsSyncPending)) hint=filters.Message;
            else if (Page=="route" && state.Message.Length>0) hint=state.Message;
            Text(hint,S(22),height-S(51),width-S(24),height-S(5),small,gold);
            BitBlt(target,0,0,width,height,dc,0,0,0xcc0020);
        }
        finally
        {
            SelectObject(dc,oldFont); SelectObject(dc,original);
            DeleteObject(normal); DeleteObject(small); DeleteObject(headline); DeleteObject(bitmap); DeleteDC(dc);
        }
    }

    private bool Icon(nint dc,string path,int x,int y)
    {
        if (imaging==0)
        {
            Startup input=new() { Version=1 };
            if (GdiplusStartup(out imaging,ref input,0)!=0) return false;
        }
        if (!images.TryGetValue(path,out var image))
        {
            if (images.Count>=80) ReleaseImages();
            if (GdipLoadImageFromFile(path,out image)!=0) { core.ReportGamepadDiagnostic("game-tools-icon-unavailable");image=0; }
            images[path]=image;
        }
        if (image==0 || GdipCreateFromHDC(dc,out var graphics)!=0) return false;
        try { return GdipDrawImageRectI(graphics,image,x,y,S(33),S(33))==0; }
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
