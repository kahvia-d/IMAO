#pragma once
#include "../Coordinate/IdentifyWorldCoordinates/AnchorOcr.h"
#include "NavigationHeight.h"
#include "ReadoutWorkSchedule.h"
#include <array>
#include <algorithm>
#include <string_view>
#include <string>
#include <vector>

namespace DirectionHud {
// Only the overlay thread touches this state. Publishing a new XYZ never
// republishes an old minimap frame or changes the localization clock.
struct AnchorContext {
    std::uint64_t session{}, generation{}, geometry{};
    int scene{};
    std::string profile, route, target;
    bool operator==(const AnchorContext&) const = default;
};

struct AnchorDrawTrace {
    using Time = NavigationHeight::Clock::time_point;
    enum Reason { Unattached, InvalidRoute, Camera, Heading, Frame, Missing, Expired, Projection, Visible, Count };
    Reason reason = Unattached;
    Time used{}, at{}, headingAt{}, pitchAt{};
    std::uint64_t frame{}, sourceFrame{}, pitchFrame{};
    const char* pitchSource="none";
    double heading{}, pitch{}, travel{}, dx{}, dy{}, rawX{}, rawY{}, leadX{}, finalX{}, finalY{};
    bool compensated{}, bridgeMiss{}, propagated{}, resolved{};
};

struct AnchorMetrics {
    using Clock = NavigationHeight::Clock;
    using Time = Clock::time_point;
    struct Times {
        std::vector<int> ms;
        void Add(Time end, Time start) {
            if (end >= start && start != Time{} && ms.size() < 512)
                ms.push_back(int(std::chrono::duration_cast<std::chrono::milliseconds>(end-start).count()));
        }
        std::string Summary() {
            if (ms.empty()) return "na";
            std::sort(ms.begin(),ms.end());
            return std::to_string(ms[(ms.size()-1)/2]) + "/" + std::to_string(ms[(ms.size()*95-1)/100]);
        }
    };
    Time start{};
    unsigned propagated{}, resolved{}, captures{}, fresh{}, attempts{}, submitted{}, done{}, candidates{}, accepted{}, published{},
        busy{}, abandoned{}, invalid{}, late{}, mismatch{}, unconfirmed{}, reused{}, drawnNew{}, repeated{},
        compensated{}, noBridge{}, timedOut{};
    std::array<unsigned,AnchorDrawTrace::Count> reasons{};
    Times submitAge, doneAge, consumeAge, publishAge, firstDrawAge, drawAge;
    AnchorDrawTrace lastVisible{};
    std::string Summary(Time now, std::uint64_t lastFrame) {
        using std::to_string;
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now-start).count();
        const auto& t=lastVisible;
        std::string s="periodMs=100 windowMs="+to_string(elapsed)+" capture="+to_string(captures)+
            " fresh="+to_string(fresh)+" attempts="+to_string(attempts)+" submitted="+to_string(submitted)+
            " done="+to_string(done)+" candidates="+to_string(candidates)+" accepted="+to_string(accepted)+
            " published="+to_string(published)+" drawnNew="+to_string(drawnNew)+" repeat="+to_string(repeated)+
            " reusedNormal="+to_string(reused)+" busy="+to_string(busy)+" abandoned="+to_string(abandoned)+
            " invalid="+to_string(invalid)+" late="+to_string(late)+" mismatch="+to_string(mismatch)+
            " unconfirmed="+to_string(unconfirmed)+" timeout="+to_string(timedOut)+
            " ageP50P95Ms[submit,done,consume,publish,firstDraw,draw]="+submitAge.Summary()+","+
            doneAge.Summary()+","+consumeAge.Summary()+","+publishAge.Summary()+","+
            firstDrawAge.Summary()+","+drawAge.Summary()+" lastOcrFrame="+to_string(lastFrame)+
            " compensated="+to_string(compensated)+" noBridge="+to_string(noBridge)+
            " propagated="+to_string(propagated)+" resolved="+to_string(resolved);
        constexpr const char* names[]{"unattached","invalidRoute","camera","heading","source","noOcr",
                                      "positionGuard","outOfView","visible"};
        static_assert(std::size(names)==AnchorDrawTrace::Count);
        for (size_t i=0;i<reasons.size();++i) s+=" "+std::string(names[i])+"="+to_string(reasons[i]);
        if (t.frame) {
            const auto pair=[](double x,double y){return std::to_string(x)+","+std::to_string(y);};
            s+=" drawFrame="+to_string(t.frame)+" sourceFrame="+to_string(t.sourceFrame)+
                " pitchFrame="+to_string(t.pitchFrame)+" pitchSource="+t.pitchSource+
                " pitchAgeMs="+to_string(std::chrono::duration_cast<std::chrono::milliseconds>(t.at-t.pitchAt).count())+
                " headingPitch="+pair(t.heading,t.pitch)+
                " headingAgeMs="+to_string(std::chrono::duration_cast<std::chrono::milliseconds>(t.at-t.headingAt).count())+
                " zoom="+to_string(t.travel)+" motionXY="+pair(t.dx,t.dy)+" raw="+pair(t.rawX,t.rawY)+
                " leadX="+to_string(t.leadX)+" final="+pair(t.finalX,t.finalY);
        }
        return s;
    }
};

class AnchorReadout {
    using Clock=NavigationHeight::Clock;
    using Time=Clock::time_point;
    using Fix=NavigationHeight::Fix;
    using Ticket=std::shared_ptr<AnchorTicket>;
    AnchorContext context;
    NavigationHeight height;
    ReadoutWorkSchedule cadence;
    Ticket pending;
    Time requested{}, sampleAt{}, lastDrawn{}, lastNormal{}, started{};
    std::uint64_t serial{}, submittedFrame{}, observedFrame{};
    AnchorMetrics metrics;

    void Consume(std::uint64_t frame, Time now, const Coordinate& visual) {
        using namespace std::chrono_literals;
        if (!pending) return;
        if (!pending->ready.load(std::memory_order_acquire)) {
            if (now-requested>400ms) { ++metrics.timedOut; pending.reset(); }
            return;
        }
        auto ticket=std::move(pending);
        const auto& r=ticket->result;
        if (r.status==CoordinateRecognitionStatus::Stale) { ++metrics.abandoned; return; }
        ++metrics.done;
        metrics.doneAge.Add(r.completedAt,r.capturedAt);
        metrics.consumeAge.Add(now,r.capturedAt);
        if (r.sessionId!=context.session || r.uiGeneration!=context.generation || r.requestId!=serial ||
            r.frameId!=submittedFrame || r.frameId>frame || r.capturedAt!=sampleAt ||
            r.capturedAt>now || now-r.capturedAt>400ms) { ++metrics.late; return; }
        if (r.status!=CoordinateRecognitionStatus::Ready || r.candidates.empty()) { ++metrics.invalid; return; }
        ++metrics.candidates;
        const auto& c=r.candidates.front();
        if (!c.hasHeight || !c.correction.empty() || !std::isfinite(c.modelScore) || c.modelScore<.80f ||
            c.z < -5000 || c.z > 5000) { ++metrics.invalid; return; }
        if (!(std::hypot(visual.x-c.x,visual.y-c.y)<=16)) { ++metrics.mismatch; return; }
        ++metrics.accepted;
        height.Observe(context.scene,context.generation,r.frameId,r.capturedAt,c.x,c.y,c.z,c.modelScore);
        auto fix=height.Read(context.scene,context.generation,now,visual.x,visual.y);
        if (fix && fix->at==r.capturedAt) {
            ++metrics.published;
            // The checked value becomes available in the same overlay tick.
            metrics.publishAge.Add(now,r.capturedAt);
        } else ++metrics.unconfirmed;
    }
public:
    ~AnchorReadout() { Stop(); }
    AnchorReadout()=default;
    AnchorReadout(const AnchorReadout&)=delete;
    AnchorReadout& operator=(const AnchorReadout&)=delete;
    bool Active() const { return context.session!=0; }
    void Stop() {
        if (!Active()) return;
        auto owner=context.session;
        anchorReadoutSession.compare_exchange_strong(owner,0,std::memory_order_relaxed);
        if (pending) ++metrics.abandoned;
        pending.reset();
        context={};
        height={};
        cadence.ResetSubmissions();
        observedFrame=0;
        lastDrawn=lastNormal=sampleAt={};
    }
    // Submit is injected so tests exercise the production clock and checks
    // with both controlled deliveries and the real single CTC worker.
    template<class Submit>
    std::optional<Fix> Update(const AnchorContext& key,const Coordinate& visual,
            std::uint64_t frame,Time captured,Time now,std::optional<Fix> regular,Submit submit) {
        using namespace std::chrono_literals;
        if (!key.session || !key.scene || key.target.empty()) { Stop(); return {}; }
        if (key!=context) {
            Stop();
            context=key;
            submittedFrame=0;
            anchorReadoutSession.store(key.session,std::memory_order_relaxed);
            started=now;
        }
        if (metrics.start==Time{}) metrics.start=now;
        const bool fresh=frame && captured>=started && now>=captured && now-captured<120ms;
        if (frame && observedFrame!=frame) {
            observedFrame=frame;
            ++metrics.captures;
            if (fresh) ++metrics.fresh;
        }
        if (frame) Consume(frame,now,visual);
        auto fix=height.Read(key.scene,key.generation,now,visual.x,visual.y);
        if (regular && regular->Fresh(now) && regular->at>=started &&
            std::hypot(regular->x-visual.x,regular->y-visual.y)<=16 && (!fix || regular->at>fix->at)) {
            fix=regular;
            if (lastNormal!=regular->at) { lastNormal=regular->at; ++metrics.reused; }
        }
        constexpr auto period=100ms;
        if (!pending && fresh && frame>submittedFrame && captured>sampleAt &&
            (!fix || captured>fix->at) && cadence.SubmissionDue(now,period)) {
            ++metrics.attempts;
            CoordinateRecognitionRequest request;
            request.sessionId=key.session;
            request.uiGeneration=key.generation;
            request.frameId=frame;
            request.capturedAt=captured;
            request.requestId=++serial;
            pending=submit(std::move(request));
            if (pending) {
                ++metrics.submitted;
                metrics.submitAge.Add(now,captured);
                cadence.Submitted(now,period);
                submittedFrame=frame;
                sampleAt=captured;
                requested=now;
            } else ++metrics.busy;
        }
        return fix;
    }
    void Draw(const AnchorDrawTrace& trace) {
        if (!Active()) return;
        ++metrics.reasons[trace.reason];
        if (trace.bridgeMiss) ++metrics.noBridge;
        if (trace.reason!=AnchorDrawTrace::Visible) return;
        metrics.propagated+=trace.propagated;
        metrics.resolved+=trace.resolved;
        metrics.lastVisible=trace;
        metrics.drawAge.Add(trace.at,trace.used);
        if (trace.compensated) ++metrics.compensated;
        if (trace.used!=lastDrawn) {
            ++metrics.drawnNew;
            metrics.firstDrawAge.Add(trace.at,trace.used);
            lastDrawn=trace.used;
        } else ++metrics.repeated;
    }
    const AnchorMetrics& Stats() const { return metrics; }
    std::string Report(Time now) {
        if (metrics.start==Time{} || (Active() && now-metrics.start<std::chrono::seconds(2))) return {};
        auto result=metrics.Summary(now,submittedFrame);
        metrics={};
        if (Active()) metrics.start=now;
        return result;
    }
};
}
