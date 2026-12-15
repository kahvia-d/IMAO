#pragma once
#include "Coordinate/IdentifyWorldCoordinates/CoordinateHandoff.h"
#include "Coordinate/IdentifyWorldCoordinates/CoordinateCandidate.h"
#include "App/RegionRecovery.h"
#include "App/ReadoutRegion.h"
#include "App/ReadoutRetry.h"

inline void TestSparseReadout(void (*check)(bool, const std::string&)) {
    using namespace std::chrono_literals;
    using H = CoordinateHandoff;
    const auto t = H::Clock::time_point{} + 10s;
    ReadoutRetry retry;
    auto pacing = OverlayPacing::ResolveEffectivePacing({});
    const auto fast = ReadoutRetry::Pacing(pacing,retry.Observe(false));
    check(fast.minimapReadoutCapturePeriod==100ms && fast.ocrSubmissionInterval==100ms &&
        fast.readoutVisualProbeInterval==pacing.readoutVisualProbeInterval,
        "04: bounded OCR retries must not queue extra SURF work");
    check(retry.Observe(false) && retry.Observe(false) && !retry.Observe(false) &&
        !retry.Observe(false) && !retry.Observe(true) && retry.Observe(false),
        "long blanks throttle back and the next accepted fix rearms retry");
    pacing.profile=OverlayPacing::PerformanceProfile::Custom;
    pacing.ocrSubmissionInterval=350ms;
    check(ReadoutRetry::Pacing(pacing,true).ocrSubmissionInterval==350ms,
        "do not override a custom OCR interval");
    H h;
    H::ReadoutPrior prior{true,1,498,t,-731,1304};
    h.ObserveReadout(t);
    check(!h.ConfirmReadout(500,t+297ms,1,-751,1304,&prior,.743203f),
        "01: one uncertain 20-unit jump must not inherit prior confirmation");
    check(h.ConfirmReadout(502,t+597ms,1,-731,1303,&prior,.878613f),
        "01: a return to the stable track must publish immediately");
    h.Reset();
    check(!h.ConfirmReadout(500,t+297ms,1,-751,1304,&prior,.74f) &&
        h.ConfirmReadout(502,t+440ms,1,-753,1304,&prior,.76f),
        "a second consistent capture may confirm real motion");
    h.Reset();
    check(!h.ConfirmReadout(500,t+130ms,1,-751,1304,&prior,.76f) &&
        !h.ConfirmReadout(501,t+260ms,1,-710,1304,&prior,.77f),
        "two unrelated jumps cannot corroborate each other");
    h.Reset();
    check(h.ConfirmReadout(500,t+1100ms,1,-691,1300,&prior,.99f),
        "04: fresh, confident movement after a gap is not a permanent freeze");
    using Region = ReadoutRegion;
    auto match = [](int n, int q, double ratio, double gap, int scene = 1) {
        VisualLocalizationCandidate c;
        c.sceneId=scene; c.mapCenter={100+gap,200};
        c.inlierCount=n; c.coveredQuadrants=q; c.inlierRatio=ratio;
        c.quality=VisualLocalizationQuality::Marginal;
        c.medianReprojectionError=.48;
        c.scaleWithinExpectedRange=true;
        c.translationDescriptorScore=.7;
        return Region::Window{{scene,{100,200}},c};
    };
    auto a=match(6,1,.666667,2.41);
    auto b=match(12,2,.857143,3.60);
    auto empty=Region::Window{{2,{500,600}},{}};
    const std::vector<Region::Window> completed{a, empty};
    check(Region::FindWindow(completed, a.hint) == &completed.front().fit &&
        Region::FindWindow(completed, empty.hint) == &completed.back().fit,
        "a completed fit or miss is reusable for the identical window on this image");
    check(!Region::FindWindow(completed, {1,{100.01,200}}) &&
        !Region::FindWindow(completed, {2,{100,200}}) && !Region::FindWindow({}, a.hint),
        "never substitute a nearby, different-plane or untested window");
    auto alt=match(8,2,.80,1.,2);
    check(!RegionRecovery::Supported(a.fit,a.hint) && !RegionRecovery::Supported(b.fit,b.hint),
        "03: short-baseline features still cannot publish an absolute visual fix");
    Region region;
    auto feed=[&](int f, std::vector<Region::Window> windows,int epoch=1,int count=2,int image=0) {
        const auto at=t+f*150ms;
        return region.Observe(epoch,f,at,image ? image : f,at,at,windows,count);
    };
    check(!feed(1,{a,empty}).confirmed && !feed(1,{a,empty}).confirmed &&
        !feed(2,{b,empty},1,2,1).confirmed, "one image cannot confirm a new region");
    region={};
    auto first=feed(1,{a,empty});
    auto next=feed(2,{b,empty});
    check(first.scene==1 && !first.confirmed && next.confirmed && next.scene==1,
        "03: two aligned images give region evidence without using the SURF center");
    for(int i=0;i<9;++i) {
        region={};
        feed(1,{a,empty});
        auto changed=b;
        if(i==0) changed.fit.inlierCount=5;
        if(i==1) changed.fit.scaleWithinExpectedRange=false;
        if(i==2) changed.fit.mapCenter.x=106;
        if(i==3) { changed.fit.mapCenter.x+=14; changed.hint.mapCoordinate.x+=14; }
        if(i==4) changed.fit.inlierRatio=.4;
        if(i==5) changed.fit.rotationDegrees=15.;
        if(i==6) changed.fit.medianReprojectionError=2.;
        if(i==7) changed.fit.quality=VisualLocalizationQuality::Rejected;
        if(i==8) changed=a;
        check(!feed(2,{changed,empty}).confirmed,"weak or discontinuous votes cannot repair a teleport");
    }
    for(int i=0;i<5;++i) {
        region={};feed(1,{a,empty});
        auto result=feed(i==0?8:2,{b,i==1?alt:i==2?b:empty},i==3?2:1,i==4?3:2);
        check(!result.confirmed,"conflicting, duplicated, partial, stale or cross-generation windows must fail closed");
    }
    region={};
    feed(1,{a,empty});
    check(!feed(2,{b,alt}).scene && !feed(3,{b,empty}).confirmed,
        "ambiguity resets a previous observation");
    check(!Region::RawEligible(.89f,false,1) && !Region::RawEligible(.99f,true,1) &&
        !Region::RawEligible(.99f,false,2) && Region::RawEligible(.99f,false,1),
        "readout repair needs one unambiguous high-confidence raw candidate");
    check(!Region::CanTakeOver(b.fit), "one-sided terrain must not take over from OCR");
    auto good=match(14,3,.75,1.).fit;
    good.affineEstimated=true; good.quality=VisualLocalizationQuality::Strong;
    check(Region::CanTakeOver(good), "stable geometry can restore visual tracking");
    check(Region::CanMaintain(good) && !Region::CanMaintain(b.fit),
        "precision tracking cannot rely on the same weak fit that selected a scene");
    good.coveredQuadrants=2;
    check(!Region::CanTakeOver(good), "a cluster cannot take over even with high support");
    good.coveredQuadrants=3;good.inlierCount=8;
    check(!Region::CanTakeOver(good), "04: eight uncertain inliers do not interrupt readout");
}
