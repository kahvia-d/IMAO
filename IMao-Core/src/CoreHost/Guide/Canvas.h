#pragma once
#include "Decode.h"
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace guide {
inline std::wstring Wide(const std::string& text) {
    if (text.empty()) return {};
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), nullptr, 0);
    if (!count) throw std::runtime_error("invalid UTF-8");
    std::wstring result(count, 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), result.data(), count);
    return result;
}
// Only format authored controller prompts. A route name or a status from
// the core may also contain a letter like A or X and must remain verbatim.
struct PadButtons {
    bool playStation=false;
    std::wstring Format(std::wstring_view text) const {
        if (!playStation) return std::wstring(text);
        static constexpr std::pair<std::wstring_view,std::wstring_view> names[]={
            {L"A",L"×"},{L"B",L"○"},{L"X",L"□"},{L"Y",L"△"},
            {L"LB",L"L1"},{L"RB",L"R1"},{L"LT",L"L2"},{L"RT",L"R2"},{L"LS",L"L3"},{L"RS",L"R3"},
            {L"Start",L"Options"},{L"Back",L"Share / Create"}
        };
        std::wstring result;
        constexpr auto word=L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_";
        for (size_t i=0;i<text.size();) {
            const auto at=text.find_first_of(word,i);
            result.append(text.substr(i,at-i));
            if (at==text.npos) break;
            i=text.find_first_not_of(word,at);
            auto token=text.substr(at,i-at);
            for (const auto& [key,glyph]:names)
                if (key==token) { token=glyph; break; }
            result.append(token);
        }
        return result;
    }
};
struct Canvas {
    HDC dc;
    HBITMAP surface;
    HGDIOBJ original;
    BITMAPINFO spec{};
    void* bits{};
    int w, h;
    bool smoothText=false;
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
    // Only the four corners need fractional coverage. The DIB is top-down
    // BGRX. Flush GDI before touching its pixels; respect the scrolling clip.
    void Corners(RECT r, int radius, COLORREF color, bool outside=false) {
        RECT clip{}, bounds{0,0,w,h};
        if (!GetClipBox(dc,&clip) || !IntersectRect(&clip,&bounds,&clip) || !IntersectRect(&clip,&r,&clip)) return;
        GdiFlush();
        auto tint=[&](int x,int y,int n) {
            if (!n || x<clip.left || y<clip.top || x>=clip.right || y>=clip.bottom) return;
            auto* p=static_cast<BYTE*>(bits)+4*(y*w+x);
            auto mix=[&](int old,int next){ return BYTE((old*(64-n)+next*n+32)/64); };
            p[0]=mix(p[0],GetBValue(color));
            p[1]=mix(p[1],GetGValue(color));
            p[2]=mix(p[2],GetRValue(color));
        };
        const int rr=radius*radius*256;
        for (int j=0;j<radius;++j) for (int i=0;i<radius;++i) {
            int n=0;
            for (int y=j*16+1;y<j*16+16;y+=2)
                for (int x=i*16+1;x<i*16+16;x+=2) n+=x*x+y*y<=rr;
            if (outside) n=64-n;
            const int l=r.left+radius-1-i, t=r.top+radius-1-j;
            const int right=r.right-radius+i, bottom=r.bottom-radius+j;
            tint(l,t,n); tint(right,t,n);
            tint(l,bottom,n); tint(right,bottom,n);
        }
    }
    void Box(RECT r, COLORREF color, int radius = 0) {
        radius=std::min<int>({radius,int(r.right-r.left)/2,int(r.bottom-r.top)/2});
        if (radius<0) return;
        SetDCBrushColor(dc,color);
        const auto brush=static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        auto fill=[&](RECT area){ FillRect(dc,&area,brush); };
        fill({r.left,r.top+radius,r.right,r.bottom-radius});
        if (!radius) return;
        fill({r.left+radius,r.top,r.right-radius,r.top+radius});
        fill({r.left+radius,r.bottom-radius,r.right-radius,r.bottom});
        Corners(r,radius,color);
    }
    void Label(RECT r, const std::wstring& value, int px, COLORREF color, bool bold = false, bool center = false) {
        if (value.empty()) return;
        const UINT flags=DT_SINGLELINE | DT_NOPREFIX | DT_VCENTER | DT_END_ELLIPSIS | (center ? DT_CENTER : DT_LEFT);
        if (smoothText) { DrawLabel(dc,r,value,px,color,bold,flags); return; }
        const auto font = Font(px, bold);
        HGDIOBJ old = SelectObject(dc, font);
        SetTextColor(dc, color);
        DrawTextW(dc, value.c_str(), int(value.size()), &r, flags);
        SelectObject(dc, old);
        DeleteObject(font);
    }
    static HFONT Font(int px, bool bold) {
        return CreateFontW(-px, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    }
    // Text only. Downsample short strips so Chinese glyphs stay smooth even on a
    // desktop without ClearType. A long description never owns a full-height bitmap.
    static void DrawLabel(HDC target, RECT r, const std::wstring& value, int px,
                          COLORREF color, bool bold, UINT flags) {
        RECT clip{}, visible{};
        if (!GetClipBox(target,&clip) || !IntersectRect(&visible,&clip,&r)) return;
        const auto width=visible.right-visible.left;
        const auto height=std::min<LONG>(96,visible.bottom-visible.top);
        Canvas strip(width*2,height*2);
        const auto font=Font(2*px,bold);
        auto old=SelectObject(strip.dc,font);
        SetTextColor(strip.dc,color);
        const auto saved=SaveDC(target);
        SetStretchBltMode(target,HALFTONE);
        SetBrushOrgEx(target,0,0,nullptr);
        for (LONG y=visible.top;y<visible.bottom;y+=height) {
            const auto rows=std::min(height,visible.bottom-y);
            StretchBlt(strip.dc,0,0,width*2,rows*2,target,visible.left,y,width,rows,SRCCOPY);
            RECT box{(r.left-visible.left)*2,(r.top-y)*2,(r.right-visible.left)*2,(r.bottom-y)*2};
            DrawTextW(strip.dc,value.c_str(),int(value.size()),&box,flags);
            StretchBlt(target,visible.left,y,width,rows,strip.dc,0,0,width*2,rows*2,SRCCOPY);
        }
        RestoreDC(target,saved);
        SelectObject(strip.dc,old);
        DeleteObject(font);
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
        if (!out) throw std::runtime_error("could not save preview");
    }
};
}
