#include "DrawDirection.h"
#include "DirectionGlyph.h"
#include "../../Coordinate/CameraHeading.h"
#ifdef IMAO_SPATIAL_PREVIEW
#include "../../Runtime/StructuredLogger.h"
#include "../../Runtime/VisualPitch.h"
#include "../../Runtime/AnchorReadout.h"
#endif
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

bool Indicator::Draw(const OverlayFrame& frame, const CapturedFrame& capture, const OverlayScreenTransform& motion,
                     std::optional<CameraView> camera, const std::optional<NavigationHeight::Fix>& player,
                     AnchorDrawTrace* trace) {
    const auto now=Clock::now();
#ifdef IMAO_SPATIAL_PREVIEW
    trace->reason=AnchorDrawTrace::InvalidRoute;
    trace->at=now;
    trace->frame=capture.frameId;
    trace->sourceFrame=frame.frameId;
#endif
    if (frame.direction.itemId.empty() || !frame.focused || frame.mapVisible || !frame.minimapVisible ||
        frame.minimapRoutes.empty() || !frame.minimapMotion.reliable || !capture.frameId ||
        capture.capturedAt>now || now-capture.capturedAt>=capture.maximumAge ||
        capture.image.cols!=frame.clientRect.right || capture.image.rows!=frame.clientRect.bottom) return false;
    const auto& route=frame.minimapRoutes.front();
    if (!route.emphasized || route.preview || route.handDrawn || route.previousTarget ||
        route.senceId!=frame.playerScene || route.routePointsScreenCoord.size()!=2 ||
        route.profileId!=DrawItemBase::MarkerProfile() ||
        !RoutePlanningService::DrawingVisibility().Allows(route,true)) return false;
    const auto* scene=Scene::Find(frame.playerScene);
    if (!scene) return false;
    const double pixelsPerMeter=motion.scale*frame.minimapMotion.pixelsPerUnit*scene->scale;
    if (!(pixelsPerMeter>0) || !std::isfinite(pixelsPerMeter)) return false;

    const auto& direction=frame.direction;
    const auto identity=route.profileId+"|"+route.routePlanId+"|"+direction.itemId;
    if (frame.minimapMotion.generation!=generation || capture.geometryRevision!=geometry ||
        sceneId!=frame.playerScene || target!=identity || now-drawnAt>std::chrono::milliseconds(400)) {
        generation=frame.minimapMotion.generation;
        geometry=capture.geometryRevision;
        sceneId=frame.playerScene;
        guard={};
        movement={};
        heading.reset();
        lastAnchor.reset();
        cameraFrame=0;
        drawnAt={};
    }
    if (cameraFrame!=capture.frameId) {
        cameraFrame=capture.frameId;
        const auto ring=capture.image(hud::MapBox(capture.image.size(),hud::kMinimap));
        if (auto observed=CameraHeading(ring)) {
            heading=observed;
#ifdef IMAO_SPATIAL_PREVIEW
            if (camera)
                heading=Vision::RefineHeading(ring,*observed);
#endif
            cameraAt=capture.capturedAt;
        }
    }
    if (now<cameraAt || now-cameraAt>std::chrono::milliseconds(180)) heading.reset();
    const auto point=motion.Apply(route.routePointsScreenCoord[1]);
    const auto center=frame.minimapMotion.screenCenter;
    const double east=(point.x-center.x)/pixelsPerMeter, south=(point.y-center.y)/pixelsPerMeter;
    auto spatialPlayer=player;
#ifdef IMAO_SPATIAL_PREVIEW
    // Keep the OCR continuity check warm while the camera is seeking a new view.
    {
        const auto checked=guard.Update(player,now,camera);
        spatialPlayer=movement.Update(player,checked,capture.capturedAt,now,east,south,
            frame.Fresh(now) && !frame.minimapReadout.active);
        trace->bridgeMiss=player && !checked && !spatialPlayer &&
            now-player->at>std::chrono::milliseconds(200) && now-player->at<=std::chrono::milliseconds(400);
        if (spatialPlayer && player && spatialPlayer->at==player->at) {
            // These two estimates cover the same motion. Apply only one.
            if(camera && camera->adjustment.Applies(player->at,now)){
                if (checked && checked->at==player->at) spatialPlayer=checked;
                else camera->adjustment={};
            }
            trace->dx=spatialPlayer->x-player->x;
            trace->dy=spatialPlayer->y-player->y;
            if(camera && camera->adjustment.Applies(player->at,now)){
                trace->dx+=camera->adjustment.east;
                trace->dy+=camera->adjustment.south;
            }
            trace->compensated=!checked || trace->dx!=0 || trace->dy!=0;
        }
    }
#endif
    const auto z=player && player->Fresh(now) ? std::optional<int>(player->z) : std::nullopt;
    const auto layout=Place(capture.image.cols,capture.image.rows);
    ImGuiPainter painter{ImGui::GetBackgroundDrawList()};
    const double dt=std::chrono::duration<double>(now-drawnAt).count();
    if (camera && heading && frame.Fresh(now) && now-cameraAt<=std::chrono::milliseconds(100)) {
        auto anchor=ProjectWorldAnchor(capture.image.cols,capture.image.rows,*heading,*camera,
                                       direction.itemId,direction.target,spatialPlayer,now);
        if (anchor) {
            // Damp small OCR and heading fluctuations without dragging across
            // the screen on a target switch or a fast turn.
            cv::Point2d pos(anchor->x,anchor->y);
#ifdef IMAO_SPATIAL_PREVIEW
            // Predict before damping, using each camera sample once. The raw
            // projection above must already be visible and in front of us.
            if (!lastAnchor || dt>=.09) { lead={}; horizontal={}; }
            const double x=lead.Update(pos.x,cameraAt,now,capture.image.cols/2560.);
            trace->reason=AnchorDrawTrace::Visible;
            trace->used=spatialPlayer->at;
            trace->headingAt=cameraAt;
            trace->heading=*heading;
            trace->pitch=camera->pitch;
            trace->travel=camera->travel;
            trace->rawX=pos.x;
            trace->rawY=pos.y;
            trace->leadX=x;
            pos.x=std::clamp(x,54.*layout.scale,capture.image.cols-54.*layout.scale);
#endif
            if (lastAnchor && target==identity && dt>0 && dt<.12) {
                const double delta=cv::norm(pos-*lastAnchor)/layout.scale;
                if (delta<64) {
                    const double weight=1.-std::exp(-dt*(18.+delta));
                    pos.y=lastAnchor->y+(pos.y-lastAnchor->y)*weight;
                }
            }
#ifdef IMAO_SPATIAL_PREVIEW
            pos.x=horizontal.Update(pos.x,now,capture.image.cols/2560.);
            trace->finalX=pos.x;
            trace->finalY=pos.y;
#endif
            anchor->x=pos.x;
            anchor->y=pos.y;
            lastAnchor=pos;
            target=identity;
            drawnAt=now;
            PaintAnchor(painter,*anchor,layout.scale);
            return true;
        }
    }
#ifdef IMAO_SPATIAL_PREVIEW
    trace->reason=!camera ? AnchorDrawTrace::Camera :
        !heading || now-cameraAt>std::chrono::milliseconds(100) ? AnchorDrawTrace::Heading :
        !frame.Fresh(now) ? AnchorDrawTrace::Frame : !player ? AnchorDrawTrace::Missing :
        !spatialPlayer ? AnchorDrawTrace::Expired : AnchorDrawTrace::Projection;
    if (lastAnchor) {
        const char* reason=!camera ? "camera" : !heading || now-cameraAt>std::chrono::milliseconds(100) ?
            "heading" : !frame.Fresh(now) ? "frame" : !player ? "no-ocr" :
            !spatialPlayer ? "position-guard" : "projection";
        const auto age=[&](auto at){return std::chrono::duration_cast<std::chrono::milliseconds>(now-at).count();};
        StructuredLogger::Record("info","anchor-preview","fallback",
            std::string("reason=")+reason+" captureMs="+std::to_string(age(capture.capturedAt))+
            " headingMs="+std::to_string(age(cameraAt))+" ocrMs="+std::to_string(player ? age(player->at) : -1));
    }
#endif
    auto cue=Resolve(east,south,heading,direction.target,z);
    if (!cue) { lastAnchor.reset(); return false; }
    if (!lastAnchor && target==identity) *cue=Ease(previous,*cue,dt);
    lastAnchor.reset();
    target=identity;
    drawnAt=now;
    previous=*cue;
    Paint(painter,layout,*cue);
    return false;
}
}
