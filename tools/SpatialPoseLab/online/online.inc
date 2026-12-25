// In-process optical observations. No access to previous pose files or targets.
using Callback=int (*)(double*, const Frame::Mark*, int);
struct Sensors {
    double yaw=0,turn=-999,vertical=-999;
    bool translate=true,reacquire=true;
    Callback callback=nullptr;
} live;
struct Timing {
    double flow{}, solve{}, calibration{}, extra{};
    double nearZ{}, medianZ{}, farZ{}, samples{}, arm{}, observability{};
    double profile{};
} timing;
double milliseconds(Time start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
struct VotePool {
    struct Vote {Time t; double angle, score;};
    std::deque<Vote> votes;
    Time passed{}, moved{}, decision{};
    bool active=false;
    double wide=74,filtered=74;
    cv::Vec4d last{};
    double update(Time now,double speed,double fallback,cv::Vec4d cue) {
        if(speed>12)moved=now;
        if(now-moved>270ms){votes.clear();active=false;}
        while(!votes.empty()&&now-votes.front().t>4200ms)votes.pop_front();
        const bool changed=last!=cue;
        if(changed) {
            last=cue;
            double f=cue[0],g=cue[1],z=cue[2],c=cue[3];
            if(speed>12 && f>62 && f<100 && z>=5 && c>4)
                votes.push_back({now,f,std::min(1.,c/25)*std::min(1.,z/7)*(f>80&&g<=0?.25:1.)});
        }
        if(changed||now-decision>90ms) {
            decision=now;
            double support=0,angle=74;
            for(auto& center:votes) {
                double sum=0,mean=0;
                for(auto& x:votes) {
                    double d=(x.angle-center.angle)/5;
                    double w=x.score*std::exp(-.5*d*d-elapsed(now,x.t)/1.6);
                    mean+=w*x.angle;sum+=w;
                }
                if(sum>support){angle=mean/sum;support=sum;}
            }
            if(support>=1.16){
                active=angle>79;
                if(active){wide=angle;passed=now;}
            }
            if(now-passed>2500ms)active=false;
        }
        if(speed>.3 && speed<8 && active){active=false;votes.clear();}
        filtered+=std::clamp((active?wide:fallback)-filtered,-2.5,2.5);
        return filtered;
    }
};
// Read the current frame's local triangulation only. Do not store landmarks.
void depthSummary(const Problem& p) {
    std::vector<double> distance;
    const auto& l=p.lens.front();
    for(auto& t:p.points) {
        if(t.samples.front().frame!=0||t.point[2]<.001||t.samples.size()<4)continue;
        auto q=l.project(t.origin-l.center()+t.direction()/t.point[2]);
        if(q[2]<6 || q[2]>800)continue;
        Pixel px(q[0]*l.f/q[2],q[1]*l.f/q[2]);
        if(cv::norm(px-t.samples.front().uv)<1.5)distance.push_back(q[2]);
    }
    timing.samples=double(distance.size());
    if(distance.size()<8)return;
    std::sort(distance.begin(),distance.end());
    timing.nearZ=distance[distance.size()/5];
    timing.medianZ=distance[distance.size()/2];
    timing.farZ=distance[distance.size()*4/5];
}
// Independent three-point profile. Never feed it into the fit being tested.
bool testArm(const Problem& p) {
    if (p.lens.size()<6 || p.points.size()<45) return false;
    const auto& l=p.lens.front();
    for(const auto& m:p.lens) {
        if(cv::norm(l.pivot()-m.pivot())>2. &&
           cv::norm(l.front-m.front)>.105 && std::abs(l.f-m.f)<4.)return true;
    }
    return false;
}
void profileArm(const Problem& original, Problem& solved) {
    const auto t=Clock::now();
    struct Restore { double value=boom; ~Restore(){boom=value;} } restore;
    auto cost=[&](double length) {
        boom=length;
        auto trial=original;
        if(!trial.solve())return double(NAN);
        return trial.evaluate(.85,false);
    };
    double mid=solved.evaluate(.85,false);
    double lo=cost(3.3);
    double hi=cost(9.3);
    double c=lo+hi-2*mid;
    if(std::isfinite(c) && c>1e-6 && mid<1400) {
        timing.observability=c;
        timing.arm=6.3+1.5*std::clamp((lo-hi)/c,-4.,4.);
    }
    timing.profile=milliseconds(t);
}
