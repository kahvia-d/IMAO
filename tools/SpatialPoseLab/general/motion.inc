// Embedded only in out/pose-general-1225/vision.cpp. All inputs are causal.
// Sidecar is an optical measurement, not a pose. The cache can contain
// additional measurements for other masks. Only this run's weak frames
// may use a measurement. Never turn a patch into an absolute orientation.
std::ifstream registration;

// Optional second-pass measurements from the causal Python front end.
// The state stream contains time, optical parameters, a course flag,
// an optional angular increment, and short-baseline yaw compensation.
// No positions, anchor labels, or absolute pitch values are accepted.
struct Assistance {
    std::ifstream input;
    double lens=74, forward=-1, tilt=-999, yaw=0;
    void advance(Time now) {
        if(!input.is_open()) return;
        double t;
        if(!(input >> t >> lens >> forward >> tilt >> yaw) ||
           std::abs(elapsed(now,Time{}+20s)*60-t)>.001 ||
           !(lens>=55 && lens<=112 && forward>=-1 && forward<=1 &&
             (tilt==-999 || std::abs(tilt)<16) && std::abs(yaw)<=24))
            throw std::runtime_error("invalid or misaligned optical input");
    }
} assist;
// An optional independent experiment. The ordinary fusion and control
// replays never open this companion stream. The first angle estimates
// attitude from rotation on the peripheral image. The second is a short
// lived vertical-translation reading for frames without a primary fix.
struct RayAngles {
    std::ifstream file;
    bool reacquire=false;
    bool translate=false;
    double turn=-999, vertical=-999;
    void advance(Time now) {
        if(!file.is_open())return;
        double tick;
        if(!(file >> tick >> turn >> vertical) ||
           std::abs(elapsed(now,Time{}+20s)*60-tick)>.001 ||
           !(turn==-999 || std::abs(turn)<70) ||
           !(vertical==-999 || std::abs(vertical)<70) ||
           (turn!=-999 && vertical!=-999))
            throw std::runtime_error("invalid or misaligned independent angle stream");
    }
} rays;
bool rescue=false;
void bridge(Spin& spin, Time at, double fov, double previousTilt, double speed, int initialCount) {
    if(!rescue) return;
    double t,vertical,n,width,horizontal;
    if(!(registration>>t>>vertical>>n>>width>>horizontal) ||
       std::abs(elapsed(at,Time{}+20s)*60-t)>.001)
        throw std::runtime_error("registration does not match replay clock");
    if(initialCount>42 || spin.count>42 || n<8 || speed>17) return;
    double value=std::atan(vertical*std::tan(fov*.5*rad)/320.)/rad;
    if(std::abs(value)<.92 || std::abs(value)>9) return;
    if(width<66 && (n<13 || previousTilt*value<=0 || std::abs(previousTilt-value)>2.2))return;
    if(std::abs(value)<std::abs(spin.tilt)+.42 || value*spin.tilt<-.5) return;
    if(spin.count<9 && previousTilt*value<0 && std::abs(previousTilt)>1) return;
    if(spin.count>=9 && std::abs(value-spin.tilt)>4 && n<16) return;
    spin.tilt=value;
    // Retain the original support count. Only LK can reestablish confidence.
}
std::string policy;
std::fstream tape;
std::ofstream diagnostics;
bool recordTracks=false, eraseSides=false;
void configure(std::string mode, std::string path, const char* csv) {
    recordTracks = mode=="trace" || mode=="masked";
    eraseSides = mode=="masked";
    rescue=mode.starts_with("bridge-");
    policy=rescue ? mode.substr(7) : mode;
    if(policy=="rays" || policy=="consensus" || policy=="parallax") {
        rays.reacquire=policy!="rays";
        rays.translate=policy=="parallax";
        rays.file.open(std::filesystem::path(csv).replace_extension(".rays"));
        if(!rays.file)throw std::runtime_error("missing independent angles");
        policy="kinetic";
    }
    if(policy=="fusion" || policy=="kinetic") {
        auto aux = std::filesystem::path(csv).replace_extension(".state");
        assist.input.open(aux);
        if(!assist.input)throw std::runtime_error("missing optical state file");
    }
    if(rescue) {
        std::filesystem::path sidecar(path);
        std::string key=sidecar.stem().string();
        if(key.starts_with("mask-"))key.erase(0,5);
        registration.open(sidecar.parent_path()/(key+".patch"));
        if(!registration)throw std::runtime_error("missing patch measurements");
    }
    tape.open(path, std::ios::binary | (recordTracks ? std::ios::out : std::ios::in));
    diagnostics.open(csv);
    if(!tape || !diagnostics) throw std::runtime_error("cannot open replay streams");
    diagnostics<<"time,n,width,turn,tilt,roll,dilation,speed,bearing,delta,chosen,best,gain,span,curve,trusted\n";
}
template<class T> void transfer(T* data, unsigned count) {
    if(!count) return;
    if(recordTracks) tape.write((const char*)data, sizeof(T)*count);
    else tape.read((char*)data,sizeof(T)*count);
    if(!tape) throw std::runtime_error("incomplete track cache");
}
void traceFlow(Flow& flow, const cv::Mat& panel, bool key, Time at) {
    if(recordTracks) {
        if(eraseSides) {
            cv::Mat masked=panel.clone();
            masked(cv::Rect(70,95,174,289)).setTo(0);
            masked(cv::Rect(610,95,180,289)).setTo(0);
            flow.advance(masked,key);
        } else flow.advance(panel,key);
    }
    auto t=at.time_since_epoch().count(), expected=t;
    unsigned header[]={unsigned(flow.pairs.size()),unsigned(flow.marks.size()),unsigned(key)};
    transfer(&t,1);
    transfer(header,3);
    if(t!=expected || header[0]>512 || header[1]>512 || header[2]!=unsigned(key))
        throw std::runtime_error("flow samples do not match replay clock");
    flow.pairs.resize(header[0]);
    flow.marks.resize(header[1]);
    transfer(flow.pairs.data(),header[0]);
    transfer(flow.marks.data(),header[1]);
}

struct MotionLens {
    // Profile the robust bundle cost over a shared focal length. All five
    // trials get the same points and pose priors. No labels or HUD pixels.
    bool conservative() const {return policy=="guarded" || policy=="visual";}
    bool gated() const {return conservative() || policy=="optical" || policy=="hybrid";}
    Time zoomAt{}, support{}, lastMotion{};
    bool wasStill=false;
    double savedZoom=74;
    int streak=0;
    double anchor=74., pending=0., previous=0., estimate=74.;
    // A scale event is identifiable at an almost stationary pivot. Do not
    // integrate expansion due to normal travel as if it were a lens change.
    void zoom(const Spin& a, Time now, double speed) {
        bool ok=speed<2 && a.count>=45 && a.spread>475 && std::abs(a.turn)<3 &&
            std::abs(a.tilt)<3 && std::abs(a.dilation)>.005 && std::abs(a.dilation)<.065;
        if(!ok || pending*a.dilation<0) {pending=0;streak=0;}
        if(!ok)return;
        if(!streak) anchor=estimate;
        ++streak;
        pending+=a.dilation;
        if(streak>=3 && std::abs(pending)>.038) {
            double ratio=std::exp(-pending);
            estimate=std::clamp(2*std::atan(std::tan(.5*rad*anchor)*ratio)/rad,60.,104.);
            zoomAt=now;
            savedZoom=estimate;
        }
    }
    Time fitAt{}, calibrated{};
    double visual=74., best=0, gain=0, span=0, curve=0;
    void observe(const Problem& seed, Time now) {
        if(!gated() && policy!="geometry" && policy!="adaptive") return;
        if(now-fitAt<290ms || seed.points.size()<30 || seed.lens.size()<6) return;
        fitAt=now;
        span=0;
        const auto& front=seed.lens.front();
        bool fixedPivot=true;
        for(const auto& l:seed.lens) {
            fixedPivot = fixedPivot && cv::norm(l.pivot()-front.pivot())<1.3;
            double yaw=std::remainder(l.p[0]-front.p[0],2*CV_PI);
            span=std::max(span,std::hypot(yaw*front.c,l.p[1]-front.p[1])/rad);
        }
        gain=best=curve=0;
        if(span<4) return;
        auto cost=[&](double fov)->double{
            Problem trial=seed;
            for(auto& l:trial.lens){
                l.f=640./std::tan(fov*.5*rad);
                l.offset=0;
                l.weight[1]=1./std::pow(12*rad,2);
            }
            if(!trial.solve())return NAN;
            return trial.evaluate(.85,false);
        };
        double loss[5];
        for(int j=0;j<5;++j){
            loss[j]=cost(66.+j*8.);
            if(!std::isfinite(loss[j]))return;
        }
        int idx=int(std::min_element(loss,loss+5)-loss);
        int mid=std::clamp(idx,1,3);
        curve=loss[mid-1]+loss[mid+1]-2*loss[mid];
        if(curve<=0)return;
        double d=.5*(loss[mid-1]-loss[mid+1])/curve;
        best=66+8*(mid+std::clamp(d,-1.,1.));
        gain=loss[1]-loss[idx];
        if(idx==0 || idx==4 || curve<2.0 || loss[idx]>1400) return;
        if(gated()){
            // Refit on a narrower interval to avoid a quadratic fit through
            // widely spaced samples of a strongly non-quadratic loss.
            double half=3., c=loss[idx];
            double lo=cost(66.+8*idx-half), hi=cost(66.+8*idx+half);
            if(!std::isfinite(lo+hi) || lo+hi<=2*c) return;
            best=66.+idx*8+half*std::clamp(.5*(lo-hi)/(lo+hi-2*c),-1.5,1.5);
            if(span<7 || curve<6 || loss[idx]>740 || now-zoomAt<1900ms)return;
            bool agree=now-support<800ms && std::abs(best-previous)<4;
            previous=best;
            support=now;
            if(!agree)return;
            wasStill=fixedPivot;
            visual=best;
            calibrated=now;
            return;
        }
        if(now-calibrated>1500ms) visual=best;
        else visual+=std::clamp(.5*(best-visual),-7.,7.);
        calibrated=now;
    }
    int initialCount=0;
    double previousTilt=0;
    double az=-1;
    Time seen{};
    Optics infer(const std::vector<PanPair>& pairs, Time at, std::optional<double> heading, V v, bool hasFix) {
        if(heading) { az=*heading; seen=at; }
        double speed=std::hypot(v[0],v[1]);
        double delta=std::abs(std::remainder(std::atan2(v[0],v[1])/rad-az,360.));
        if(at-seen>190ms)delta=180;
        const auto a=rotate(pairs,640/std::tan(.5*rad*74));
        initialCount=a.count;
        Optics result{};
        const bool travel=speed>18 && delta<22;
        if((policy=="travel" || policy=="adaptive") && travel)
            result.boost=cv::norm(v)>30 ? 1 : 0;
        bool trusted=at-calibrated<1500ms;
        if(policy=="geometry" && trusted) result.angle=visual;
        if(policy=="adaptive" && trusted) {
            double prior=result.Fov();
            result.angle=prior+std::clamp(.45*(visual-prior),-5.,5.);
        }
        if(gated()) {
            bool still=hasFix && cv::norm(v)<1.5;
            if(!still) lastMotion=at;
            zoom(a,at,conservative() && (at-lastMotion<=400ms || !still) ? 100 : cv::norm(v));
            const bool changing=at-zoomAt<1900ms;
            const bool motionPreset=(policy=="hybrid" || policy=="guarded") && travel;
            if(motionPreset) result.boost=cv::norm(v)>30 ? 1 : 0;
            double prior=result.Fov();
            trusted=at-calibrated<1300ms;
            if(!changing) {
                // A measured focal length is optional. Weak fits stay at
                // the nominal lens. The hybrid has a calibrated speed prior.
                bool steady=trusted && std::abs(visual-74.)>5 && (speed>16 || cv::norm(v)<1.5);
                if(policy=="optical") {
                    estimate=steady ? visual : 74.;
                } else {
                    estimate=prior;
                    if(steady && motionPreset && std::abs(visual-prior)<11)
                        estimate+=std::clamp((visual-prior)*.35,-3.,3.);
                    if(steady && !motionPreset && cv::norm(v)<1.5 && span>10 && curve>30)
                        estimate=visual;
                }
            }
            if(conservative()){
                // A stationary pose cannot inherit focal votes from the previous
                // moving baseline. A moving pose cannot inherit a stationary zoom.
                const bool resting = still && at-lastMotion>400ms;
                if(!resting && at-zoomAt<1900ms) zoomAt={};
                bool wide=trusted && std::abs(visual-74.)>6;
                if(policy=="visual"){
                    estimate=74.;
                    if(wide && !wasStill && speed>12)estimate=visual;
                } else {
                    estimate=prior;
                    if(wide && !wasStill && motionPreset && std::abs(visual-prior)<9)
                        estimate+=std::clamp((visual-prior)*.35,-3.,3.);
                }
                if(resting && wasStill && wide && span>9 && curve>20)estimate=visual;
                if(resting && at-zoomAt<1900ms)estimate=savedZoom;
            }
            result.angle=estimate;
        }
        if(policy=="fusion" || policy=="kinetic") {
            assist.advance(at);
            result.angle=assist.lens;
            result.boost=assist.forward;
        }
        diagnostics<<std::chrono::duration_cast<std::chrono::microseconds>(at.time_since_epoch()-20s).count()
                   <<","<<a.count<<","<<a.spread<<","<<a.turn<<","<<a.tilt<<","<<a.angle<<","<<a.dilation
                   <<","<<speed<<","<<az<<","<<delta<<","<<result.Fov()<<","<<best<<","<<gain
                   <<","<<span<<","<<curve<<","<<int(trusted)<<"\n";
        return result;
    }
};
