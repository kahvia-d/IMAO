#pragma once
// Standalone offline lab. A card receives an opaque point identity, text and approved local
// image keys. This executable cannot contact the game, the network or a user's record book.
#include "Decode.h"
#include "../../IMao-Core/src/Runtime/OverlayUiScale.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <psapi.h>
#include <shellapi.h>
#include <nlohmann/json.hpp>
#include <fstream>
#include <iomanip>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace guide {
struct Entry {
    int state{};
    std::string point;
    std::wstring title, text;
    std::vector<fs::path> files;
    bool done = false;
};

void Require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

std::wstring Wide(const std::string& text) {
    if (text.empty()) return {};
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), nullptr, 0);
    Require(count > 0, "invalid UTF-8");
    std::wstring result(count, 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), result.data(), count);
    return result;
}

std::vector<Entry> Read(const fs::path& dir) {
    const auto file = dir / "guides.json";
    Require(fs::file_size(file) <= 4*1024*1024, "oversize manifest");
    std::ifstream input(file, std::ios::binary);
    const auto json = nlohmann::json::parse(input);
    std::set<std::pair<int, std::string>> ids;
    std::vector<Entry> cards;
    Require(json.is_array() && !json.empty() && json.size() <= 1000, "invalid manifest");
    for (const auto& item : json) {
        Entry entry;
        entry.state = item.at("StateId").get<int>();
        entry.point = item.at("PointId").get<std::string>();
        Require(entry.state > 0 && !entry.point.empty() && ids.emplace(entry.state, entry.point).second, "invalid identity");
        entry.title = Wide(item.at("Name").get<std::string>());
        entry.text = Wide(item.at("Description").get<std::string>());
        if (entry.text.empty()) entry.text = L"该点位暂未提供文字攻略。";
        const auto& pictures = item.at("Pictures");
        Require(pictures.is_array() && pictures.size() <= 40, "invalid picture list");
        for (const auto& p : pictures) {
            const auto key = p.get<std::string>();
            Require(key.find_first_not_of("0123456789abcdef") == 64, "invalid file key");
            const auto ext = key.substr(64);
            Require(ext == ".jpg" || ext == ".png" || ext == ".gif" || ext == ".webp", "invalid image type");
            entry.files.push_back(dir / key);
        }
        cards.push_back(std::move(entry));
    }
    return cards;
}

constexpr auto ink = RGB(31, 36, 57), muted = RGB(91, 100, 124), teal = RGB(0, 107, 101);
constexpr auto accent = RGB(89, 65, 193), soft = RGB(239, 236, 254), paper = RGB(251, 251, 254);
constexpr auto white = RGB(255,255,255), dark = RGB(20, 23, 34), light = RGB(228, 230, 239);
enum class Action { None, Close, Prev, Next, Back, Forward, Toggle, Expand, Retry, Reset };

// Reserve the same top quarter for the minimap as GuidePlacement.Calculate. On small work
// areas fit the controls before wrapping the remaining text into a scrollable viewport.
inline double CardScale(int width, int height, int dpi, int gameWidth, int gameHeight) {
    return std::min({OverlayUiScale::Effective(OverlayUiScale::Part::Guide, dpi, gameWidth, gameHeight),
                     width / 422., (height-height/4) / 500.});
}

struct Canvas {
    HDC dc;
    HBITMAP surface;
    HGDIOBJ original;
    BITMAPINFO spec{};
    void* bits{};
    int w, h;
    Canvas(int width, int height) : dc(CreateCompatibleDC(nullptr)), w(width), h(height) {
        spec.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
        surface = CreateDIBSection(dc, &spec, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dc || !surface) {
            if (surface) DeleteObject(surface);
            if (dc) DeleteDC(dc);
            throw std::runtime_error("surface allocation failed");
        }
        original = SelectObject(dc, surface);
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, GetStockObject(NULL_PEN));
        SelectObject(dc, GetStockObject(DC_BRUSH));
    }
    ~Canvas() { SelectObject(dc, original); DeleteObject(surface); DeleteDC(dc); }
    Canvas(const Canvas&) = delete;
    void Box(RECT r, COLORREF color, int radius = 0) {
        SetDCBrushColor(dc, color);
        RoundRect(dc, r.left, r.top, r.right+1, r.bottom+1, radius*2, radius*2);
    }
    void Label(RECT r, const std::wstring& value, int px, COLORREF color, bool bold = false, bool center = false) {
        const auto font = Font(px, bold);
        HGDIOBJ old = SelectObject(dc, font);
        SetTextColor(dc, color);
        DrawTextW(dc, value.c_str(), int(value.size()), &r, DT_SINGLELINE | DT_NOPREFIX |
                  DT_VCENTER | DT_END_ELLIPSIS | (center ? DT_CENTER : DT_LEFT));
        SelectObject(dc, old);
        DeleteObject(font);
    }
    static HFONT Font(int px, bool bold) {
        return CreateFontW(-px, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    }
    void Photo(RECT r, const Pixels& p, double zoom, int& panX, int& panY) {
        int width = r.right-r.left, height = r.bottom-r.top;
        const double ratio = std::min(double(width)/p.width, double(height)/p.height)*zoom;
        const int sw = std::max(1, int(std::lround(ratio*p.width)));
        const int sh = std::max(1, int(std::lround(ratio*p.height)));
        int mx = std::max(0, (sw-width)/2), my = std::max(0, (sh-height)/2);
        panX = std::clamp(panX, -mx, mx);
        panY = std::clamp(panY, -my, my);
        BITMAPINFO image{};
        image.bmiHeader = {sizeof(BITMAPINFOHEADER), LONG(p.width), -LONG(p.height), 1, 32, BI_RGB};
        SaveDC(dc);
        IntersectClipRect(dc, r.left, r.top, r.right, r.bottom);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchDIBits(dc, r.left+(width-sw)/2+panX, r.top+(height-sh)/2+panY, sw, sh,
                      0,0,p.width,p.height,p.data.data(),&image,DIB_RGB_COLORS,SRCCOPY);
        RestoreDC(dc, -1);
    }
    void Save(const fs::path& file) {
        GdiFlush();
        std::ofstream out(file, std::ios::binary);
        DWORD offset = sizeof(BITMAPFILEHEADER)+sizeof(BITMAPINFOHEADER);
        BITMAPFILEHEADER header{0x4D42, offset+DWORD(w*h*4), 0, 0, offset};
        out.write(reinterpret_cast<char*>(&header), sizeof(header));
        out.write(reinterpret_cast<char*>(&spec.bmiHeader), sizeof(spec.bmiHeader));
        out.write(static_cast<char*>(bits), w*h*4);
        Require(out.good(), "could not save preview");
    }
};

struct Card {
    std::vector<Entry>& entries;
    bool automated;
    HWND window{};
    std::unique_ptr<Loader> loader;
    std::unique_ptr<Canvas> buffer;
    uint64_t interaction = 0;
    int index = 0, page = 0, scroll = 0, limit = 0, lineHeight = 1, panX = 0, panY = 0;
    double scale = 1, zoom = 1;
    bool expanded = false, loading = false, dragging = false;
    POINT last{};
    Pixels thumb, large;
    RECT saved{};
    std::vector<std::pair<RECT,Action>> buttons;
    Action hover = Action::None;
    std::string error;

    Entry& Item() { return entries[index]; }
    int S(int n) const { return int(std::round(scale*n)); }
    size_t PixelBytes() const { return (thumb.data.capacity()+large.data.capacity())*4; }
    void Draw() { InvalidateRect(window, nullptr, FALSE); UpdateWindow(window); }
    void ResetView() { zoom = 1; panX = panY = 0; }

    void Resize(bool big, const RECT* simulated = nullptr, UINT simulatedDpi = 0) {
        buffer.reset();
        RECT area{};
        if (simulated) area = *simulated;
        else Require(SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0) != 0, "no work area");
        int w = area.right-area.left, h = area.bottom-area.top;
        const auto dpi = simulatedDpi ? simulatedDpi : GetDpiForWindow(window);
        const int ah = automated && !simulated ? 1440 : h;
        const int aw = automated && !simulated ? 2560 : w;
        scale = CardScale(w, h, dpi, aw, ah);
        int width = std::min(S(440), w-2*S(16));
        int height = std::min(S(660), h-h/4-2*S(16));
        int x = area.left+S(16), y = area.top+h/4+S(16);
        if (big) {
            // Match GuidePlacement.PictureFrame. Derive the width from the current page,
            // then reduce both dimensions for images wider than the work area.
            const Pixels& picture = large ? large : thumb;
            const int chrome = S(52)+S(54);
            height = int(std::lround(h*.78));
            width = w/2;
            if (picture) {
                const double aspect = double(picture.width)/picture.height;
                width = int(std::lround((height-chrome)*aspect));
                if (width>w-16) {
                    width = w-16;
                    height = std::min(h,chrome+std::max(120,int(std::lround(width/aspect))));
                }
                width = std::min(w,std::max(420,width));
            }
            x = area.left+(w-width)/2;
            y = area.top+(h-height)/2;
        } else if (saved.right > saved.left) {
            x = saved.left; y = saved.top;
        }
        if (automated) x = y = -16000;
        Require(width > 0 && height > 0 && SetWindowPos(window, nullptr, x,y,width,height,
            SWP_NOACTIVATE | SWP_NOZORDER), "card placement failed");
    }
    void Load() {
        ++interaction;
        loader->Cancel();
        ResetView();
        large = {};
        if (!expanded) thumb = {};
        loading = !Item().files.empty();
        if (loading) loader->Load(Item().files.at(page), expanded ? 4096u : UINT(S(400)),
                                   expanded ? 2880u : UINT(S(225)), expanded);
        Draw();
    }
    void Select(int i) {
        if (i < 0 || i >= int(entries.size())) return;
        if (expanded) { expanded = false; Resize(false); }
        index = i;
        scroll = page = 0;
        hover = Action::None;
        Load();
        ShowWindow(window, SW_SHOWNOACTIVATE);
        Draw();
    }
    void Hide() {
        ++interaction;
        loader->Cancel();
        ShowWindow(window, SW_HIDE);
        if (expanded) { expanded = false; Resize(false); }
        loading = false;
        large = {};
        thumb = {};
        buffer.reset();
        buttons.clear();
    }
    void ChangePage(int delta) {
        const int target = page+delta;
        if (target < 0 || target >= int(Item().files.size())) return;
        page = target;
        thumb = {};
        Load();
    }
    void Act(Action action) {
        switch (action) {
        case Action::Close:
            if (!expanded) { Hide(); PostQuitMessage(0); return; }
            ++interaction;
            loader->Cancel();
            expanded = loading = false;
            large = {};
            ResetView();
            Resize(false);
            if (!thumb) Load();
            break;
        case Action::Toggle: Item().done = !Item().done; break;
        case Action::Prev: Select(index-1); break;
        case Action::Next: Select(index+1); break;
        case Action::Back: ChangePage(-1); break;
        case Action::Forward: ChangePage(1); break;
        case Action::Expand:
            if (!thumb || expanded) return;
            GetWindowRect(window, &saved);
            expanded = true;
            Resize(true);
            Load();
            break;
        case Action::Retry: Load(); break;
        case Action::Reset: ResetView(); break;
        default: return;
        }
        Draw();
    }
    void Scroll(int delta) {
        if (expanded) zoom = std::clamp(zoom*std::pow(1.25, delta/120.), 1., 6.);
        else scroll = std::clamp(scroll-2*lineHeight*delta/120, 0, limit);
        Draw();
    }
    // Consume interpreted actions only. The actual service owns device polling, hold
    // thresholds and game focus. No synthetic input or second controller poller here.
    bool Pad(uint64_t token, std::string_view action) {
        if (token != interaction || !IsWindowVisible(window)) return false;
        if (action=="Back") Act(Action::Close);
        else if (action=="PreviousPage") ChangePage(-1);
        else if (action=="NextPage") ChangePage(1);
        else if (action=="ExpandImage" && !expanded && thumb) Act(Action::Expand);
        else if (action=="Complete" && !expanded && !Item().done) Act(Action::Toggle);
        else if (action=="ZoomIn" && expanded) { zoom=std::min(6.,zoom*1.4); Draw(); }
        else if (action=="ZoomOut" && expanded) { zoom=std::max(1.,zoom/1.4); Draw(); }
        else if (action=="ScrollUp" || action=="ScrollDown") {
            int sign = action=="ScrollUp" ? 1 : -1;
            if (!expanded) Scroll(120*sign);
            else { panY += 90*sign; Draw(); }
        } else if (expanded && (action=="ScrollLeft" || action=="ScrollRight")) {
            panX += action=="ScrollLeft" ? 80 : -80;
            Draw();
        } else return false;
        return true;
    }
    void Key(UINT key) {
        switch (key) {
        case VK_F8: case VK_ESCAPE: Act(Action::Close); break;
        case VK_RETURN: Act(expanded ? Action::Close : Action::Expand); break;
        case VK_PRIOR: case VK_LEFT: ChangePage(-1); break;
        case VK_NEXT: case VK_RIGHT: ChangePage(1); break;
        case 'P': Select(index-1); break;
        case 'N': Select(index+1); break;
        case VK_UP: Scroll(120); break;
        case VK_DOWN: Scroll(-120); break;
        case '0': ResetView(); Draw(); break;
        case 'R': Load(); break;
        case 'Z': if (!expanded && !Item().done) Act(Action::Toggle); break;
        }
    }
    Action Hit(POINT p) const {
        for (auto [r, a] : buttons) if (PtInRect(&r,p)) return a;
        return Action::None;
    }
    void Paragraph(Canvas& c, RECT r) {
        auto font = Canvas::Font(S(15), false);
        int savedState = SaveDC(c.dc);
        SelectObject(c.dc, font);
        SetTextColor(c.dc, ink);
        TEXTMETRICW metrics{};
        Require(GetTextMetricsW(c.dc, &metrics) && metrics.tmHeight > 0, "font measurement failed");
        lineHeight = metrics.tmHeight;
        r.bottom -= (r.bottom-r.top)%lineHeight;
        Require(r.bottom>r.top, "description viewport too short");
        RECT body = r;
        body.right -= S(12);
        const auto& text = Item().text;
        constexpr UINT style = DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL;
        DrawTextW(c.dc, text.c_str(), -1, &body, style | DT_CALCRECT);
        limit = std::max(0, int(body.bottom-r.bottom));
        scroll = std::min(scroll, limit);
        body.right = r.right-S(12);
        OffsetRect(&body, 0, -scroll);
        IntersectClipRect(c.dc, r.left, r.top, r.right, r.bottom);
        DrawTextW(c.dc, text.c_str(), -1, &body, style);
        if (limit) {
            int height = r.bottom-r.top;
            int bar = std::max(S(16), height*height/(height+limit));
            int top = r.top+(height-bar)*scroll/limit;
            c.Box({r.right-S(4), top, r.right, top+bar}, RGB(182,178,208), S(2));
        }
        RestoreDC(c.dc, savedState);
        DeleteObject(font);
    }

    void Paint(HDC target) {
        RECT client;
        GetClientRect(window, &client);
        const int w = client.right, h = client.bottom;
        if (!w || !h) return;
        if (!buffer || buffer->w != w || buffer->h != h) buffer = std::make_unique<Canvas>(w,h);
        Canvas& c = *buffer;
        buttons.clear();
        auto button = [&](RECT r, const std::wstring& title, Action action, bool enabled = true, bool primary = false) {
            if (enabled) buttons.emplace_back(r,action);
            const bool over = enabled && hover == action;
            COLORREF bg = primary ? (Item().done ? teal : accent) : expanded ? RGB(52,57,76) : soft;
            if (over) bg = primary ? RGB(69,54,153) : expanded ? RGB(72,78,105) : RGB(222,215,255);
            c.Box(r, bg, S(8));
            c.Label(r, title, S(14), !enabled ? RGB(162,164,183) : primary || expanded ? white : accent, true, true);
        };
        c.Box(client, expanded ? dark : paper);
        const int a = S(20), b = w-a, center = w/2;
        const auto count = int(Item().files.size());
        const std::wstring number = std::to_wstring(page+1)+L" / "+std::to_wstring(count);
        int imgTop = S(106);
        int imgH = std::min(S(225), std::max(S(90), h-S(360)));
        int y = imgTop;
        if (expanded) {
            c.Label({a,0,b-S(100),S(52)}, Item().title+L"   ·   "+number, S(17), white, true);
            button({b-S(86),S(10),b,S(42)}, L"返回", Action::Close);
            button({a,h-S(44),a+S(86),h-S(10)}, L"上一张", Action::Back, page > 0);
            button({b-S(86),h-S(44),b,h-S(10)}, L"下一张", Action::Forward, page+1<count);
            button({center-S(45),h-S(44),center+S(45),h-S(10)},
                   std::to_wstring(int(zoom*100))+L"%", Action::Reset);
        } else {
            c.Box({a,S(17),a+S(6),S(35)},accent,S(3));
            c.Label({a+S(15),S(11),b-S(50),S(40)},L"IMao    /    点位攻略",S(14),accent,true);
            button({b-S(33),S(10),b,S(43)}, L"×",Action::Close);
            c.Label({a,S(48),b,S(81)},Item().title,S(22),ink,true);
            c.Label({a,S(79),b,S(101)}, L"离线预览   ·   "+std::to_wstring(index+1)+L" / "+
                     std::to_wstring(entries.size()),S(12),muted);
        }
        if (count) {
            RECT box = expanded ? RECT{0,S(52),w,h-S(54)} : RECT{a,imgTop,b,imgTop+imgH};
            c.Box(box, expanded ? dark : light, S(6));
            const Pixels& img = expanded && large ? large : thumb;
            if (img) {
                c.Photo(box,img,zoom,panX,panY);
                if (!expanded) buttons.emplace_back(box,Action::Expand);
            }
            if (!img || (expanded && FAILED(large.error))) {
                c.Label(box, loading ? L"正在加载图片…" : L"图片无法显示，点击重试",
                        S(14), expanded ? white : muted,false,true);
                if (!loading) buttons.emplace_back(box,Action::Retry);
            }
            if (!expanded) {
                y = box.bottom+S(10);
                if (count > 1) {
                    button({a,y,a+S(66),y+S(31)}, L"上一张", Action::Back,page>0);
                    c.Label({a+S(66),y,a+S(123),y+S(31)},number,S(13),muted,false,true);
                    button({a+S(123),y,a+S(189),y+S(31)}, L"下一张", Action::Forward,page+1<count);
                }
                button({b-S(86),y,b,y+S(31)}, L"查看大图",Action::Expand,!!thumb);
                y += S(42);
            }
        }
        if (!expanded) {
            const int footer = h-S(76);
            c.Label({a,y,b,y+S(24)}, L"获取说明", S(13),muted,true);
            Paragraph(c,{a,y+S(30),b,footer-S(12)});
            c.Box({a,footer,b,footer+1},light);
            button({a,footer+S(15),a+S(80),h-S(17)}, L"上一点",Action::Prev,index>0);
            button({a+S(88),footer+S(15),a+S(168),h-S(17)}, L"下一点",Action::Next,index+1<int(entries.size()));
            button({a+S(181),footer+S(15),b,h-S(17)}, Item().done ? L"已完成  ·  撤销" : L"标记完成",Action::Toggle,true,true);
        }
        BitBlt(target,0,0,w,h,c.dc,0,0,SRCCOPY);
    }
    LRESULT Message(UINT m, WPARAM wp, LPARAM lp) {
        POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        switch (m) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint;
            HDC dc = BeginPaint(window, &paint);
            try { Paint(dc); } catch (...) { EndPaint(window,&paint); throw; }
            EndPaint(window,&paint);
            return 0;
        }
        case ImageReady:
            if (auto image = loader->Take(wp)) {
                Require(bool(lp)==expanded, "wrong image context");
                (expanded ? large : thumb) = std::move(*image);
                loading = false;
                if (expanded && large) Resize(true);
                Draw();
            }
            return 0;
        case WM_MOUSEWHEEL: Scroll(GET_WHEEL_DELTA_WPARAM(wp)); return 0;
        case WM_MOUSELEAVE: hover = Action::None; Draw(); return 0;
        case WM_LBUTTONDOWN:
            if (auto hit=Hit(pt); hit != Action::None) Act(hit);
            else if (pt.y < S(48)) SendMessageW(window,WM_NCLBUTTONDOWN,HTCAPTION,0);
            else if (expanded) { SetCapture(window); dragging = true; last = pt; }
            return 0;
        case WM_LBUTTONUP: if (dragging) ReleaseCapture(); return 0;
        case WM_CAPTURECHANGED: dragging = false; return 0;
        case WM_MOUSEMOVE:
            if (dragging) { panX += pt.x-last.x; panY += pt.y-last.y; last = pt; Draw(); }
            else if (hover != Hit(pt)) {
                hover=Hit(pt);
                TRACKMOUSEEVENT leave{sizeof(leave),TME_LEAVE,window,0};
                TrackMouseEvent(&leave);
                Draw();
            }
            SetCursor(LoadCursorW(nullptr,hover==Action::None ? IDC_ARROW : IDC_HAND));
            return 0;
        case WM_KEYDOWN: if (!(lp & (1<<30)) || wp == VK_UP || wp == VK_DOWN) Key(UINT(wp)); return 0;
        case WM_CLOSE: Act(Action::Close); return 0;
        default: return DefWindowProcW(window,m,wp,lp);
        }
    }
    static LRESULT CALLBACK Proc(HWND hwnd, UINT m, WPARAM wp, LPARAM lp) {
        auto card = reinterpret_cast<Card*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if (!card) return DefWindowProcW(hwnd,m,wp,lp);
        try { return card->Message(m,wp,lp); }
        catch (const std::exception& ex) { card->error = ex.what(); PostQuitMessage(1); return 0; }
    }
    Card(std::vector<Entry>& data, bool quiet) : entries(data), automated(quiet) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = Proc;
        wc.lpszClassName = L"IMaoGuideLab";
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr,IDC_ARROW);
        Require(RegisterClassW(&wc) != 0, "cannot register window");
        window = CreateWindowExW(WS_EX_TOOLWINDOW | (quiet ? 0 : WS_EX_TOPMOST), wc.lpszClassName,
            L"IMao  ·  点位攻略  /  离线原型",WS_POPUP,0,0,1,1,nullptr,nullptr,wc.hInstance,nullptr);
        Require(window != nullptr,"cannot create window");
        SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(this));
        loader = std::make_unique<Loader>(window);
        Resize(false);
        DWORD round = 2;
        DwmSetWindowAttribute(window,33,&round,sizeof(round));
    }
    ~Card() {
        loader.reset();
        SetWindowLongPtrW(window,GWLP_USERDATA,0);
        DestroyWindow(window);
    }
};

} // namespace guide
