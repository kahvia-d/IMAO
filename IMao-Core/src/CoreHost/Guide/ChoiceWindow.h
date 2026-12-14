#pragma once
#include "Canvas.h"
#include "../../Runtime/OverlayUiScale.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <deque>

namespace guide {
// The owner consumes commands after DispatchMessage, never from a window
// procedure. A new page invalidates any mouse press or queued confirmation.
class ChoiceWindow {
    std::unique_ptr<Canvas> surface;
    std::deque<std::string> commands;
    double scale=1;
    int hover=-1, pressed=-1, top=0, visible=1;
    int S(int value) const { return int(std::lround(scale*value)); }
    int Hit(LPARAM at) const {
        const int x=GET_X_LPARAM(at), y=GET_Y_LPARAM(at);
        if (y>=S(14) && y<S(53) && x>=S(371) && x<S(414)) return -2;
        if (x<S(17) || x>=S(411) || y<S(115)) return -1;
        const auto row=(y-S(115))/S(60);
        return row<visible && row+top<int(rows.size()) ? row+top : -1;
    }
    void Paint(HDC target) {
        RECT r{};
        GetClientRect(hwnd,&r);
        if (!surface || r.right!=surface->w || r.bottom!=surface->h)
            surface=std::make_unique<Canvas>(r.right,r.bottom);
        auto& c=*surface;
        c.smoothText=true;
        constexpr auto ink=RGB(241,238,232), gold=RGB(229,193,123), gray=RGB(155,168,187);
        c.Box(r,RGB(9,12,18));
        c.Box({S(20),S(23),S(24),S(44)},gold,S(2));
        c.Label({S(35),S(13),S(300),S(53)},title,S(19),ink,true);
        if (!rows.empty()) c.Label({S(296),S(14),S(366),S(53)},std::to_wstring(selected+1)+L" / "+
            std::to_wstring(rows.size()),S(13),gray,false,true);
        if (hover==-2) c.Box({S(374),S(15),S(410),S(51)},RGB(40,51,68),S(9));
        c.Label({S(373),S(13),S(411),S(53)},L"×",S(22),ink,false,true);
        Canvas::DrawLabel(c.dc,{S(20),S(58),S(405),S(109)},notice,S(14),gray,false,DT_WORDBREAK|DT_NOPREFIX|DT_END_ELLIPSIS);
        for (int n=0;n<visible && top+n<int(rows.size());++n) {
            const int at=top+n, y=S(115)+n*S(60);
            auto& row=rows[at];
            const bool active=selected==at;
            c.Box({S(18),y,S(410),y+S(54)},active?RGB(53,45,34):hover==at?RGB(34,45,63):RGB(22,30,44),S(9));
            if (active) c.Box({S(18),y+S(12),S(21),y+S(42)},gold,S(2));
            c.Label({S(34),y+S(3),S(379),y+S(row.meta.empty()?51:29)},row.label,S(15),
                !row.enabled?gray:active?gold:ink,true);
            c.Label({S(34),y+S(27),S(390),y+S(51)},row.meta,S(12),gray);
            if (row.enabled) c.Label({S(375),y,S(406),y+S(54)},L"›",S(21),active?gold:gray,false,true);
        }
        if (int(rows.size())>visible) {
            const int track=visible*S(60)-S(6), length=std::max(S(12),track*visible/int(rows.size()));
            const int y=S(115)+(track-length)*top/(int(rows.size())-visible);
            c.Box({S(416),y,S(419),y+length},gray,S(1));
        }
        const auto foot=r.bottom-S(55);
        c.Box({S(20),foot,S(409),foot+1},RGB(42,51,64));
        if (progress>0) c.Box({S(20),foot-S(2),S(20+int(389*progress)),foot+1},gold);
        c.Label({S(18),foot,S(411),r.bottom},hint,S(13),gold,false,true);
        BitBlt(target,0,0,c.w,c.h,c.dc,0,0,SRCCOPY);
    }
    static LRESULT CALLBACK Procedure(HWND h,UINT msg,WPARAM w,LPARAM l) {
        auto self=reinterpret_cast<ChoiceWindow*>(GetWindowLongPtrW(h,GWLP_USERDATA));
        if (self) try {
            switch (msg) {
            case WM_PRINTCLIENT:self->Paint(reinterpret_cast<HDC>(w));return 0;
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                auto dc=BeginPaint(h,&ps);
                try { self->Paint(dc); } catch (...) { self->failed=true; }
                EndPaint(h,&ps);
                return 0;
            }
            case WM_ERASEBKGND:return 1;
            case WM_CLOSE:self->Input("Back");return 0;
            case WM_MOUSEMOVE:
                if (int at=self->Hit(l); at!=self->hover) { self->hover=at; self->Draw(); }
                return 0;
            case WM_LBUTTONDOWN:
                self->pressed=self->Hit(l);
                if (self->pressed==-1 && GET_Y_LPARAM(l)<self->S(54))
                    return DefWindowProcW(h,WM_NCLBUTTONDOWN,HTCAPTION,GetMessagePos());
                SetCapture(h);
                return 0;
            case WM_CAPTURECHANGED:self->pressed=-1;return 0;
            case WM_LBUTTONUP: {
                auto at=std::exchange(self->pressed,-1);
                if (GetCapture()==h) ReleaseCapture();
                if (at==self->Hit(l)) {
                    if (at==-2) self->Input("Back");
                    if (at>=0) { self->Select(at); self->Input("Accept"); }
                }
                return 0;
            }
            case WM_MOUSEWHEEL:self->Select(self->selected+(GET_WHEEL_DELTA_WPARAM(w)>0?-1:1));return 0;
            case WM_KEYDOWN:
                if (w==VK_UP || w==VK_DOWN) self->Input(w==VK_UP?"Up":"Down");
                if (!(l&(1L<<30)) && (w==VK_RETURN || w==VK_ESCAPE)) self->Input(w==VK_RETURN?"Accept":"Back");
                return 0;
            }
        } catch (...) { self->failed=true; return 0; }
        return DefWindowProcW(h,msg,w,l);
    }
public:
    HWND hwnd{};
    bool failed=false;
    struct Row { std::wstring label,meta; std::string action; bool enabled=true; };
    std::vector<Row> rows;
    std::wstring title, notice, hint;
    int selected=0;
    double progress=0;
    ChoiceWindow() {
        WNDCLASSW wc{};
        wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpszClassName=L"IMao.CoreHost.Choices";
        wc.lpfnWndProc=Procedure;
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        if (!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) throw std::runtime_error("choices class");
        hwnd=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST,wc.lpszClassName,L"地图助手 · IMao",
            WS_POPUP,0,0,1,1,nullptr,nullptr,wc.hInstance,nullptr);
        if (!hwnd) throw std::runtime_error("choices window");
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(this));
        DWORD round=2;
        DwmSetWindowAttribute(hwnd,33,&round,sizeof(round));
    }
    ~ChoiceWindow() {
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
        DestroyWindow(hwnd);
    }
    void Place(RECT bounds) {
        MONITORINFO info{sizeof(info)};
        RECT area{};
        if (!GetMonitorInfoW(MonitorFromRect(&bounds,MONITOR_DEFAULTTONEAREST),&info) ||
            !IntersectRect(&area,&bounds,&info.rcWork)) throw std::runtime_error("choices monitor");
        SetWindowPos(hwnd,nullptr,area.left,area.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        int w=area.right-area.left,h=area.bottom-area.top;
        scale=std::min({OverlayUiScale::Effective(OverlayUiScale::Part::Guide,GetDpiForWindow(hwnd),w,h),w/464.,h/442.});
        if (scale<0.5) throw std::runtime_error("choices bounds");
        visible=std::clamp((h-S(218))/S(60),3,std::clamp(int(rows.size()),3,8));
        const int height=S(177)+visible*S(60);
        if (!SetWindowPos(hwnd,HWND_TOPMOST,area.left+S(16),area.top+(h-height)/2,S(430),height,SWP_NOACTIVATE))
            throw std::runtime_error("choices position");
    }
    void Draw() { InvalidateRect(hwnd,nullptr,FALSE); }
    void Select(int index) {
        selected=std::clamp(index,0,std::max(0,int(rows.size())-1));
        top=std::clamp(top,std::max(0,selected+1-visible),std::min(selected,std::max(0,int(rows.size())-visible)));
        Draw();
    }
    void Reset() { rows.clear(); commands.clear(); pressed=hover=-1; progress=0; top=selected=0; Draw(); }
    void Input(const std::string& action) {
        if (action=="Up" || action=="Left") Select(selected-1);
        else if (action=="Down" || action=="Right") Select(selected+1);
        else if (commands.empty()) {
            if (action!="Accept") commands.push_back(action);
            else if (selected<int(rows.size()) && rows[selected].enabled) commands.push_back(rows[selected].action);
        }
    }
    std::string Take() {
        if (commands.empty()) return {};
        auto action=std::move(commands.front());
        commands.pop_front();
        return action;
    }
};
}
