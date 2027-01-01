#include "RoutePlanningServiceTestHost.h"
#include "Runtime/MarkerElevation.h"
#include "Runtime/NavigationHeight.h"
#include "Runtime/DirectionMode.h"
#include "Runtime/AnchorMotion.h"
#include "Runtime/VisualPitch.h"
#ifdef IMAO_SPATIAL_PREVIEW
#include "Runtime/AnchorReadout.h"
#endif
#include "Coordinate/CameraHeading.h"
#include "ImguiDraw/Routes/DirectionGlyph.h"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <iostream>

using namespace DirectionHud;
using Q = MarkerElevation::Match;
static void Check(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}

static void CheckProjectionGeometry() {
    using Vision::ClientFov;
    for (auto size : {cv::Size(2560,1440), cv::Size(2560,1600), cv::Size(3440,1440), cv::Size(5120,1440)}) {
        for (double lens : {68.,74.,92.}) {
            CameraView camera{0,0,ClientFov(size,lens)};
            const double focal=1280/std::tan(lens*CV_PI/360);
            const auto mark=ProjectOffset(size.width,size.height,20,-60,0,camera,10.6);
            Check(mark && std::abs(mark->x-size.width*.5-20*focal/66.3)<.01 &&
                  std::abs(mark->y-size.height*.5+10*focal/66.3)<.01,"off-axis projection changed focal length");
        }
    }
    const auto wing=ProjectOffset(5120,1440,75,-60,0,{0,0,ClientFov({5120,1440},74)},.6);
    Check(wing && wing->x>3840,"visible anchor clipped to the tracking crop");
    Check(ClientFov({1024,768},74)==0,"invalid client generated an angle");
}

static void CheckDirectionModes() {
    Check(CurrentMode() == Mode::Off, "navigation cues opt in");
    struct Case { Mode mode; bool projection, withAnchor, withoutAnchor; };
    for (auto c : { Case{Mode::Off,false,false,false}, Case{Mode::Arrow,false,true,true},
                    Case{Mode::Anchor,true,false,false}, Case{Mode::Both,true,true,true},
                    Case{Mode::Hybrid,true,false,true} }) {
        SetMode(c.mode);
        Check(CurrentMode()==c.mode && UsesAnchor(c.mode)==c.projection &&
              ShowArrow(c.mode,true)==c.withAnchor && ShowArrow(c.mode,false)==c.withoutAnchor,
              "anchor and arrow visibility");
    }
    SetMode(Mode::Off);
}

static void CheckAnchorOnlyAcquisition() {
    using namespace std::chrono_literals;
    using Fix=NavigationHeight::Fix;
    const auto start=NavigationHeight::Clock::now();
    RouteContinuity track;
    AnchorPositionGuard guard;
    auto sample=[&](auto at,const char* target,int generation=1,int revision=4,int scene=8) {
        if (!track.Continues(target,generation,revision,scene,at)) guard={};
        return guard.Update(Fix{344,at,11659,-5076},at);
    };
    Check(!ShowArrow(Mode::Anchor,false) && !sample(start,"chest") &&
          sample(start+100ms,"chest"),"anchor-only confirms a second fix without a painted arrow");
    Check(!sample(start+200ms,"other") && sample(start+300ms,"other"),"new target reacquires");
    Check(!sample(start+400ms,"other",2) && !sample(start+500ms,"other",2,5) &&
          !sample(start+600ms,"other",2,5,9) && sample(start+700ms,"other",2,5,9),
          "location generation, resize and scene each reset acquisition");
    Check(!sample(start+1101ms,"other",2,5,9),"a real sample gap discards the fix");
}

static void CheckHeight() {
    using namespace std::chrono_literals;
    NavigationHeight h;
    const auto t = NavigationHeight::Clock::now();
    h.Observe(8,1,1,t,20,30,0,.97f);
    h.Observe(8,1,1,t,20,30,0,.97f);
    h.Observe(8,1,2,t+50ms,20,30,0,.4f);
    Check(!h.Read(8,1,t+50ms,20,30), "one frame or low score");
    h.Observe(8,1,3,t+80ms,20,30,0,.95f);
    Check(h.Read(8,1,t+100ms,20,30).value().z==0, "sea level");
    Check(!h.Read(8,2,t+100ms,20,30) && !h.Read(9,1,t+100ms,20,30) &&
          !h.Read(8,1,t+100ms,90,50) && !h.Read(8,1,t+700ms,20,30), "scene/teleport/expiry");
    h.Observe(8,1,4,t+160ms,20,30,-201,.97f);
    Check(!h.Read(8,1,t+190ms,20,30), "single bad sign or jump");
    h.Observe(8,1,5,t+240ms,20,30,-204,.97f);
    Check(h.Read(8,1,t+245ms,20,30).value().z==-204, "signed descent");
    ItemDatas item;
    item.itemId = "1584547955554992128";
    item.layer.stateId=8;
    item.layer.countryId=5;
    item.nameId="qzx_01";
    auto e=LookupMarkerElevation(item,{11452,-4959},1);
    Check(e.match==Q::Near && e.centimeters==35524, "surveyed chest");
    Check(!LookupMarkerElevation(item,{11452,-4958},1).Usable() &&
          !LookupMarkerElevation(item,{11452,-4959},2).Usable(), "moved or other gravity");
    item.layer.floorId="B1";
    Check(!LookupMarkerElevation(item,{11452,-4959},1).Usable(), "changed floor");
    item.layer.floorId.clear();
    item.layer.stopKind=StopKind::Free;
    Check(!LookupMarkerElevation(item,{11452,-4959},1).Usable(), "free identity");
}

static void CheckDirection() {
    const MarkerElevation z{0,Q::Near};
    Check(!Resolve(30,20,{},z,0), "unknown camera");
    Check(!Resolve(0,0,0,z,1), "arrived");
    auto vertical=Resolve(1,0,{},z,220).value();
    Check(vertical.verticalOnly && vertical.vertical==-1 && vertical.meters==220, "directly below");
    Check(Resolve(0,-40,0,z,-20)->vertical==1 && Resolve(0,-40,0,z,-20)->meters==20, "above");
    Check(Resolve(0,-40,0,{0,Q::Approximate},-20)->meters==0, "no false precision");
    Check(!Resolve(0,-40,0,{0,Q::Conflicting},-20)->vertical &&
          !Resolve(0,-40,0,{},100)->vertical && !Resolve(0,-40,0,z,{})->vertical, "horizontal fallback");
    Check(std::abs(Resolve(30,0,90,z,0)->yaw)<.001 &&
          std::abs(Resolve(0,30,90,z,0)->yaw-90*rad)<.001, "relative camera");
    Check(std::abs(Ease({179*rad},{-179*rad},.04).yaw)>178*rad,"shortest arc");
    {
        cv::Mat tile(246,246,CV_8UC3);
        for (int y=0;y<246;y++) for (int x=0;x<246;x++) {
            const double a=std::atan2(x+.5-246*.506,246*.509-y-.5)/rad;
            const auto v=static_cast<unsigned char>(50+(std::abs(std::remainder(a,180.))<32.5 ? 25 : 0));
            tile.at<cv::Vec3b>(y,x)={v,v,v};
        }
        const auto fan=CameraFan(tile);
        Check(!CameraHeading(tile) && !fan.unique && fan.peaks[1].score>=18 &&
            std::abs(std::remainder(fan.peaks[0].angle-fan.peaks[1].angle,360.))>170,
            "ambiguous fans must stay available only for temporal association");
    }
    for (int size : {124,185,246,370}) {
        cv::Mat tile(size,size,CV_8UC4,cv::Scalar(60,60,60,255));
        Check(!CameraHeading(tile), "flat tile");
        cv::circle(tile, {size/2,size/2}, size/12, {0,240,255,255}, -1);
        Check(!CameraHeading(tile), "no player-heading fallback");
        for (int angle=0;angle<360;angle+=7) {
            for(int y=0;y<size;y++) for(int x=0;x<size;x++) {
                const double a=std::atan2(x+.5-size*.506, size*.509-y-.5)/rad;
                const auto v=static_cast<unsigned char>(45+((x+y)%17)/3+
                    (std::abs(std::remainder(a-angle,360.))<32.5 ? 25 : 0));
                tile.at<cv::Vec4b>(y,x)={v,v,v,255};
            }
            cv::circle(tile, {size/3,size/4}, size/24, {220,230,255,255}, -1);
            auto heading = CameraHeading(tile);
            Check(heading && std::abs(std::remainder(*heading-angle,360.))<3,"camera fan");
        }
    }
}

static void CheckAnchorCadence() {
    using namespace std::chrono_literals;
    using Fix=NavigationHeight::Fix;
    const auto start=NavigationHeight::Clock::now();
    for (auto step:{150ms,240ms,267ms,283ms,300ms,350ms}) {
        AnchorPositionGuard guard;
        for (int i=0;i<12;++i) {
            auto at=start+step*i;
            Fix fix{344,at,11659,-5076};
            Check(bool(guard.Update(fix,at+30ms))==(i!=0),"slow OCR must acquire from distinct frames");
            if (i) {
                const auto held=guard.Update(fix,at+step+29ms);
                Check(held && held->at==at,"no stationary gaps or timestamp refresh");
            }
        }
        Check(!guard.Update({},start+step*11+401ms),"stationary evidence expires");
    }
    AnchorPositionGuard guard;
    Fix initial{344,start,11659,-5076};
    Check(!guard.Update(initial,start) && !guard.Update(initial,start+280ms),"duplicates cannot confirm");
    Check(!guard.Update(Fix{344,start+450ms,11659,-5076},start+450ms),"separated first readings");
    Check(guard.Update(Fix{344,start+720ms,11659,-5076},start+720ms).has_value(),"stationary pair");
    Check(!guard.Update(Fix{344,start+1000ms,11659,-5085},start+1000ms),"spike ends stationary hold");
    Check(guard.Update(Fix{344,start+1090ms,11662,-5076},start+1090ms).has_value() &&
          !guard.Update({},start+1291ms),"moving fixes keep the short timeout");
}

#ifdef IMAO_SPATIAL_PREVIEW
static void CheckIndependentReadout() {
    using namespace std::chrono_literals;
    using Clock=NavigationHeight::Clock;
    const auto start=Clock::now()-20s;
    AnchorContext key{42,7,3,8,"p","r","box"};
    AnchorReadout reader;
    CoordinateRecognitionRequest request;
    std::shared_ptr<AnchorTicket> work;
    const auto submit=[&](CoordinateRecognitionRequest r) {
        request=r;
        return work=std::make_shared<AnchorTicket>();
    };
    const auto tick=[&](int ms,int frame,int x=100) {
        return reader.Update(key,{double(x),-80},frame,start+1ms*ms,start+1ms*ms,{},submit);
    };
    const auto finish=[&](int x,float score=1.f,bool repaired=false,bool missing=false,bool blank=false) {
        CoordinateRecognitionResult r;
        r.sessionId=request.sessionId; r.uiGeneration=request.uiGeneration;
        r.frameId=request.frameId; r.requestId=request.requestId;
        r.capturedAt=request.capturedAt; r.completedAt=request.capturedAt+2ms;
        r.status=CoordinateRecognitionStatus::Ready;
        CoordinateCandidate c;
        c.x=x; c.y=-80; c.z=310; c.hasHeight=!missing; c.modelScore=score;
        if (repaired) c.correction="repaired";
        if (blank) r.status=CoordinateRecognitionStatus::NoCandidate;
        else r.candidates.push_back(c);
        work->Finish(std::move(r));
    };
    Check(!tick(0,1) && work && !request.deadlineScheduled,"preview submission");
    finish(100);
    Check(!tick(18,1) && !tick(99,2) && reader.Stats().submitted==1,"one observation and no early inference");
    Check(!tick(100,3),"await second observation");
    finish(102);
    auto fix=tick(117,3);
    Check(fix && fix->x==102 && fix->at==start+100ms,"direct delivery before SURF tick");
    Check(tick(200,3)->at==start+100ms && reader.Stats().submitted==2,"no duplicate capture");
    tick(210,4); finish(130);
    Check(tick(220,4)->at==start+100ms && reader.Stats().mismatch==1,"reject visual mismatch");
    tick(300,5); finish(104,.79f);
    tick(400,6); finish(105,1,true);
    tick(500,7); finish(106,1,false,true);
    Check(tick(600,8)->at==start+100ms && reader.Stats().invalid==3,"weak, corrected and XY-only do not renew");
    Check(!tick(701,9) && reader.Stats().submitted==7,"bounded in-flight and stale fix");
    auto old=work;
    key.target="next";
    Check(!tick(710,10) && work!=old,"target switch cancels pending");
    old->Finish({});
    finish(100);
    Check(!tick(725,10),"old target cannot confirm");
    ++key.geometry;
    tick(730,11); finish(101);
    Check(!tick(740,11),"geometry reset");
    ++key.session;
    tick(760,12); finish(101);
    Check(!tick(780,12),"session reset");
    ++key.generation;
    tick(800,13); finish(101);
    Check(!tick(820,13),"generation reset");
    ++key.scene;
    tick(850,14); finish(101);
    Check(!tick(860,14),"scene reset");
    tick(950,15); finish(102);
    Check(!tick(1351,16) && reader.Stats().late==1,"slow result not used");
    reader.Stop();
    Check(!anchorReadoutSession.load() && !reader.Active(),"pause releases low-rate readout");

    // 60 Hz presentation, 30 Hz capture and a 4 Hz visual reference.
    // Include motion at 26 m/s, an OCR blank and a stale delivery.
    AnchorReadout moving;
    AnchorPositionGuard guard;
    int visible=0, repeats=0;
    for (int i=0;i<600;++i) {
        auto t=start+std::chrono::microseconds(1000000LL*i/60);
        auto capture=start+std::chrono::microseconds(1000000LL*(i/2)/30);
        auto x=100+int(26.*(i/2)/30);
        auto sample=moving.Update(key,{100.+int(26.*(i/15)/4),-80},1+i/2,capture,t,{},submit);
        if (work && !work->ready.load()) {
            if (i==150) finish(x,1.f,false,false,true);
            else if (i==300) { request.capturedAt-=1s; finish(x); }
            else finish(x);
        }
        if (auto value=guard.Update(sample,t)) {
            ++visible;
            AnchorDrawTrace trace;
            trace.at=t; trace.used=value->at; trace.reason=AnchorDrawTrace::Visible;
            moving.Draw(trace);
            if (i%2==0) ++repeats;
        }
    }
    const auto& stats=moving.Stats();
    Check(stats.submitted==100 && stats.captures==300 && stats.done==100 && stats.drawnNew>=94 &&
          stats.invalid==1 && stats.late==1 &&
          stats.repeated>=unsigned(repeats) && visible>=560,"independent ten hertz and continuity under motion");
    std::cout<<"10 Hz moving replay: "<<moving.Report(start+10s)<<'\n';
    moving.Stop();
    AnchorReadout busy;
    const auto denied=[](CoordinateRecognitionRequest) { return std::shared_ptr<AnchorTicket>{}; };
    Check(!busy.Update(key,{100,-80},1,start,start,{},denied) && busy.Stats().busy==1,"yield while busy");
    NavigationHeight::Fix direct{310,start+1ms,100,-80};
    auto reused=busy.Update(key,{100,-80},2,start+1ms,start+10ms,direct,submit);
    Check(reused && reused->at==direct.at && !busy.Stats().submitted,"reuse a verified ordinary readout");
    busy.Update(key,{100,-80},3,start+120ms,start+120ms,{},submit);
    auto slow=work;
    busy.Update(key,{100,-80},4,start+521ms,start+521ms,{},submit);
    Check(busy.Stats().timedOut==1 && slow!=work && request.frameId==4,"timeout drops old crop and retries latest");
    busy.Stop();
    Check(!tick(1800,31),"resume starts unconfirmed");
    finish(100);
    tick(1900,32); finish(101);
    Check(tick(1910,32).has_value(),"resume with two new samples");
    tick(2000,33); finish(151);
    tick(2100,34); finish(151);
    Check(tick(2110,34)->at==start+1900ms,"two identical bad digits must still pass visual check");
}
#endif

static void CheckRegisteredMotion() {
    using namespace std::chrono_literals;
    using Fix=NavigationHeight::Fix;
    const auto t=NavigationHeight::Clock::now();
    for (const auto cadence:{240ms,270ms,300ms,333ms}) {
        AnchorMotion motion;
        AnchorPositionGuard guard;
        int gaps=0;
        for (int frame=0;frame<660;++frame) {
            const auto elapsed=frame*16667us;
            if (elapsed<60ms) continue;
            const auto fixAt=((elapsed-60ms)/cadence)*cadence;
            const auto capture=(frame/2)*33334us;
            const double x=fixAt.count()*.008;
            Fix raw{210,t+fixAt,12000+x,-4800-x*.5};
            const auto checked=guard.Update(raw,t+elapsed);
            if (!checked && elapsed>1s) ++gaps;
            const double distance=capture.count()*.000008;
            const auto posed=motion.Update(raw,checked,t+capture,t+elapsed,60-distance,17+distance*.5,true);
            if (elapsed>1s) {
                Check(posed && posed->at==raw.at && posed->z==210,"registered walk covers OCR interval without retiming");
                Check(std::abs(posed->x-12000-distance)<.2 && std::abs(posed->y+4800+distance*.5)<.1,
                      "map motion has the right sign and no accumulated drift");
            }
        }
        Check(gaps>0,"raw OCR alone must reproduce moving gaps");
    }
    AnchorMotion motion;
    Fix a{10,t,0,0}, b{11,t+270ms,1,0};
    motion.Update(a,a,t,t,8,8,true);
    motion.Update(b,b,t+270ms,t+270ms,7,8,true);
    for (int i=1;i<=4;i++) motion.Update(b,b,t+270ms+i*50ms,t+270ms+i*50ms,7-.2*i,8,true);
    Check(motion.Update(b,{},t+520ms,t+520ms,6,8,true).has_value(),"measured motion covers a moving gap");
    Check(!motion.Update({}, {}, t+530ms,t+530ms,6,8,true),"absent reading");
    Check(!motion.Update(Fix{45,t+480ms,1,0},{},t+540ms,t+540ms,6,8,true),"rejected Z spike");
    Check(!motion.Update(b,{},t+550ms,t+550ms,60,8,true),"position jump");
    Check(!motion.Update(b,{},t+570ms,t+570ms,60,8,false),"unregistered transform");
    Check(!motion.Update(b,{},t+590ms,t+720ms,60,8,true),"expired capture");
    Check(!motion.Update(b,{},t+720ms,t+720ms,60,8,true),"expired OCR");
}

static void CheckStabilizer() {
    using namespace std::chrono_literals;
    const auto t=NavigationHeight::Clock::now();
    for (double scale:{.5,1.,1.5}) {
        AnchorStabilizer filter;
        auto advance=[&](int index,double x) {
            return filter.Update(x*scale,t+index*16667us,scale)/scale;
        };
        Check(advance(0,1000)==1000,"settle on first measurement");
        for(int i=1;i<60;++i) {
            const double x=advance(i,(i/2)%2 ? 1035 : 965);
            Check(std::abs(x-1000)<16,"reject alternating horizontal corrections");
        }
        Check(advance(70,1000)==1000,"expired filter forgets old momentum");
        double pos=0;
        for(int i=71;i<=90;++i) {
            const double target=1000+(i-70)*20;
            pos=advance(i,target);
            Check(pos<=target && pos>=target-85,"track a sustained pan");
        }
        for(int i=91;i<=112;++i) {
            const double stopped=advance(i,1400);
            Check(stopped>=pos && stopped<=1400,"brake without overshoot");
            pos=stopped;
        }
        Check(pos>1399 && advance(113,1200)<pos,"reverse without coasting");
        Check(advance(114,2100)==2100,"large discontinuity resets horizontal filter");
    }
}

static void CheckLead() {
    using namespace std::chrono_literals;
    AnchorLead lead;
    const auto t=NavigationHeight::Clock::now();
    const AnchorAlignment bridge{t,t+65ms,0.,0.,0.,.25,t,1.5};
    const auto held = bridge.ForHeading(t);
    Check(held.yaw==1.75 && held.ForHeading(t).yaw==1.75,"bridge a held compass exactly once");
    Check(bridge.ForHeading(t+33ms).yaw==.25 && bridge.ForHeading(t+99ms).yaw==.25 &&
          bridge.ForHeading(t-33ms).yaw==.25,"never add old optical yaw to a different compass sample");
    Check(lead.Update(400,t,t,1)==400,"initial position");
    const auto first=lead.Update(430,t+33ms,t+40ms,1);
    const auto middle=lead.Update(430,t+33ms,t+56ms,1);
    Check(first>430 && middle>first && middle<=525,"intermediate presentation");
    Check(lead.Update(410,t+66ms,t+72ms,1)==410,"brake at reversal");
    lead.Update(380,t+99ms,t+103ms,1);
    Check(lead.Update(380,t+132ms,t+140ms,1)==380,"stop without coasting");
    Check(lead.Update(1000,t+166ms,t+175ms,1)==1000,"no lead on discontinuity");
    Check(lead.Update(1040,t+300ms,t+310ms,1)==1040,"reset after gap");
    Check(lead.Update(1080,t+333ms,t+490ms,1)==1080,"no stale lead");
    AnchorPacing pacing;
    Check(!pacing.Fast(false,t,t+4ms) && pacing.Fast(true,t,t+5ms),"only visible anchors request fast rendering");
    pacing.Fast(true,t+30ms,t+54ms);
    pacing.Fast(true,t+60ms,t+84ms);
    Check(!pacing.Fast(true,t+90ms,t+114ms) && !pacing.Fast(true,t+1s,t+1005ms) &&
          pacing.Fast(true,t+3s,t+3005ms),"pressure backs off and recovers");
    Check(!pacing.Fast(true,t+4s,t+4160ms),"single hitch immediately backs off");
}

static void CheckForwardTravel() {
    using namespace std::chrono_literals;
    using Fix=NavigationHeight::Fix;
    const auto t=NavigationHeight::Clock::now();
    const CameraView view{-4,0,74};
    AnchorPositionGuard guard;
    for (int i=0;i<3;++i) {
        Fix f{20,t+i*100ms,5.*i,100};
        Check(!guard.Update(f,f.at,view,90) && !guard.Update(f,f.at+10ms,view,90),
              "duplicates and three samples cannot establish fast travel");
    }
    const Fix fresh{20,t+300ms,15,100};
    const auto next=guard.Update(fresh,t+320ms,view,90);
    Check(guard.ForwardOnly(next),"a fast-only reading cannot seed walking interpolation");
    Check(next && next->at==fresh.at && next->x==15 && next->y==100,
          "continuous 50 m/s without a vehicle instrument, no extrapolation");
    Check(!guard.Update(fresh,t+330ms,view,180) && !guard.Update(fresh,t+340ms,{},90) &&
          !guard.Update(fresh,t+350ms,view) && !guard.Update(fresh,t+360ms,view,NAN),
          "fast travel requires live corroboration and cannot seed ordinary trust");
    for (const Fix bad : {Fix{20,t+400ms,28,100},Fix{20,t+400ms,20,105},
                          Fix{35,t+400ms,20,100},Fix{20,t+620ms,31,100}}) {
        auto copy=guard;
        Check(!copy.Update(bad,bad.at,view,90),"no forward bridge for spikes, turns, height jumps or gaps");
    }
    Check(!guard.Update(fresh,t+501ms,view,90),"travel cannot refresh the observation");
    AnchorPositionGuard mixed;
    for (int i=0;i<4;++i) {
        const Fix f{20,t+i*100ms,i<3 ? 4.*i : 13.,100};
        const auto measured=mixed.Update(f,f.at,view,90);
        if (i>0) Check(measured && measured->at==f.at && mixed.ForwardOnly(measured)==(i==3),
                       "ordinary samples keep their independent path");
    }
    Check(!mixed.Update({},t+301ms,view,180),"no fallback to an older position after fast travel");
    ForwardTravel turn;
    for(int i=0;i<4;++i) {
        const Fix f{20,t+i*100ms,20.,100.-5*i};
        Check(turn.Matches(f,f.at,359)==(i==3),"camera heading wraps at north");
    }
}

static void CheckFlightContinuation() {
    using namespace std::chrono_literals;
    const auto t=NavigationHeight::Clock::now();
    const CameraView flight{-4,0,94,32,0};
    AnchorPositionGuard guard;
    Check(!guard.Update(NavigationHeight::Fix{340,t,0,0},t,flight),"flight needs confirmation");
    Check(guard.Update(NavigationHeight::Fix{340,t+100ms,3,0},t+100ms).has_value(),"flight base");
    auto ground=guard;
    const NavigationHeight::Fix next{340,t+300ms,10,0};
    const auto held=ground.Update(next,t+300ms);
    Check(held && held->at==t+100ms,"ordinary position bound unchanged");
    const auto fresh=guard.Update(next,t+300ms,flight);
    Check(fresh && fresh->at==next.at && fresh->x==10,"aligned fast step at original time");
    auto wrong=guard;
    Check(!wrong.Update(NavigationHeight::Fix{340,t+550ms,10,8},t+550ms,flight),
          "sideways spike cannot borrow flight speed");
    Check(!guard.Update(NavigationHeight::Fix{360,t+550ms,18,0},t+550ms,flight),
          "flight keeps height limit and expiry");
    Check(!guard.Update(NavigationHeight::Fix{340,t+800ms,26,0},t+800ms,flight),
          "no speed bridge across a capture gap");
    const auto project=[](double north,double offset) {
        return ProjectOffset(2560,1440,0,-north,0,{0,0,86,0,0,offset},.6);
    };
    const auto center=project(25,0),nearPoint=project(25,1.15),farPoint=project(80,1.15);
    Check(center && nearPoint && farPoint && center->x==1280. &&
          nearPoint->x>farPoint->x && farPoint->x>center->x && nearPoint->y==center->y &&
          !project(-4,1.15) && !project(10,NAN),"lateral flight offset obeys perspective and visibility");
}

static void CheckWalkingAnchor() {
    using namespace std::chrono_literals;
    const auto t=NavigationHeight::Clock::now();
    AnchorPositionGuard guard;
    auto observe=[&](int ms,double x,double y,int z=344) {
        const auto at=t+std::chrono::milliseconds(ms);
        return guard.Update(NavigationHeight::Fix{z,at,x,y},at);
    };
    Check(!observe(0,1658,-5089) && !observe(50,11658,-5089) && !observe(50,11658,-5089),
          "unconfirmed or duplicate position");
    Check(observe(100,11659,-5089).has_value(),"confirmed walking position");
    auto spike=observe(160,11660,-5080);
    Check(spike && spike->y==-5089 && spike->at==t+100ms,"reject single digit OCR spike");
    auto next=observe(210,11660,-5090);
    Check(next && next->at==t+210ms,"reacquire without trusting spike");
    auto high=observe(280,11660,-5090,354);
    Check(high && high->z==344 && !observe(430,11660,-5090,365),
          "height spike cannot extend hold");
    Check(!observe(1000,11690,-5068) && observe(1050,11690,-5068),"reconfirm after gap");
    const auto narrow=ProjectOffset(2560,1440,12,-42,0,{-7.5,0,68},-3);
    const auto wide=ProjectOffset(2560,1440,12,-42,0,{-7.5,0,74},-3);
    Check(narrow && wide && narrow->x>wide->x && wide->x>1280 &&
          !ProjectOffset(2560,1440,12,-42,0,{-7.5,0,NAN},-3),"calibrated focal length");
}

static void CheckAnchor() {
    using namespace std::chrono_literals;
    const auto t=PitchEstimate::Clock::now();
    PitchEstimate pitch;
    Check(!pitch.Settling(t) && pitch.Travel()==0,"automatic search starts without a reset");
    pitch.Wheel(120);
    Check(pitch.Travel()>0 && !pitch.Read(t),"zoom available during automatic search");
    pitch.Forget();
    pitch.Move(t,-346);
    Check(!pitch.Read(t),"no camera reference until recenter");
    pitch.Recenter(t);
    Check(pitch.Settling(t+1500ms) && !pitch.Settling(t+1600ms),"manual reset pause for automatic search");
    pitch.Move(t+80ms,40);
    Check(!pitch.Read(t+1s) && pitch.Read(t+2s)==-10.,"recenter delay");
    pitch.Move(t+3s,-346);
    Check(std::abs(pitch.Read(t+3s).value()-6.1236)<.001,"slow look up");
    pitch.Move(t+4s,316);
    Check(std::abs(pitch.Read(t+4s).value()+8.602)<.001,"look down");
    pitch.Recenter(t+5s);
    Check(!pitch.Read(t+6s) && pitch.Read(t+7s)==-10.,"clear drift");
    pitch.Move(t+7s,-2500);
    Check(!pitch.Read(t+7s),"stop integrating at extremes");
    pitch.Recenter(t+8s);
    pitch.Forget();
    Check(!pitch.Read(t+11s),"camera invalidated");
    const MarkerElevation level{10060,Q::Near};
    for (auto sz : {cv::Size(1280,720),cv::Size(2560,1440),cv::Size(2560,1600),cv::Size(3440,1440)}) {
        const int w=sz.width,h=sz.height;
        auto project=[&](double east,double south,double heading,double tilt,int z=100) {
            return ProjectAnchor(w,h,east,south,heading,tilt,level,z);
        };
        auto center=project(0,-60,0,0).value();
        Check(std::abs(center.x-w*.5)<.01 && std::abs(center.y-h*.5)<.01 && center.distance==60,"anchor center");
        Check(project(60,0,90,0)->x==w*.5,"east face");
        Check(project(0,-60,359,0)->x>center.x && project(0,-60,1,0)->x<center.x,"cross north");
        Check(project(0,-60,0,10)->y>center.y && project(0,-60,0,-10)->y<center.y,"pan up and down");
        Check(project(0,-60,0,0,97)->y<center.y && project(0,-60,0,0,103)->y>center.y,"same XY different Z");
        Check(!project(0,60,0,0) && !project(60,-60,0,0) && !project(0,-60,0,55),"outside viewport");
        Check(!project(0,-1,0,0) && !project(0,-60,NAN,0),"near or invalid");
        Check(!ProjectAnchor(w,h,0,-60,0,0,level,{}) &&
              !ProjectAnchor(w,h,0,-60,0,0,{0,Q::Conflicting},100),"no height evidence");
    }
}

static void CheckChestAnchorRange() {
    ItemDatas chest;
    chest.itemId="1584691667194953728";
    chest.nameId="qzx_01";
    chest.layer.stateId=8;
    chest.layer.countryId=5;
    const Coordinate catalogue{12665.79,-5769.77};
    const auto height=LookupMarkerElevation(chest,catalogue,1);
    const auto site=LookupAnchorPosition(chest.itemId,height);
    Check(height.match==Q::Near && site && std::abs(site->x-12669.45)<.00001 &&
          std::abs(site->y+5771.85)<.00001 && site->z==382,
          "unique chest at 4.21 m must use the entity XYZ");
    const auto now=NavigationHeight::Clock::now();
    const NavigationHeight::Fix player{170,now,12846,-5673};
    const CameraView camera{46,0,74};
    const auto projected=ProjectWorldAnchor(2560,1440,-61.76,camera,chest.itemId,height,player,now);
    const auto expected=ProjectOffset(2560,1440,12669.45-player.x,-5771.85-player.y,-61.76,camera,382-player.z);
    Check(projected && expected && std::abs(projected->x-expected->x)<.001 &&
          std::abs(projected->y-expected->y)<.001 && projected->distance==expected->distance,
          "chest projection and distance use the entity position");
    chest.nameId="qzx_02";
    Check(!LookupAnchorPosition(chest.itemId,LookupMarkerElevation(chest,catalogue,1)),
          "a change of chest quality invalidates the match");

    ItemDatas tide;
    tide.itemId="1252374567508955136";
    tide.nameId="cx_01";
    tide.layer.stateId=8;
    tide.layer.countryId=1;
    const auto other=LookupMarkerElevation(tide,{-226.6005,1652.2778},1);
    Check(other.match==Q::Approximate && !LookupAnchorPosition(tide.itemId,other),
          "the extended chest radius does not apply to tidal heritages");
}

static void CheckSpatialXYZ() {
    using namespace std::chrono_literals;
    const auto t=PitchEstimate::Clock::now();
    PitchEstimate input;
    input.Wheel(-120);
    Check(!input.View(t),"wheel alone must not establish pitch");
    input.Recenter(t);
    Check(!input.View(t+300ms),"recenter still settling");
    const auto pulled=input.View(t+2s).value();
    input.Wheel(60);
    input.Wheel(60);
    input.Wheel(22*120);
    const auto middle=input.View(t+2s).value();
    Check(pulled.travel==0 && std::abs(middle.travel-23./45)<1e-8,"signed partial wheel");
    input.Recenter(t+3s);
    Check(input.View(t+5s)->travel==middle.travel,"recenter must keep current zoom");
    input.Wheel(25000);
    const auto close=input.View(t+5s).value();
    Check(close.travel==1 && std::abs(close.Arm()-.7)<.001 && close.Lift()>middle.Lift(),"near limit");
    input.Wheel(-120);
    Check(std::abs(input.View(t+5s)->travel-44./45)<1e-8,"reverse immediately after saturation");
    input.Forget();
    Check(!input.View(t+6s),"no camera after losing foreground");
    input.Recenter(t+7s);
    Check(input.View(t+9s)->travel==0,"new reference must not inherit previous zoom");

    ItemDatas item;
    item.itemId="1584545105550589952";
    item.layer.stateId=8;
    item.layer.countryId=5;
    item.nameId="qzx_01";
    const auto height=LookupMarkerElevation(item,{11687,-5083},1);
    Check(!LookupAnchorPosition(item.itemId,LookupMarkerElevation(item,{11687,-5082},1)) &&
          !LookupAnchorPosition(item.itemId,{height.centimeters,Q::Approximate}) &&
          !LookupAnchorPosition(item.itemId,{height.centimeters+1,Q::Near}) &&
          !LookupAnchorPosition(item.itemId+"3",height),"reject unverified XYZ");
#ifdef IMAO_SPATIAL_PREVIEW
    const auto world=LookupAnchorPosition(item.itemId,height);
    Check(world && std::abs(world->x-11687.81375)<.00001 &&
          std::abs(world->y+5083.09156)<.00001 && std::abs(world->z-340.62551)<.00001,"raw entity XYZ");
    NavigationHeight ocr;
    ocr.Observe(1,2,100,t,11676,-5083,342,.99f);
    ocr.Observe(1,2,101,t+150ms,11677,-5083,342,.99f);
    const auto fix=ocr.Read(1,2,t+190ms,11675,-5085);
    Check(fix && fix->x==11677 && fix->y==-5083 && fix->z==342,"one OCR frame, not minimap coordinates");
    auto aim=[&](CameraView view) {
        return ProjectWorldAnchor(2560,1440,73.43,view,item.itemId,height,fix,t+200ms).value();
    };
    const auto a=aim(pulled),b=aim(middle),c=aim(close);
    auto orbit=pulled;
    orbit.pivot=AnchorPivot::Orbit;
    const auto expected=aim(orbit);
    orbit.adjustment={fix->at-100ms,t+160ms,2.,1.,-.75,1.};
    const auto newer=aim(orbit);
    Check(newer.x==expected.x && newer.y==expected.y && newer.distance==expected.distance &&
          std::abs(newer.y-a.y)>10,"new OCR keeps orbit geometry, rejects the old motion");
    orbit.adjustment.sample=fix->at;
    Check(std::abs(aim(orbit).x-expected.x)>1,"a matching fix still uses measured motion");
    const auto cell=orbit.adjustment.Resolve(AnchorPivot::Orbit,-7449,-271,t+180ms,t+200ms);
    const auto zero=orbit.adjustment.Resolve(AnchorPivot::Orbit,0,1.25,t+180ms,t+200ms);
    const auto powered=orbit.adjustment.Resolve(AnchorPivot::Powered,2,-1,t+180ms,t+200ms);
    Check(cell.east==-.45 && cell.south==-.45 && cell.up==-.4 && !cell.yaw &&
          !zero.east && !zero.south && powered.east==.45 && powered.south==-.45 && !powered.up,
          "centering uses current signed integer coordinates and current pivot");
    auto moved=*fix;
    moved.x+=.2;
    orbit.adjustment={};
    const auto fractional=ProjectWorldAnchor(2560,1440,73.43,orbit,item.itemId,height,moved,t+200ms,fix);
    const auto actual=ProjectOffset(2560,1440,world->x-moved.x-.45,world->y-moved.y+.45,73.43,orbit,
                                    world->z-moved.z+.4);
    Check(fractional && actual && fractional->x==actual->x && fractional->y==actual->y,
          "interpolating a readout cannot toggle its cell correction");
    Check(std::abs(a.x-1620)<8 && std::abs(b.x-1690)<8 && std::abs(c.x-1785)<8,
          "surveyed chest projection at far, 23 notches and near");
    Check(a.distance==11 && b.distance==11 && c.distance==11 && a.y<b.y && b.y<c.y &&
          a.y>710 && c.y<790,"zoom moves the dot, not the distance");
    Check(!ProjectWorldAnchor(2560,1440,73.43,close,item.itemId,height,fix,t+800ms) &&
          !ProjectWorldAnchor(2560,1440,73.43,close,item.itemId,height,{},t+200ms) &&
          !ProjectWorldAnchor(2560,1440,73.43,{-10,NAN},item.itemId,height,fix,t+200ms),"stale or incomplete pose");
    std::cout<<"XYZ projected dots: "<<a.x<<","<<a.y<<" "<<b.x<<","<<b.y<<" "<<c.x<<","<<c.y<<'\n';
#else
    Check(!LookupAnchorPosition(item.itemId,height),"preview disabled");
#endif
}

static void Catalog(const std::filesystem::path& root) {
    int total=0, matched=0, usable=0, nearCount=0, chest=0, chestMatched=0, chestUsable=0;
    int anchors=0, chestAnchors=0;
    for (int scene : Scene::sceneIds) {
        std::ifstream in(root/("itemsData_"+Scene::SceneIdToName(scene)+".json"));
        Check(in.good(),"missing scene");
        MarkerCatalog::Json labels;
        auto catalog=MarkerCatalog::Read(in,scene,Scene::Find(scene)->kuroStateId,labels,LookupMarkerElevation);
        for(const auto& group : catalog->groups) for(const auto& item : group.items.itemsDatas) {
            const auto e = item.elevation;
            ++total;
            matched += e.match != Q::Missing;
            usable += e.Usable();
            nearCount += e.match == Q::Near;
            const auto xyz=LookupAnchorPosition(item.itemId,e);
            anchors+=xyz.has_value();
#ifdef IMAO_SPATIAL_PREVIEW
            Check(xyz.has_value()==(e.match==Q::Near),"spatial coverage differs from verified matches");
#endif
            if (item.nameId.starts_with("qzx_") || item.nameId.starts_with("cx_")) {
                chestAnchors+=xyz.has_value();
                ++chest;
                chestMatched += e.match!=Q::Missing;
                chestUsable += e.Usable();
            }
        }
    }
    std::cout<<"points="<<total<<" matched="<<matched<<" usable="<<usable<<" near="<<nearCount
        <<" chests+tides="<<chest<<" matched="<<chestMatched<<" usable="<<chestUsable<<'\n';
    std::cout<<"entities="<<anchors<<" chest+tide entities="<<chestAnchors<<'\n';
}

// Optional offline preview on local gameplay frames. No fixture or personal screenshot is bundled.
struct Raster {
    cv::Mat image;
    static cv::Scalar Color(unsigned rgb) {
        return {double(rgb&255),double((rgb>>8)&255),double(rgb>>16)};
    }
    static cv::Point Pos(Point a) { return {cvRound(a.x*16),cvRound(a.y*16)}; }
    void Line(Point a, Point b,unsigned color,int,float width) {
        cv::line(image,Pos(a),Pos(b),Color(color),cvRound(width),cv::LINE_AA,4);
    }
    void Triangle(Point a, Point b, Point c,unsigned color,int) {
        const cv::Point pts[]{Pos(a),Pos(b),Pos(c)};
        cv::fillConvexPoly(image,pts,3,Color(color),cv::LINE_AA,4);
    }
    float LabelWidth(int meters,float s) const {
        return float(cv::getTextSize(std::to_string(meters)+"m",cv::FONT_HERSHEY_SIMPLEX,.5*s,1,nullptr).width);
    }
    void Label(Point at,int meters,float s,unsigned color,unsigned outline) {
        auto label=std::to_string(meters)+"m";
        const double scale=.5*s;
        int baseline=0;
        auto extent=cv::getTextSize(label,cv::FONT_HERSHEY_SIMPLEX,scale,1,&baseline);
        const cv::Point pos(cvRound(at.x-extent.width/2.),cvRound(at.y+extent.height/2.));
        for(int i : {3,1}) cv::putText(image,label,pos,cv::FONT_HERSHEY_SIMPLEX,scale,
            Color(i==3 ? outline : color),i,cv::LINE_AA);
    }
};

static void PreviewAnchor(const std::string& root, const std::string& path, int index) {
    auto img=cv::imread(path);
    Check(!img.empty(),"missing anchor background");
    const auto observed=CameraHeading(img(hud::MapBox(img.size(),hud::kMinimap)));
    Check(observed.has_value(),"missing minimap fan");
    const auto layout=Place(img.cols,img.rows);
    const double bearing=(*observed+(index%2 ? -10 : 10))*rad;
    const double east=60*std::sin(bearing), south=-60*std::cos(bearing);
    const MarkerElevation point{(index%3-1)*900,Q::Near};
    Raster field{img.clone()};
    const auto anchor=ProjectAnchor(img.cols,img.rows,east,south,*observed,-10,point,0);
    Check(anchor.has_value(),"visible preview");
    PaintAnchor(field,*anchor,layout.scale);
    Check(cv::imwrite(root+"/field"+std::to_string(index)+".png",field.image),"write anchor");
    cv::resize(field.image,field.image,{1280,720},0,0,cv::INTER_AREA);
    Check(cv::imwrite(root+"/small"+std::to_string(index)+".png",field.image),"write scaled anchor");
    cv::Mat grid(3*160,5*200,img.type());
    for (int i=0;i<15;++i) {
        const int x=(i%5+1)*img.cols/6, y=(i/5+1)*img.rows/4;
        Raster crop{img(cv::Rect(x-100,y-80,200,160)).clone()};
        PaintAnchor(crop,{100,107,i%3==0 ? 8 : i%3==1 ? 72 : 1234},layout.scale);
        crop.image.copyTo(grid(cv::Rect(i%5*200,i/5*160,200,160)));
    }
    Check(cv::imwrite(root+"/detail"+std::to_string(index)+".png",grid),"write anchor sizes");
}
static void Preview(const std::string& root, const std::string& path, int index) {
    auto img=cv::imread(path);
    Check(!img.empty(),"missing gameplay image");
    std::cout<<"frame "<<index<<" camera";
    for(int width : {1280,1920,2560}) {
        cv::Mat resized;
        cv::resize(img,resized,{width,cvRound(img.rows*double(width)/img.cols)},0,0,cv::INTER_AREA);
        auto found=CameraHeading(resized(hud::MapBox(resized.size(),hud::kMinimap)));
        std::cout<<" "<<width<<"="<<found.value_or(-1);
    }
    std::cout<<'\n';
    auto layout=Place(img.cols,img.rows);
    const int w=220,h=210;
    cv::Mat grid(h*3,w*5,img.type());
    for(int i=0;i<15;++i) {
        const double yaw = (i%5)*45*rad;
        const double range = i==14?1:32;
        auto cue=Resolve(range*std::sin(yaw),-range*std::cos(yaw),0,{(1-i/5)*3700,Q::Near},0).value();
        const cv::Rect roi(int(layout.center.x)-w/2,int(layout.center.y)-h/2,w,h);
        Raster raster{img(roi).clone()};
        Paint(raster,{{w/2.f,h/2.f},layout.scale},cue);
        raster.image.copyTo(grid(cv::Rect((i%5)*w,(i/5)*h,w,h)));
    }
    Raster frame{img.clone()};
    const double yaw = (index*80+25)*rad;
    auto cue=Resolve(45*std::sin(yaw),-45*std::cos(yaw),0,{(1-index)*5100,Q::Near},0).value();
    if (index<2) {
        // Recreate the two reciprocal views from the field survey.
        const auto camera = CameraHeading(img(hud::MapBox(img.size(),hud::kMinimap)));
        const auto surveyed = index==0 ? Resolve(5,63,camera,{12160,Q::Near},356)
                                       : Resolve(-4,-64,camera,{35524,Q::Near},123);
        if (surveyed) cue = *surveyed;
    }
    Paint(frame,layout,cue);
    cv::resize(frame.image,frame.image,{1440,cvRound(img.rows*1440./img.cols)},0,0,cv::INTER_AREA);
    Check(cv::imwrite(root+"/grid"+std::to_string(index)+".png",grid) &&
        cv::imwrite(root+"/view"+std::to_string(index)+".png",frame.image),"save previews");
}
int main(int argc,char** argv) try {
    CheckProjectionGeometry();
    CheckDirectionModes();
    CheckAnchorOnlyAcquisition();
    CheckHeight();
    CheckDirection();
    CheckAnchor();
    CheckWalkingAnchor();
    CheckFlightContinuation();
    CheckForwardTravel();
    CheckRegisteredMotion();
    CheckLead();
    CheckStabilizer();
    CheckAnchorCadence();
#ifdef IMAO_SPATIAL_PREVIEW
    CheckIndependentReadout();
#endif
    CheckSpatialXYZ();
    CheckChestAnchorRange();
    if (argc>=4 && std::string(argv[1])=="--anchor")
        for(int i=3;i<argc;++i) PreviewAnchor(argv[2],argv[i],i-3);
    if (argc==3 && std::string(argv[1])=="--catalog") Catalog(argv[2]);
    if (argc>=4 && std::string(argv[1])=="--render")
        for(int i=3;i<argc;++i) Preview(argv[2],argv[i],i-3);
    std::cout<<"Direction tests passed\n";
    return 0;
} catch(const std::exception& e) {
    std::cerr<<"FAIL "<<e.what()<<'\n';
    return 1;
}
