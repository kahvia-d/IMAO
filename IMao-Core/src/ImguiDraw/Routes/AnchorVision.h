#pragma once
#include "../../Runtime/FrameState.h"
#include "../../Runtime/LatestTaskWorker.h"
#include "../../Runtime/SpatialAnchor.h"
#include "../../Runtime/StructuredLogger.h"
#include "../../Runtime/WindowTracker.h"
#include "../../Runtime/AnchorCapture.h"
#include "../../Runtime/AnchorHeading.h"
#include "../../Coordinate/HudLayout.h"

namespace DirectionHud {
// Only the latest capture is submitted. Scene tracking and the short history never
// run on the rendering thread. Cancellation also drops in-flight results.
class AnchorVision {
    using Clock = Vision::Clock;
    static constexpr double mouseScale=.86;
    struct Request {
        std::shared_ptr<const CapturedFrame> frame;
        double mouse;
        std::optional<double> seed;
        std::optional<Vision::Location> position;
        Clock::time_point positionAt;
        std::uint64_t epoch;
    };
    struct Result {
        Vision::PanResult tracked;
        Clock::time_point at;
        double mouse;
        double cost;
        std::uint64_t frameId;
        Vision::SceneStats stats;
    };
    Result Compute(Request request) {
        const auto begin=Clock::now();
        if (workerEpoch!=request.epoch) {
            tracker.Clear();
            workerEpoch=request.epoch;
        }
        const auto at=request.frame->capturedAt;
        const auto frameId=request.frame->frameId;
        const auto& image=request.frame->image;
        cv::Mat pixels,wide;
        if (!Vision::PrepareScene(image,pixels,wide))
            return {{},at,request.mouse,0,frameId,{}};
        const auto fan=Vision::ReadFan(image(hud::MapBox(image.size(),hud::kMinimap)));
        request.frame.reset();
        auto r=tracker.Push(pixels,wide,at,{},request.position,request.positionAt,request.seed,&fan);
        return {r,at,request.mouse,std::chrono::duration<double,std::milli>(Clock::now()-begin).count(),
                frameId,tracker.TakeStats()};
    }
    void Stop() {
        pending.reset();
        if (!active) return;
        Vision::requested.store(false,std::memory_order_relaxed);
        worker.Cancel();
        ++epoch;
        active=false;
        last={};
        submitted=0;
    }
public:
    ~AnchorVision() { Stop(); }
    Clock::time_point SampleTime() const { return last.at; }
    std::uint64_t SampleFrame() const { return last.frameId; }
    const char* SampleSource() const {
        switch(last.tracked.source) {
        case Vision::Source::Flow: return "flow";
        case Vision::Source::Manual: return "manual";
        case Vision::Source::Turn: return "turn";
        case Vision::Source::Recovered: return "recovered";
        case Vision::Source::Flight: return "flight";
        case Vision::Source::Window: return "window";
        case Vision::Source::Gauge: return "gauge";
        default: return "none";
        }
    }
    std::optional<CameraView> Update(const std::optional<CameraInput>& input,
                                     const std::shared_ptr<const CapturedFrame>& frame,
                                     const std::optional<NavigationHeight::Fix>& player,int scene,
                                     std::uint64_t generation) {
        using namespace std::chrono_literals;
        if (!input || scene<=0) { Stop(); return {}; }
        const auto now=Clock::now();
        if (active && (scene!=activeScene || generation!=activeGeneration ||
                       (frame && (geometry!=frame->geometryRevision || client!=frame->image.size())))) Stop();
        if (input->recentered) {
            Stop();
            pending=Vision::resetPitch+mouseScale*(*input->recentered-PitchEstimate::resetDegrees);
            resetMouse=input->motion;
            resetTime=now;
        }
        if (!frame || !frame->frameId || frame->image.empty())return {};
        if (Vision::WindowRegion(frame->image.size()).empty()) { Stop(); return {}; }
        if (!active) {
            active=true; activeScene=scene; activeGeneration=generation;
            geometry=frame->geometryRevision;
            client=frame->image.size();
            started=reportAt=now;
            hits=misses=turns=restored=windows=gauges=flightHits=flightMisses=0;
            peak=0;
            stats={};
            Vision::requested.store(true,std::memory_order_relaxed);
        }
        Result result{};
        std::string error;
        if (worker.Take(result,error)) {
            if (!error.empty()) {
                StructuredLogger::Record("warning","anchor-preview","tracker",error);
                Stop();
                return {};
            }
            peak=std::max(peak,result.cost);
            stats.patches+=result.stats.patches;
            stats.turns+=result.stats.turns;
            stats.lifts+=result.stats.lifts;
            stats.recovered+=result.stats.recovered;
            stats.expired+=result.stats.expired;
            stats.dropped+=result.stats.dropped;
            stats.verified+=result.stats.verified;
            stats.walking+=result.stats.walking;
            stats.resolved+=result.stats.resolved;
            stats.predicted+=result.stats.predicted;
            stats.maxLagMs=std::max(stats.maxLagMs,result.stats.maxLagMs);
            if(result.tracked.source==Vision::Source::Manual) pending.reset();
            if(result.tracked.source==Vision::Source::Turn) ++turns;
            if(result.tracked.source==Vision::Source::Recovered) ++restored;
            if(result.tracked.source==Vision::Source::Window) ++windows;
            if(result.tracked.source==Vision::Source::Gauge) ++gauges;
            if(result.tracked.source==Vision::Source::Flight) {
                if(result.tracked.view)++flightHits;
                else ++flightMisses;
            }
            if (result.tracked.view) {
                last=result;
                if (last.tracked.view->inliers>0) ++hits;
            } else {
                last={};
                ++misses;
            }
        }
        if (now-reportAt>=5s) {
            StructuredLogger::Record("info","anchor-preview","tracking",
                "matched="+std::to_string(hits)+" missed="+std::to_string(misses)+
                " turns="+std::to_string(turns)+" recovered="+std::to_string(restored)+
                " window="+std::to_string(windows)+" gauge="+std::to_string(gauges)+
                " peakMs="+std::to_string(peak)+" flightMatched="+std::to_string(flightHits)+
                " flightMissed="+std::to_string(flightMisses)+" model=scene"+
                " patches="+std::to_string(stats.patches)+" outer="+std::to_string(stats.turns)+
                " vertical="+std::to_string(stats.lifts)+" relocked="+std::to_string(stats.recovered)+
                " expired="+std::to_string(stats.expired)+" dropped="+std::to_string(stats.dropped)+
                " verifiedStill="+std::to_string(stats.verified)+
                " levelWalk="+std::to_string(stats.walking)+
                " fanResolved="+std::to_string(stats.resolved)+
                " fanPredicted="+std::to_string(stats.predicted)+
                " maxLagMs="+std::to_string(stats.maxLagMs));
            stats={};
            reportAt=now;
            hits=misses=turns=restored=windows=gauges=flightHits=flightMisses=0;
            peak=0;
        }
        if (submitted!=frame->frameId && frame->capturedAt>=started && frame->capturedAt<=now &&
            now-frame->capturedAt<std::min(frame->maximumAge,120ms)) {
            std::optional<Vision::Location> pos;
            if(player && player->Fresh(now) && now-player->at<=400ms)
                pos=Vision::Location{player->x,player->y,double(player->z)};
            std::optional<double> seed;
            if(now-resetTime>500ms)pending.reset();
            if(pending)seed=*pending+mouseScale*(input->motion-resetMouse);
            if (worker.Submit({frame,input->motion,seed,pos,player ? player->at : Clock::time_point{},epoch})) {
                submitted=frame->frameId;
            }
        }
        if (!last.tracked.view || !last.tracked.view->inliers || now<last.at || now-last.at>150ms) return {};
        const double estimate=last.tracked.view->pitch+mouseScale*(input->motion-last.mouse);
        if(!(std::abs(estimate)<70))return {};
        return CameraView{estimate,input->travel,Vision::ClientFov(client,last.tracked.horizontalFov),
                          last.tracked.eastSpeed,last.tracked.southSpeed,last.tracked.rightOffset,
                          last.tracked.adjustment,last.tracked.pivot,last.tracked.bearing};
    }
private:
    bool active=false;
    cv::Size client{};
    std::uint64_t epoch=1, geometry=0, submitted=0, activeGeneration=0;
    Clock::time_point started{},reportAt{},resetTime{};
    std::optional<double> pending;
    double resetMouse=0,peak=0;
    int activeScene=0,hits=0,misses=0,turns=0,restored=0,windows=0,gauges=0,flightHits=0,flightMisses=0;
    Result last{};
    std::uint64_t workerEpoch=0;
    Vision::SceneStats stats;
    Vision::SceneTracker tracker;
    LatestTaskWorker<Request,Result> worker{[this](Request input){return Compute(std::move(input));}};
};
}
