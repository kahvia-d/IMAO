#include "DrawDirection.h"
#include "DirectionGlyph.h"
#include "../../Coordinate/CameraHeading.h"
#include "../../Runtime/StructuredLogger.h"
#include "../../Runtime/VisualPitch.h"
#include "../../Runtime/AnchorReadout.h"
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
                     Mode mode, AnchorDrawTrace& trace) {
    const auto now=Clock::now();
    trace.reason=AnchorDrawTrace::InvalidRoute;
    trace.at=now;
    trace.frame=capture.frameId;
    trace.sourceFrame=frame.frameId;
    if (mode==Mode::Off || frame.direction.itemId.empty() || !frame.focused || frame.mapVisible || !frame.minimapVisible ||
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
    if (!routeTrack.Continues(identity,frame.minimapMotion.generation,capture.geometryRevision,
                              frame.playerScene,now)) {
        guard={};
        movement={};
        follow={};
        heading.reset();
        lastAnchor.reset();
        cameraFrame=0;
        anchorAt=arrowAt={};
    }
    if (cameraFrame!=capture.frameId) {
        cameraFrame=capture.frameId;
        const auto ring=capture.image(hud::MapBox(capture.image.size(),hud::kMinimap));
        if (auto observed=CameraHeading(ring)) {
            heading=observed;
            if (camera)
                heading=Vision::RefineHeading(ring,*observed);
            cameraAt=capture.capturedAt;
        }
    }
    if (now<cameraAt || now-cameraAt>std::chrono::milliseconds(180)) heading.reset();
    const auto point=motion.Apply(route.routePointsScreenCoord[1]);
    const auto center=frame.minimapMotion.screenCenter;
    const double east=(point.x-center.x)/pixelsPerMeter, south=(point.y-center.y)/pixelsPerMeter;
    AnchorHeading direct;
    if (heading) direct={cameraAt,cameraAt,*heading};
    const auto bearing=ProjectionHeading(camera ? camera->bearing : AnchorHeading{},direct,now);
    const bool usable=bearing.Fresh(now);
    const bool project=UsesAnchor(mode);
    auto spatialPlayer=player;
    // Keep the OCR continuity check warm while the camera is seeking a new view.
    if (project) {
        // Optical motion in a propagated angle is already included. Use
        // the exposure time to avoid applying the same yaw increment twice.
        if (camera) camera->adjustment = camera->adjustment.ForHeading(bearing.at);
        const auto checked=guard.Update(player,now,camera,
            usable && bearing.at==bearing.observed ? std::optional<double>(bearing.angle) : std::nullopt);
        const bool registered=frame.Fresh(now) && !frame.minimapReadout.active &&
                              !guard.ForwardOnly(checked);
        spatialPlayer=movement.Update(player,checked,capture.capturedAt,now,east,south,registered);
        follow.Observe(player,checked,capture.capturedAt,now,east,south,registered,bearing,camera);
        trace.bridgeMiss=player && !checked && !spatialPlayer &&
            now-player->at>std::chrono::milliseconds(200) && now-player->at<=std::chrono::milliseconds(400);
        if (spatialPlayer && player && spatialPlayer->at==player->at) {
            // These two estimates cover the same motion. Apply only one.
            if(camera && camera->adjustment.Applies(player->at,now)){
                if (checked && checked->at==player->at) spatialPlayer=checked;
                else camera->adjustment={};
            }
            trace.dx=spatialPlayer->x-player->x;
            trace.dy=spatialPlayer->y-player->y;
            if(camera && camera->adjustment.Applies(player->at,now)){
                trace.dx+=camera->adjustment.east;
                trace.dy+=camera->adjustment.south;
            }
            trace.compensated=!checked || trace.dx!=0 || trace.dy!=0;
        }
    }
    const auto z=player && player->Fresh(now) ? std::optional<int>(player->z) : std::nullopt;
    const auto layout=Place(capture.image.cols,capture.image.rows);
    ImGuiPainter painter{ImGui::GetBackgroundDrawList()};
    const double dt=std::chrono::duration<double>(now-anchorAt).count();
    bool visible=false;
    if (project && camera && usable && frame.Fresh(now)) {
        AnchorPosition verifiedTarget{};
        auto anchor=ProjectWorldAnchor(capture.image.cols,capture.image.rows,bearing.angle,*camera,
                                       direction.itemId,direction.target,spatialPlayer,now,player,&verifiedTarget);
        if (anchor) {
            // Damp small OCR and heading fluctuations without dragging across
            // the screen on a target switch or a fast turn.
            cv::Point2d pos(anchor->x,anchor->y);
            // Predict before damping, using each camera sample once. The raw
            // projection above must already be visible and in front of us.
            const double motionScale=Vision::SceneRegion(capture.image.size()).width/2560.;
            const double x=follow.Predict(pos.x,capture.image.cols,capture.image.rows,
                motionScale,*camera,bearing,verifiedTarget,*spatialPlayer,player,now);
            trace.reason=AnchorDrawTrace::Visible;
            trace.used=spatialPlayer->at;
            trace.headingAt=bearing.observed;
            trace.heading=bearing.angle;
            trace.propagated=bearing.at!=bearing.observed;
            trace.resolved=bearing.resolved;
            trace.pitch=camera->pitch;
            trace.travel=camera->travel;
            trace.rawX=pos.x;
            trace.rawY=pos.y;
            trace.leadX=x;
            const double aimY=follow.ProjectY(pos.y,capture.image.cols,capture.image.rows,
                motionScale,*camera,bearing,verifiedTarget,*spatialPlayer,player,now);
            pos.x=std::clamp(x,54.*layout.scale,capture.image.cols-54.*layout.scale);
            if (lastAnchor && dt>0 && dt<.12) {
                const double delta=cv::norm(pos-*lastAnchor)/layout.scale;
                if (delta<64) {
                    const double weight=1.-std::exp(-dt*(18.+delta));
                    pos.y=lastAnchor->y+(pos.y-lastAnchor->y)*weight;
                }
            }
            if (lastAnchor) {
                pos.y=follow.Vertical(aimY,lastAnchor->y,dt,motionScale,pos.y);
                pos.x=follow.Follow(pos.x,lastAnchor->x,dt,motionScale);
            }
            lastAnchor=pos;
            AnchorFollow::CorrectLens(pos,*camera,capture.image.cols,capture.image.rows,motionScale*2560.);
            trace.finalX=pos.x;
            trace.finalY=pos.y;
            anchor->x=pos.x;
            anchor->y=pos.y;
            anchorAt=now;
            PaintAnchor(painter,*anchor,layout.scale);
            visible=true;
        }
    }
    if (project && !visible) {
        trace.reason=!camera ? AnchorDrawTrace::Camera :
            !usable ? AnchorDrawTrace::Heading :
            !frame.Fresh(now) ? AnchorDrawTrace::Frame : !player ? AnchorDrawTrace::Missing :
            !spatialPlayer ? AnchorDrawTrace::Expired : AnchorDrawTrace::Projection;
        if (lastAnchor) {
            const char* reason=!camera ? "camera" : !usable ?
                "heading" : !frame.Fresh(now) ? "frame" : !player ? "no-ocr" :
                !spatialPlayer ? "position-guard" : "projection";
            const auto age=[&](auto at){return std::chrono::duration_cast<std::chrono::milliseconds>(now-at).count();};
            StructuredLogger::Record("info","anchor-preview","fallback",
                std::string("reason=")+reason+" captureMs="+std::to_string(age(capture.capturedAt))+
                " headingMs="+std::to_string(age(cameraAt))+" ocrMs="+std::to_string(player ? age(player->at) : -1)+
                " fanAgeMs="+std::to_string(camera && camera->bearing.observed!=Clock::time_point{} ?
                                           age(camera->bearing.observed) : -1));
        }
        lastAnchor.reset();
    }
    if (!ShowArrow(mode,visible)) {
        arrowAt={};
        return visible;
    }
    // If the fan was contradicted by coherent motion, do not point the
    // fallback arrow in that same rejected direction.
    auto cueHeading=heading;
    if (camera && (camera->bearing.conflict || (!heading && usable)))
        cueHeading=usable ? std::optional<double>(bearing.angle) : std::nullopt;
    auto cue=Resolve(east,south,cueHeading,direction.target,z);
    if (!cue) { arrowAt={}; return visible; }
    // In Both mode the arrow keeps its own smoothing clock across projection gaps.
    if (arrowAt!=Clock::time_point{})
        *cue=Ease(previous,*cue,std::chrono::duration<double>(now-arrowAt).count());
    arrowAt=now;
    previous=*cue;
    Paint(painter,layout,*cue);
    return visible;
}
}
