#include "DrawDirection.h"
#include "DirectionGlyph.h"
#include "../../Coordinate/CameraHeading.h"
#include "../../Runtime/RoutePlanningService.h"
#include "../Items/DrawItemBase.h"
#include "../UiTextFont.h"
#include "../../Base/imgui_dx11/imgui.h"
#include <cfloat>

namespace DirectionHud {
namespace {
struct ImGuiPainter {
    ImDrawList* draw;
    static ImU32 Color(unsigned rgb, int alpha) {
        return IM_COL32((rgb>>16)&255, (rgb>>8)&255, rgb&255, alpha);
    }
    void Line(Point a, Point b, unsigned rgb, int alpha, float width) {
        draw->AddLine({a.x,a.y},{b.x,b.y},Color(rgb,alpha),width);
    }
    void Triangle(Point a, Point b, Point c, unsigned rgb, int alpha) {
        // Shared internal edges are opaque, only the silhouette needs an AA stroke.
        const auto flags = draw->Flags;
        draw->Flags &= ~ImDrawListFlags_AntiAliasedFill;
        draw->AddTriangleFilled({a.x,a.y},{b.x,b.y},{c.x,c.y},Color(rgb,alpha));
        draw->Flags = flags;
    }
    float LabelWidth(int meters, float scale) const {
        const auto text=std::to_string(meters)+"m";
        return OverlayTextFont::For(text.c_str())->CalcTextSizeA(16*scale,FLT_MAX,0,text.c_str()).x;
    }
    void Label(Point at, int meters, float scale, unsigned rgb, unsigned outline) {
        const auto text=std::to_string(meters)+"m";
        auto font=OverlayTextFont::For(text.c_str());
        const float size=16*scale;
        const auto extent=font->CalcTextSizeA(size,FLT_MAX,0,text.c_str());
        const ImVec2 pos{std::round(at.x-extent.x/2), std::round(at.y-extent.y/2)};
        const float d=std::max(1.f,std::round(scale));
        for (const auto offset : {ImVec2(-d,0),ImVec2(d,0),ImVec2(0,-d),ImVec2(0,d)})
            draw->AddText(font,size,{pos.x+offset.x,pos.y+offset.y},Color(outline,210),text.c_str());
        draw->AddText(font,size,pos,Color(rgb,255),text.c_str());
    }
};
}

void Indicator::Draw(const OverlayFrame& frame, const CapturedFrame& capture, const OverlayScreenTransform& motion) {
    const auto now=Clock::now();
    if (frame.direction.itemId.empty() || !frame.focused || frame.mapVisible || !frame.minimapVisible ||
        frame.minimapRoutes.empty() || !frame.minimapMotion.reliable || !capture.frameId ||
        capture.capturedAt>now || now-capture.capturedAt>=capture.maximumAge ||
        capture.image.cols!=frame.clientRect.right || capture.image.rows!=frame.clientRect.bottom) return;
    const auto& route=frame.minimapRoutes.front();
    if (!route.emphasized || route.preview || route.handDrawn || route.previousTarget ||
        route.senceId!=frame.playerScene || route.routePointsScreenCoord.size()!=2 ||
        route.profileId!=DrawItemBase::MarkerProfile() ||
        !RoutePlanningService::DrawingVisibility().Allows(route,true)) return;
    const auto* scene=Scene::Find(frame.playerScene);
    if (!scene) return;
    const double pixelsPerMeter=motion.scale*frame.minimapMotion.pixelsPerUnit*scene->scale;
    if (!(pixelsPerMeter>0) || !std::isfinite(pixelsPerMeter)) return;

    if (frame.minimapMotion.generation!=generation || capture.geometryRevision!=geometry) {
        generation=frame.minimapMotion.generation;
        geometry=capture.geometryRevision;
        heading.reset();
        cameraFrame=0;
        drawnAt={};
    }
    if (cameraFrame!=capture.frameId) {
        cameraFrame=capture.frameId;
        const auto ring=capture.image(hud::MapBox(capture.image.size(),hud::kMinimap));
        if (auto observed=CameraHeading(ring)) {
            heading=observed;
            cameraAt=capture.capturedAt;
        }
    }
    if (now<cameraAt || now-cameraAt>std::chrono::milliseconds(180)) heading.reset();
    const auto& direction=frame.direction;
    const auto player=direction.player;
    const auto z=player && player->Fresh(now) ? std::optional<int>(player->z) : std::nullopt;
    const auto point=motion.Apply(route.routePointsScreenCoord[1]);
    const auto center=frame.minimapMotion.screenCenter;
    auto cue=Resolve((point.x-center.x)/pixelsPerMeter,(point.y-center.y)/pixelsPerMeter,heading,direction.target,z);
    if (!cue) return;
    const auto identity=route.profileId+"|"+route.routePlanId+"|"+direction.itemId;
    if (target==identity) *cue=Ease(previous,*cue,std::chrono::duration<double>(now-drawnAt).count());
    target=identity;
    drawnAt=now;
    previous=*cue;
    ImGuiPainter painter{ImGui::GetBackgroundDrawList()};
    Paint(painter,Place(capture.image.cols,capture.image.rows),*cue);
}
}
