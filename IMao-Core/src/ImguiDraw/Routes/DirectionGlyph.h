#pragma once
#include "../../Runtime/DirectionCue.h"
#include "../../Runtime/SpatialAnchor.h"

namespace DirectionHud {
struct Point { float x, y; };
struct Layout {
    Point center;
    float scale;
};
inline Layout Place(int width, int height) {
    return {{width * .5f, height * .28f}, std::max(.8f, std::min(width/1920.f, height/1080.f))};
}

// A hollow marker keeps the object visible. The small dot at its foot is the
// projected position; the distance stays above the silhouette.
template<class Painter>
void PaintAnchor(Painter& p, const Anchor& anchor, float scale) {
    const auto at=[&](float x,float y) -> Point {
        return {float(anchor.x)+x*scale,float(anchor.y)+y*scale};
    };
    constexpr unsigned shade=0x211a19, gold=0xffc45a, ivory=0xfffae6;
    const Point top=at(0,-36), right=at(12,-23), tip=at(0,-9), left=at(-12,-23);
    const Point corners[]={top,right,tip,left};
    for (int i=0;i<4;++i) {
        p.Line(corners[i],corners[(i+1)%4],shade,205,4.6f*scale);
    }
    for (int i=0;i<4;++i) {
        p.Line(corners[i],corners[(i+1)%4],i==0||i==3?ivory:gold,255,2.25f*scale);
    }
    p.Triangle(at(-5,-16),at(5,-16),tip,gold,255);
    const auto dot=[&](float r, unsigned color) {
        p.Triangle(at(-r,0),at(0,-r),at(r,0),color,255);
        p.Triangle(at(-r,0),at(r,0),at(0,r),color,255);
    };
    dot(3.5f,shade);
    dot(2.4f,ivory);
    p.Label(at(0,-49),anchor.distance,scale,ivory,shade);
}

// Draw in client pixels. The test rasterizer uses exactly the same faces and strokes.
template<class Painter>
void Paint(Painter& p, Layout layout, const Cue& cue) {
    const float s = layout.scale;
    const auto origin = layout.center;
    constexpr unsigned ink = 0x1a1720, amber = 0xffcc69, white = 0xfff9e6;
    const float cy = float(std::cos(cue.yaw)), sy = float(std::sin(cue.yaw));
    // Looking down onto a small floating arrow. Bound the incline so the tip
    // never flips when pointing backwards/up or straight ahead/down.
    const float pitch = float(.27 * std::sin(cue.pitch));
    const float cp = std::cos(pitch), sp = std::sin(pitch);
    const auto project = [&](float side, float along, float height) -> Point {
        const float f = cp*along - sp*height, z = sp*along + cp*height;
        const float x = cy*side + sy*f, y = -sy*side + cy*f;
        const float k = 176.f/(176.f + .56f*y - .8285f*z);
        return {origin.x + s*x*k, origin.y - s*((.8285f*y+.56f*z)*k + 12*sp)};
    };
    const auto line = [&](Point a, Point b, unsigned color, int alpha, float thickness) {
        p.Line(a,b,color,alpha,s*thickness);
    };
    if (!cue.verticalOnly) {
        const Point face[] = {project(0,29,2), project(16,-14,2), project(0,-2,2), project(-16,-14,2)};
        const Point base[] = {project(0,29,-3), project(16,-14,-3), project(0,-2,-3), project(-16,-14,-3)};
        const Point ridge = project(0,8,5);
        for (int i=0; i<4; ++i) {
            const int j=(i+1)%4;
            line(base[i],base[j],ink,100,4.0f);
            line(face[i],face[j],ink,145,3.0f);
            line(base[i],face[i],ink,150,3.0f);
        }
        for (int i=0; i<4; ++i) {
            const int j=(i+1)%4;
            const auto a=face[i], b=face[j], c=base[j], d=base[i];
            if ((b.x-a.x)*(d.y-a.y) - (b.y-a.y)*(d.x-a.x) >= 0) continue;
            const unsigned gold = i == 0 || i == 2 ? 0xac722d : 0xd99842;
            p.Triangle(a,b,c,gold,250);
            p.Triangle(a,c,d,gold,250);
            line(d,c,ink,206,1.3f);
        }
        constexpr unsigned palette[] = {0xffdf97, 0xcd8838, 0xf3b750, 0xfffae6};
        for (int i=0; i<4; ++i) {
            const auto a=face[i], b=face[(i+1)%4];
            p.Triangle(a,b,ridge,palette[i],248);
            line(a,b,white,228,1.35f);
        }
        line(face[0],ridge,0xffffff,220,1.15f);
        line(face[2],ridge,white,175,1.f);
    }
    if (cue.vertical) {
        const float dir = float(cue.vertical);
        // Stable label baseline: turning the camera must not bounce the text.
        const float y = cue.verticalOnly ? origin.y : origin.y - dir*s*42;
        const float k = s * (cue.verticalOnly ? 1.4f : 1.f);
        const float width = cue.meters ? p.LabelWidth(cue.meters,k) : 0;
        const float x = origin.x - (cue.meters ? (width+4*k)*.5f : 0);
        const Point tip{x,y-dir*5*k}, a{x-4.5f*k,y-dir*.5f*k}, b{x+4.5f*k,y-dir*.5f*k}, end{x,y+dir*5*k};
        for (const Point v : {a,b,end}) line(v,tip,ink,215,4.1f);
        for (const Point v : {a,b,end}) line(v,tip,amber,255,1.8f);
        if (cue.meters) p.Label({origin.x+8*k,y},cue.meters,k,white,ink);
    }
}
}
