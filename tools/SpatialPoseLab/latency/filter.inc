// Each output is immutable after this call. The bounded history only
// re-integrates attitude, never rewrites an already presented frame.
struct Bundle {
    Measurement s;
    int shortAt, turnAt, liftAt;
    bool spatial=false, repeat=false;
    Attitude before;
};
struct Report {
    double prior=-999,age=-1,flowAge=-1,headingAge=-1,delta=-999;
    int reason=0;
};
struct Filter {
    std::deque<Bundle> series;
    int index=-1;
    Attitude state;
    DirectionHud::AnchorPositionGuard guard;
    int mode;
    explicit Filter(int m):mode(m){}
    static int due(int idx,int frames) { return frames<0 || frames>7 ? idx+1000 : idx+frames; }
    Report apply(const Bundle& e) {
        const auto& m=e.s;
        const auto at=m.at,measured=m.measured;
        const auto& player=m.player;
        auto spin=m.raw;
        if(e.shortAt<=index)spin.tilt=m.tilt;
        const auto& vel=m.vel;
        const double speed=std::hypot(vel[0],vel[1]);
        const auto& optics=m.optics;
        // PROPAGATION
        if(m.orbit!=-999 && (state.confirmed==Time{} || std::abs(m.orbit-state.pitch)<5))
            state.accept(at,m.orbit,.28,.65);
        if(m.correct)state.correct(at,m.heading,vel,optics,m.fit);
        if(speed<4 && std::abs(vel[2])>6 && optics.depression==0 && at-state.manual>2s &&
           (state.turns.empty()||at-state.turns.back().at>250ms))state.confirmed={};

        Report log{state.pitch,state.confirmed==Time{}?-1.:elapsed(at,state.confirmed),
                   elapsed(at,state.lastFlow),elapsed(at,state.headingAt)};
        // A weak central estimate cannot immediately confirm an orbit while
        // moving. Wait for fresh post-turn flow and a new compass sample.
        if(state.pendingAt!=Time{}) {
            const bool clean=at-state.pendingAt<=210ms && player && at>=measured &&
                at-measured<=200ms && (*player)[2]==state.pendingXYZ[2] &&
                cv::norm(V((*player)[0],(*player)[1],(*player)[2])-state.pendingXYZ)<5 && speed<16 &&
                std::abs(optics.Fov()-74)<1 && std::abs(spin.tilt)<2.5 &&
                std::abs(spin.turn)<2.5 && state.confirmed==Time{} &&
                at-state.manual>2s && at-state.lastFlow<=140ms;
            if(!clean)state.pendingAt={};
            else {
                state.stable=(spin.count>=16 && spin.spread>=220)?state.stable+1:0;
                if(m.correct && state.stable>=2 && measured>state.pendingFix &&
                   std::abs(vel[2])<3 && std::abs(std::remainder(m.heading-state.pendingHeading,360.))<6){
                    const double value=state.candidate+state.pitch-state.pendingPitch;
                    if(std::abs(value)<70 && std::abs(value-state.pitch)<12) {
                        state.turns.clear();
                        state.accept(at,value,1.,70.);
                        log.reason=13;
                    }
                    state.pendingAt={};
                }
            }
        }
        if(m.turn==-999 || e.turnAt>index)return log;
        log.delta=std::abs(state.pitch-m.turn);
        if(!player||at<measured||at-measured>200ms)log.reason=1;
        else if(at-state.lastFlow>140ms)log.reason=2;
        else if(at-state.headingAt>140ms)log.reason=3;
        else if(!m.key||speed>=16||std::abs(optics.Fov()-74)>=1||at-state.manual<=2s)log.reason=4;
        else {
            const V point{(*player)[0],(*player)[1],(*player)[2]};
            const bool recent=state.confirmed!=Time{} && at-state.confirmed<=7s;
            if(recent && log.delta<12){
                state.accept(at,m.turn,.85,5.);
                log.reason=10;
            } else if(state.lastRay!=Time{} && at-state.lastRay<1300ms &&
                      std::abs(state.rayPitch-m.turn)<3 && speed<2 && spin.count>=16 &&
                      cv::norm(vel)<3 && cv::norm(point-state.rayPivot)<1.1) {
                state.turns.clear();state.confirmed={};
                state.accept(at,m.turn,1.,70.);
                log.reason=11;
            } else {
                log.reason=recent?7:(state.confirmed==Time{}?5:6);
                if(mode>=5 && !recent && state.confirmed==Time{} && (e.spatial||e.repeat) &&
                   std::abs(vel[2])<7 && log.delta<12 && state.lastSupport>=9) {
                    state.pendingAt=at;state.pendingFix=measured;
                    state.pendingXYZ=point;state.pendingHeading=m.heading;
                    state.candidate=m.turn;state.pendingPitch=state.pitch;state.stable=0;
                    log.reason=8;
                }
                // Trial recovery of a lost absolute observation. Never override
                // a fresh conflicting solution or bypass the sensor gates.
                if(!recent && std::abs(vel[2])<3 && state.lastSupport>=9 &&
                   ((mode==1 && e.spatial)||(mode==2 && e.repeat)||(mode==3 && (e.spatial||e.repeat))||mode==4)){
                    state.turns.clear();state.confirmed={};state.accept(at,m.turn,1.,70.);
                    log.reason=12;
                }
            }
            state.lastRay=at;state.rayPitch=m.turn;state.rayPivot=point;
        }
        return log;
    }
    void step(const double* instr,double* row) {
        const auto& m=sample;
        if(m.cut)guard={};
        if(m.cut||m.jump){series.clear();state={};}
        ++index;
        series.push_back({m,due(index,int(instr[0])),due(index,int(instr[1])),due(index,int(instr[2])),
                         bool(instr[3]),bool(instr[4]),state});
        while(!series.empty() && m.at-series.front().s.at>360ms)series.pop_front();
        size_t begin=series.size()-1;
        for(size_t j=0;j<begin;j++){
            const auto& b=series[j];
            if((b.shortAt==index && b.s.tilt!=b.s.raw.tilt)||(b.turnAt==index&&b.s.turn!=-999)){
                begin=j;break;
            }
        }
        state=series[begin].before;
        int changes=0,late=0;
        Report last;
        for(size_t j=begin;j<series.size();j++){
            auto& b=series[j];
            b.before=state;
            last=apply(b);
            if(last.reason==13 || (last.reason && b.turnAt==index)){
                changes=last.reason;
                late=int(series.size()-1-j);
            }
        }
        double height=-999;
        // Only carry a vertical ray across recent, stationary observations.
        for(auto it=series.rbegin();it!=series.rend();++it){
            const auto& v=it->s;
            if(!m.player||!v.player||v.measured>v.at||v.at-v.measured>200ms||std::hypot(v.vel[0],v.vel[1])>=3 ||
               (*m.player)[0]!=(*v.player)[0]||(*m.player)[1]!=(*v.player)[1]||
               (v.heading>=0 && std::abs(std::remainder(v.heading-state.heading,360.))>.35)||
               v.raw.count<16 || std::abs(v.raw.tilt)>1.2 || m.at-v.at>235ms)break;
            if(it->liftAt<=index){
                if(m.at-v.at<=140ms)height=v.lift;
                else if(mode>=6 && v.lift!=-999 && std::abs(m.vel[2])>2){
                    // Delayed vertical-only signal: require a second completed
                    // observation and consistent Z motion, never extrapolate XY.
                    for(auto old=it+1;old!=series.rend();++old){
                        const auto& u=old->s;
                        if(v.at-u.at>135ms)break;
                        if(u.heading<0 || old->liftAt>index)continue;
                        if(u.player && u.lift!=-999 && std::abs(u.lift-v.lift)<3 &&
                           (*u.player)[0]==(*v.player)[0] && (*u.player)[1]==(*v.player)[1] &&
                           ((*v.player)[2]-(*u.player)[2])*m.vel[2]>=0 &&
                           ((*m.player)[2]-(*v.player)[2])*m.vel[2]>=0 &&
                           std::abs(std::remainder(u.heading-v.heading,360.))<.35)
                            height=v.lift;
                        break;
                    }
                }
                break;
            }
        }
        // Zero-delay input also covers the original hold ticks.
        if(series.back().liftAt<=index)height=m.lift;
        const auto at=m.at;
        const bool vertical=height!=-999 && at-state.manual>2s && m.player && m.measured<=at &&
             at-m.measured<=200ms && at-state.lastFlow<=140ms && at-state.headingAt<=140ms &&
             std::abs(m.optics.Fov()-74)<1 && std::hypot(m.vel[0],m.vel[1])<3 &&
             m.raw.count>=16 && state.confirmed==Time{};
        const bool valid=state.lastSupport>0 && (vertical||(state.confirmed!=Time{} && at-state.confirmed<=7s &&
             std::abs(state.pitch)<70)) && at-state.lastFlow<=140ms && at-state.headingAt<=420ms;
        double p=valid?(vertical?height:state.pitch):-999;
        auto camera=valid?m.view:std::nullopt;
        if(camera)camera->pitch=p;
        auto accepted=guard.Update(m.fix,at,camera);
        const double d[]={p,double(accepted&&accepted->at==m.measured),double(changes),double(late),
            double(series.size()-1-begin),last.prior,last.age,last.flowAge,last.headingAge,last.delta,
            double(last.reason),double(vertical),m.raw.tilt,double(m.jump||m.cut)};
        std::copy(std::begin(d),std::end(d),row);
    }
};
extern "C" __declspec(dllexport) void prepare(int control,const unsigned char* ptr,int size) noexcept {
    sample={};reference=control!=0;cached=ptr;cachedBytes=size;
}
extern "C" __declspec(dllexport) Filter* createFilter(int mode) noexcept {
    try{return new Filter(mode);}catch(...){return nullptr;}
}
extern "C" __declspec(dllexport) void freeFilter(Filter* f) noexcept {delete f;}
extern "C" __declspec(dllexport) int consume(Filter* f,const double* instr,double* row) noexcept {
    try{f->step(instr,row);return 0;}
    catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
    catch(...){return 2;}
}

// Actual (not simulated) delivery. Called on the main estimator thread.
// Only observations physically present at the drain point enter the filter.
extern "C" __declspec(dllexport) int deliver(Filter* f,int tick,int lane,const double* values) noexcept {
    const auto stamp=Time{}+20s+std::chrono::microseconds(tick*1000000LL/60);
    if(sample.cut || sample.jump || sample.at<=stamp || sample.at-stamp>240ms)return 0;
    for(auto& b:f->series) {
        if(b.s.at!=stamp)continue;
        if(lane==0){
            if(!std::isfinite(values[0])||std::abs(values[0])>=25)return -1;
            b.s.tilt=values[0];b.shortAt=f->index+1;
        }else{
            for(int j=1;j<3;j++)
                if(!(values[j]==-999 || std::abs(values[j])<70))return -1;
            b.s.turn=values[1];b.s.lift=values[2];
            b.spatial=bool(values[3]);b.repeat=bool(values[4]);
            b.turnAt=b.liftAt=f->index+1;
        }
        return 1;
    }
    return 0;
}
