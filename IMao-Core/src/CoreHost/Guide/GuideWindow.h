#pragma once
#include "Content.h"
#include "../../Runtime/OverlayUiScale.h"
#include "../../Runtime/RuntimeHotkeys.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>

namespace guide {
enum class Action { None, Dismiss, Complete, Skip, Back, Forward, Enlarge, Source, Link, Refresh, Retry, Reset, Original, Translate };

// Win32 window lives on the tray thread. It owns no account, position, or route state.
// An input callback can request closing, but destruction happens after message dispatch.
class Window {
    static constexpr auto paper=RGB(9,12,18), ink=RGB(242,239,233), muted=RGB(112,122,139),
        accent=RGB(229,193,123), button=RGB(23,31,46), hoverColor=RGB(40,51,68);
    static constexpr UINT_PTR holdTimer=16;
    std::vector<std::pair<RECT,Action>> buttons;
    Action hover=Action::None, pressed=Action::None;
    int scroll=0, limit=0, panX=0, panY=0, line=1;
    double scale=1., zoom=1.;
    bool dragging=false, barDrag=false;
    POINT last{};
    RECT saved{}, viewport{}, bar{}, anchor{};
    std::unique_ptr<Canvas> buffer;
    std::unique_ptr<Loader> loader;
    Pixels thumb, large;
    fs::path current;
    bool preview=false;
    bool photoFailed=false;
    bool showOriginal=false;
    std::wstring photoStatus;
    ULONGLONG holdStart=0;
    int S(int x) const { return int(std::lround(scale*x)); }
    void ResetZoom() { zoom=1; panX=panY=0; }

    void Position(bool big) {
        RECT area{};
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(MonitorFromRect(&anchor,MONITOR_DEFAULTTONEAREST),&info)) throw std::runtime_error("monitor");
        area=info.rcWork;
        RECT base{};
        if (!IntersectRect(&base,&area,&anchor)) base=area;
        if (!saved.right && !big) {
            SetWindowPos(hwnd,nullptr,base.left,base.top,0,0,SWP_NOACTIVATE|SWP_NOSIZE|SWP_NOZORDER);
            const double automatic=OverlayUiScale::Effective(OverlayUiScale::Part::Guide,
                GetDpiForWindow(hwnd),anchor.right-anchor.left,anchor.bottom-anchor.top);
            scale=std::min({automatic,(base.right-base.left)/366.,(base.bottom-base.top)*.75/420.});
            if (scale<.5) throw std::runtime_error("guide area too small");
        }
        int x=base.left+S(16), y=base.top+(base.bottom-base.top)/4+S(16);
        int w=std::min(S(440),int(base.right-x)-S(16)), h=std::min(S(660),int(base.bottom-y)-S(16));
        if (big) {
            const Pixels& image=large ? large : thumb;
            const int chrome=S(126);
            h=int(std::lround((area.bottom-area.top)*.78));
            const double aspect=image?double(image.width)/image.height:1.6;
            w=int(std::lround((h-chrome)*aspect))+S(32);
            if (w>area.right-area.left-16) {
                w=area.right-area.left-16;
                h=std::min(h,chrome+std::max(120,int(std::lround((w-S(32))/aspect))));
            }
            w=std::min(int(area.right-area.left),std::max(w,S(320)));
            x=std::clamp(int(base.left+base.right-w)/2,int(area.left),int(area.right-w));
            y=std::clamp(int(base.top+base.bottom-h)/2,int(area.top),int(area.bottom-h));
        } else if (saved.right>saved.left) {
            x=saved.left; y=saved.top;
        }
        if (w<=0 || h<=0 || !SetWindowPos(hwnd,HWND_TOPMOST,x,y,w,h,SWP_NOACTIVATE))
            throw std::runtime_error("guide placement");
    }
    static int Measure(HDC dc, const std::wstring& value, int width, int px, RECT* draw=nullptr) {
        auto font=Canvas::Font(px*2,false);
        auto old=SelectObject(dc,font);
        RECT bounds{0,0,width*2,0};
        constexpr UINT flags=DT_WORDBREAK|DT_NOPREFIX|DT_EDITCONTROL;
        DrawTextW(dc,value.c_str(),-1,&bounds,flags|DT_CALCRECT);
        SelectObject(dc,old);
        DeleteObject(font);
        if (draw) Canvas::DrawLabel(dc,*draw,value,px,ink,false,flags);
        return (bounds.bottom+1)/2;
    }
    void Paint(HDC dc) {
        RECT frame{};
        GetClientRect(hwnd,&frame);
        int w=frame.right,h=frame.bottom;
        if (!w || !h) return;
        if (!buffer || buffer->w!=w || buffer->h!=h) buffer=std::make_unique<Canvas>(w,h);
        auto& c=*buffer;
        c.smoothText=true;
        c.Box(frame,paper);
        buttons.clear();
        const int a=S(expanded?16:20), b=w-a, center=w/2;
        auto control=[&](RECT r, const std::wstring& label, Action op, bool enable=true, bool link=false) {
            if (enable) {
                RECT hit=r;
                if (op==Action::Enlarge || op==Action::Back || op==Action::Forward ||
                    op==Action::Link || op==Action::Retry || op==Action::Translate) IntersectRect(&hit,&r,&viewport);
                if (!IsRectEmpty(&hit)) buttons.emplace_back(hit,op);
            }
            const bool main=op==Action::Complete && !completed;
            const bool nav=op==Action::Back || op==Action::Forward;
            const auto fill=main?(pressed==op?RGB(210,171,99):hover==op?RGB(241,208,147):accent):
                !enable?RGB(20,26,36):hover==op?hoverColor:nav?RGB(31,40,55):button;
            if (!link) c.Box(r,fill,S(main?9:7));
            const auto fg=!enable?RGB(92,102,118):main?RGB(29,25,20):link?
                (hover==op?RGB(251,219,161):accent):ink;
            if (nav) {
                const int x=(r.left+r.right)/2, y=(r.top+r.bottom)/2;
                const int dx=(op==Action::Back?-1:1)*S(2);
                POINT path[3]={{x-dx,y-S(5)},{x+dx,y},{x-dx,y+S(5)}};
                auto pen=CreatePen(PS_SOLID,std::max(1,S(2)),fg);
                auto old=SelectObject(c.dc,pen);
                Polyline(c.dc,path,3);
                SelectObject(c.dc,old);
                DeleteObject(pen);
            } else {
                const bool compact=op==Action::Source || op==Action::Refresh || op==Action::Enlarge;
                c.Label(r,label,S(compact?13:main?15:14),fg,main,op!=Action::Source);
            }
        };
        auto photo=[&](RECT box) {
            const auto& image=DisplayedPhoto();
            if (image) c.Photo(box,image,zoom,panX,panY);
            if (!photoStatus.empty()) {
                if (!image) c.Label(box,photoStatus,S(14),ink,false,true);
                if (photoFailed || FAILED(thumb.error) || FAILED(large.error))
                    control({center-S(48),box.bottom-S(36),center+S(48),box.bottom},Choose(L"重新加载",L"Retry"),Action::Retry);
            }
        };
        const int count=int(detail.pictures.size());
        const auto num=std::to_wstring(page+1), total=std::to_wstring(count);
        if (expanded) {
            viewport={a,a+S(42),b,h-a-S(52)};
            c.Label({a,a,b-S(40),a+S(32)},Choose(L"攻略图片 · ",L"Guide image · ")+num+L"/"+total,S(17),ink);
            photo(viewport);
            c.Label({a,h-a-S(42),b,h-a-S(21)},pad?padLabels.Format(Choose(L"LT 缩小 · RT 放大 · 右摇杆/方向键平移 · B 返回攻略",L"LT / RT zoom · Right stick or D-pad to pan · B to return")):
                Choose(L"滚轮缩放 · 拖动平移 · Enter / Esc 关闭大图",L"Scroll to zoom · Drag to pan · Enter or Esc to close"),S(12),muted);
            c.Label({a,h-a-S(20),b-S(76),h-a},photoStatus,S(12),muted);
            control({b-S(68),h-a-S(32),b,h-a},std::to_wstring(int(zoom*100))+L"%",Action::Reset);
        } else {
            // Same 20 DIP padding, 12 DIP row spacing and order as MarkerGuideWindow.
            const auto& title=detail.name.empty()?std::wstring(Choose(L"收集物攻略",L"Marker guide")):DisplayedName();
            int nameHeight=std::clamp(Measure(c.dc,title,b-a-S(40),S(23)),S(32),S(64));
            RECT titleRect{a,a+S(2),b-S(40),a+nameHeight+S(2)};
            Measure(c.dc,title,titleRect.right-a,S(23),&titleRect);
            c.Label({a,a+nameHeight+S(5),b,a+nameHeight+S(23)},detail.metadata,S(12),muted);
            int y=h-a-S(32);
            const int statusWidth=b-a-S(164);
            const int statusHeight=Measure(c.dc,detail.status,statusWidth,S(12));
            const int row=std::max(S(32),statusHeight);
            y-=row-S(32);
            if (!free) {
                const int mid=y+row/2;
                control({a,mid-S(16),a+S(96),mid+S(16)},Choose(L"在库街区查看",L"KuroBBS"),Action::Source,!detail.source.empty(),true);
                control({b-S(52),mid-S(16),b,mid+S(16)},Choose(L"刷新",L"Reload"),Action::Refresh,!loading);
            }
            RECT statusBox{free?a:b-S(60)-statusWidth,y+(row-statusHeight)/2,free?b:b-S(60),y+row};
            Canvas::DrawLabel(c.dc,statusBox,detail.status,S(12),RGB(145,157,176),false,
                DT_NOPREFIX|DT_WORDBREAK|(free?DT_LEFT:DT_RIGHT));
            y-=S(50);
            if (skip) {
                control({a,y,b,y+S(32)},Choose(L"跳过",L"Skip"),Action::Skip);
                if (holdStart) c.Box({a,y-S(5),a+int((b-a)*std::min(1.,(GetTickCount64()-holdStart)/600.)),y},accent);
                y-=S(40);
            }
            control({a,y,b,y+S(42)},completed?Choose(L"已完成 · 撤销标记",L"Done · Undo"):Choose(L"标记完成",L"Mark as done"),Action::Complete);
            if (pad) {
                y-=S(49);
                c.Label({a,y,b,y+S(20)},padLabels.Format(assistant?Choose(L"B 返回点位列表 · X 放大图片 · LB/RB 翻图",L"B list · X enlarge · LB / RB images"):Choose(L"LS 切换聚焦 · B 回到游戏 · X 放大图片 · LB/RB 翻图",L"LS focus · B game · X enlarge · LB / RB images")),S(12),muted);
                std::wstring actions=assistant?Choose(L"长按 A 完成／取消完成 · Y 路线",L"Hold A to mark or undo · Y route"):Choose(L"LB+X 收起 · 长按 A 完成／取消 · Y 路线",L"LB+X close · Hold A mark / undo · Y route");
                if (skip) actions+=Choose(L" · 长按 Y 跳过",L" · Hold Y skip");
                c.Label({a,y+S(20),b,y+S(40)},padLabels.Format(actions),S(12),muted);
                if (padProgress>0) c.Box({a,y-S(4),a+int((b-a)*padProgress),y},accent);
            }
            viewport={a,a+nameHeight+S(35),b,y-S(12)};
            const auto& text=DisplayedText();
            int body=Measure(c.dc,text,b-a,S(15));
            line=S(20);
            const int translationHeight=detail.translatedText.empty()?0:S(36);
            const auto extent=translationHeight+body+(count?S(304):0)+(detail.link.empty()?0:S(48));
            const int view=viewport.bottom-viewport.top;
            if (view<line) throw std::runtime_error("guide viewport");
            limit=std::max(0,extent-view);
            scroll=std::clamp(scroll,0,limit);
            int savedDc=SaveDC(c.dc);
            IntersectClipRect(c.dc,a,viewport.top,b,viewport.bottom);
            y=viewport.top-scroll;
            if (translationHeight) {
                control({a,y,b,y+S(30)},showOriginal?L"Show English":L"Show Chinese original",
                    Action::Translate,true,true);
                y+=translationHeight;
            }
            RECT paragraph{a,y,b,y+body};
            Measure(c.dc,text,b-a,S(15),&paragraph);
            y+=body+S(16);
            if (count) {
                // One rounded gallery. Keep controls outside the photo so annotations at
                // the bottom of an image stay readable, including on narrow displays.
                RECT box{a,y,b,y+S(240)};
                RECT gallery{a,y,b,y+S(288)};
                c.Box(gallery,RGB(18,24,34));
                photo(box);
                c.Corners(gallery,S(10),paper,true);
                if (thumb) {
                    RECT hit{};
                    if (IntersectRect(&hit,&box,&viewport)) buttons.emplace_back(hit,Action::Enlarge);
                }
                const int mid=box.bottom+S(24);
                control({center-S(70),mid-S(18),center-S(30),mid+S(18)},L"",Action::Back,page>0);
                c.Label({center-S(30),mid-S(18),center+S(30),mid+S(18)},num+L" / "+total,S(14),ink,false,true);
                control({center+S(30),mid-S(18),center+S(70),mid+S(18)},L"",Action::Forward,page+1<count);
                const auto keys=RuntimeHotkeys::Snapshot();
                c.Label({a+S(12),mid-S(18),center-S(76),mid+S(18)},pad?padLabels.Format(L"LB / RB"):
                    Wide(RuntimeHotkeys::Label(keys.guidePreviousImageKey)+" / "+RuntimeHotkeys::Label(keys.guideNextImageKey)),
                    S(11),RGB(151,163,182));
                control({b-S(76),mid-S(18),b-S(4),mid+S(18)},Choose(L"放大图片",L"Enlarge"),Action::Enlarge,!!thumb,true);
                y=gallery.bottom+S(16);
            }
            if (!detail.link.empty()) control({a,y,a+S(114),y+S(32)},Choose(L"打开攻略链接",L"Open guide"),Action::Link,true,true);
            RestoreDC(c.dc,savedDc);
            bar={};
            if (limit) {
                const int length=std::max(S(12),view*view/extent);
                const int top=viewport.top+(view-length)*scroll/limit;
                bar={b+S(3),top,b+S(6),top+length};
                c.Box(bar,RGB(93,100,112),S(2));
            }
        }
        RECT cross{b-S(32),a,b,a+S(32)};
        control(cross,L"",Action::Dismiss);
        auto pen=CreatePen(PS_SOLID,std::max(1,int(std::lround(scale*1.5))),ink);
        auto old=SelectObject(c.dc,pen);
        for (int dir:{-1,1}) {
            MoveToEx(c.dc,b-S(23),a+S(16+7*dir),nullptr);
            LineTo(c.dc,b-S(9),a+S(16-7*dir));
        }
        SelectObject(c.dc,old); DeleteObject(pen);
        BitBlt(dc,0,0,w,h,c.dc,0,0,SRCCOPY);
    }

    Action Hit(POINT p) const {
        for (auto [r, op] : buttons) if (PtInRect(&r,p)) return op;
        return Action::None;
    }
    LRESULT Message(UINT m, WPARAM wp, LPARAM lp) {
        POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        switch (m) {
        case WM_ERASEBKGND: return 1;
        case WM_PRINTCLIENT: Paint(reinterpret_cast<HDC>(wp)); return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint;
            HDC dc=BeginPaint(hwnd,&paint);
            try { Paint(dc); } catch (...) { EndPaint(hwnd,&paint); throw; }
            EndPaint(hwnd,&paint);
            return 0;
        }
        case ImageReady:
            if (!loader) return 0;
            if (auto pixels=loader->Take(wp)) {
                if (!preview && bool(lp)!=expanded) return 0;
                auto& target=lp ? large : thumb;
                target=std::move(*pixels);
                photoFailed=!target && !preview;
                if (preview && (!target || expanded)) {
                    if (!target) Note("preview-decode-failed");
                    action(Action::Original);
                } else if (target) {
                    photoStatus.clear();
                } else { Note("photo-decode-failed"); photoStatus=Choose(L"图片无法显示，可在库街区查看",L"View this image on KuroBBS."); }
                Draw();
            }
            return 0;
        case WM_LBUTTONDOWN:
            pressed=Hit(pt);
            if (pressed!=Action::None) SetCapture(hwnd);
            else if (pt.y<viewport.top) SendMessageW(hwnd,WM_NCLBUTTONDOWN,HTCAPTION,0);
            else if (expanded || !IsRectEmpty(&bar) && pt.x>=bar.left-S(3) && pt.x<=bar.right+S(3)) {
                SetCapture(hwnd); dragging=true; barDrag=!expanded; last=pt;
            }
            return 0;
        case WM_LBUTTONUP: {
            const auto op=pressed;
            if (GetCapture()==hwnd) ReleaseCapture();
            if (op!=Action::None && op==Hit(pt)) action(op);
            return 0;
        }
        case WM_CAPTURECHANGED: dragging=false; pressed=Action::None; return 0;
        case WM_MOUSELEAVE: hover=Action::None; Draw(); return 0;
        case WM_MOUSEMOVE:
            if (dragging) {
                if (barDrag) scroll+=int((pt.y-last.y)*double(limit)/std::max<LONG>(1,viewport.bottom-viewport.top-bar.bottom+bar.top));
                else { panX+=pt.x-last.x; panY+=pt.y-last.y; }
                last=pt; Draw();
            } else if (hover!=Hit(pt)) {
                hover=Hit(pt);
                TRACKMOUSEEVENT event{sizeof(event),TME_LEAVE,hwnd,0};
                TrackMouseEvent(&event);
                Draw();
            }
            SetCursor(LoadCursorW(nullptr,hover==Action::None?IDC_ARROW:IDC_HAND));
            return 0;
        case WM_MOUSEWHEEL:
            if (expanded) Zoom(std::pow(1.25,GET_WHEEL_DELTA_WPARAM(wp)/120.));
            else Scroll(0,-3*line*GET_WHEEL_DELTA_WPARAM(wp)/120);
            return 0;
        case WM_KEYDOWN:
            if (wp==VK_UP || wp==VK_DOWN) Scroll(0,wp==VK_UP?-line:line);
            // Registered guide keys are owned by the core hook. Enter/Escape may also
            // arrive directly when hooks are not active, but never dispatch repeats.
            if (!(lp&(1LL<<30))) {
                if (wp==VK_RETURN) action(expanded?Action::Dismiss:Action::Enlarge);
                if (wp==VK_ESCAPE && expanded) action(Action::Dismiss);
            }
            return 0;
        case WM_CLOSE: action(Action::Dismiss); return 0;
        case WM_TIMER:
            if (wp==holdTimer && holdStart) {
                if (GetTickCount64()-holdStart>=600) { Hold(false); action(Action::Skip); }
                else Draw();
            }
            return 0;
        default: return DefWindowProcW(hwnd,m,wp,lp);
        }
    }
    static LRESULT CALLBACK Procedure(HWND wnd,UINT msg,WPARAM w,LPARAM l) {
        auto self=reinterpret_cast<Window*>(GetWindowLongPtrW(wnd,GWLP_USERDATA));
        if (!self) return DefWindowProcW(wnd,msg,w,l);
        try { return self->Message(msg,w,l); }
        catch (...) { self->failed=true; Note("native-window-failed"); return 0; }
    }
public:
    HWND hwnd{};
    Detail detail;
    std::function<void(Action)> action;
    PadButtons padLabels;
    bool failed=false, expanded=false, skip=false, completed=false, free=false, pad=false, assistant=false, loading=false;
    int page=0;
    double padProgress=0;
    Window() {
        WNDCLASSW wc{};
        wc.lpszClassName=L"IMao.CoreHost.MarkerGuide";
        wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpfnWndProc=Procedure;
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        if (!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) throw std::runtime_error("guide class");
        hwnd=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST,wc.lpszClassName,Choose(L"收集物攻略 · IMao",L"Marker guide · IMao"),
            WS_POPUP,0,0,1,1,nullptr,nullptr,wc.hInstance,nullptr);
        if (!hwnd) throw std::runtime_error("guide window");
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(this));
        DWORD round=2;
        DwmSetWindowAttribute(hwnd,33,&round,sizeof(round));
    }
    ~Window() {
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
        loader.reset();
        DestroyWindow(hwnd);
    }
    void Draw() { InvalidateRect(hwnd,nullptr,FALSE); }
    void Zoom(double factor) { zoom=std::clamp(zoom*factor,1.,6.); Draw(); }
    void ScrollPad(int x,int y) { Scroll(S(x),S(y)); }
    void Scroll(int x,int y) {
        if (expanded) { panX-=x; panY-=y; }
        else scroll=std::clamp(scroll+y,0,limit);
        Draw();
    }
    void Hold(bool down) {
        if (down && skip && !expanded && !holdStart) {
            holdStart=GetTickCount64();
            if (!SetTimer(hwnd,holdTimer,30,nullptr)) throw std::runtime_error("guide timer");
        } else if (!down && holdStart) { KillTimer(hwnd,holdTimer); holdStart=0; Draw(); }
    }
    bool HasPreview() const { return bool(thumb); }
    // A successful load never flashes the thumbnail in the enlarged frame.
    const Pixels& DisplayedPhoto() const { return expanded && !photoFailed ? large : thumb; }
    const std::wstring& DisplayedName() const {
        return showOriginal || detail.translatedName.empty()?detail.name:detail.translatedName;
    }
    const std::wstring& DisplayedText() const {
        return showOriginal || detail.translatedText.empty()?detail.description:detail.translatedText;
    }
    void ToggleTranslation() {
        if (detail.translatedText.empty() || expanded) return;
        showOriginal=!showOriginal;
        scroll=0;
        Draw();
    }
    void ClearPhoto() {
        if (loader) loader->Cancel();
        current.clear(); preview=false; photoFailed=false; large={}; thumb={}; ResetZoom();
        photoStatus=detail.pictures.empty()?L"":Choose(L"正在加载图片…",L"Loading image…");
        Draw();
    }
    void ShowPhoto(fs::path file, bool isPreview=false) {
        photoFailed=file.empty();
        if (file.empty()) { photoStatus=Choose(L"图片暂时无法加载，可刷新或在库街区查看",L"Image unavailable. Reload or open KuroBBS."); Draw(); return; }
        current=std::move(file);
        preview=isPreview;
        if (!loader) loader=std::make_unique<Loader>(hwnd);
        const bool full=expanded && !preview;
        loader->Load(current,full?4096:UINT(S(400)),full?2880:UINT(S(240)),full);
        Draw();
    }
    bool Expand(bool open) {
        if (open==expanded || (open && !thumb)) return false;
        Hold(false);
        if (open) GetWindowRect(hwnd,&saved);
        expanded=open;
        photoFailed=false;
        ResetZoom();
        large={};
        Position(open);
        if (loader) loader->Cancel();
        if (open) photoStatus=Choose(L"正在加载图片…",L"Loading image…");
        if (open && preview) {
            action(Action::Original);
        } else if (open || !thumb) {
            if (!current.empty()) ShowPhoto(current,preview);
        } else photoStatus.clear();
        SetWindowTextW(hwnd,open?Choose(L"攻略图片 · IMao",L"Guide image · IMao"):Choose(L"收集物攻略 · IMao",L"Marker guide · IMao"));
        Draw();
        return true;
    }
    void Show(RECT game) {
        anchor=game;
        Position(false);
        ShowWindow(hwnd,SW_SHOWNOACTIVATE);
        Draw();
    }
};
} // namespace guide
