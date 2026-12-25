#include "Runtime/PanTracker.h"
#include "Runtime/FlightPitch.h"
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>
#include <algorithm>
#include <random>

namespace DirectionHud::Vision {
using namespace std::chrono_literals;
namespace {
constexpr double rad=CV_PI/180.;
const double focal=640/std::tan(fov*.5*rad);
using V=cv::Vec3d;
using R=cv::Matx33d;
using Time=Clock::time_point;

V Ray(cv::Point2f p) {
    V r(p.x-429.5,299.5-p.y,focal);
    return r*(1./cv::norm(r));
}
R Basis(V x,V z) {
    z*=1./cv::norm(z);
    V y=z.cross(x);
    return R(x[0],y[0],z[0],x[1],y[1],z[1],x[2],y[2],z[2]);
}
double Median(std::vector<double> a) {
    std::sort(a.begin(),a.end());
    return (a[a.size()/2]+a[(a.size()-1)/2])*.5;
}
struct Bearing {V a,b; float x;};
double Error2(const Bearing& b,const R& r) {
    V d=r*b.a-b.b;
    return d.dot(d)*focal*focal;
}
}

// In a roll-free orbit R = B(pitch2)^T * yaw(-turn) * B(pitch1).
// The first column is independent of pitch1. With no horizontal turn the
// two lower entries vanish, so vertical motion alone cannot set a reference.
std::optional<PanFix> SolvePan(const std::vector<PanPair>& points,double observedTurn) {
    if (points.size()<20 || !(std::abs(observedTurn)>2.5 && std::abs(observedTurn)<39)) return {};
    std::vector<Bearing> rays;
    for (const auto& p:points) {
        if (cv::norm(p.before-p.after)>7)
            rays.push_back({Ray(p.before),Ray(p.after),p.before.x});
    }
    if(rays.size()<20) return {};
    std::minstd_rand random(42);
    double best=0;
    R rotation{};
    for(int sample=0;sample<180;++sample) {
        auto& i=rays[random()%rays.size()];
        auto& j=rays[random()%rays.size()];
        const double a=i.a.dot(j.a),b=i.b.dot(j.b);
        if(a>=.99 || std::abs(a-b)>.005)continue;
        auto candidate=Basis(i.b,i.b.cross(j.b))*Basis(i.a,i.a.cross(j.a)).t();
        double score=0;
        for(auto& ray:rays)score+=std::max(0.,6.25-Error2(ray,candidate));
        if(score>best){rotation=candidate;best=score;}
        if(best>rays.size()*5.9) break;
    }
    if(best<=0)return {};
    // Robust orthogonal fit. Discard foreground parallax and fixed HUD graphics.
    for (double radius:{3.,2.,1.5,1.5}) {
        R m=R::zeros();
        int used=0;
        for(auto& v:rays) {
            double w=1-Error2(v,rotation)/(radius*radius);
            if(w<=0)continue;
            m+=v.b*v.a.t()*w;
            ++used;
        }
        if(used<15)return {};
        R u,vt;
        V s;
        cv::SVD::compute(m,s,u,vt);
        if(cv::determinant(u*vt)<0)for(int i=0;i<3;++i)u(i,2)=-u(i,2);
        rotation=u*vt;
    }
    const double sign=rotation(2,0)>=0?1.:-1.;
    const double turn=sign*std::acos(std::clamp(rotation(0,0),-1.,1.))/rad;
    const double pitch=std::atan2(-sign*rotation(1,0),sign*rotation(2,0))/rad;
    const double previous=std::atan2(sign*rotation(0,1),-sign*rotation(0,2))/rad;
    if(!(std::abs(turn)>=5 && std::abs(turn-observedTurn)<=3 &&
         std::abs(pitch)<68 && std::abs(previous)<68))return {};
    std::vector<double> errors;
    float lo=890,hi=0;
    for(auto& v:rays) {
        double d=Error2(v,rotation);
        if(d>=2.25)continue;
        errors.push_back(std::sqrt(d));lo=std::min(lo,v.x);hi=std::max(hi,v.x);
    }
    if(errors.size()<20 || hi-lo<300)return {};
    const auto error=Median(errors);
    if(error>1.)return {};
    const double quality=std::abs(turn)*std::min(800.f,hi-lo)*std::sqrt(double(errors.size()))/(error+.5);
    return PanFix{pitch,turn,quality,int(errors.size())};
}

cv::Mat Scenery(const cv::Mat& region) {
    if(region.empty() || region.depth()!=CV_8U || (region.channels()!=3 && region.channels()!=4))return {};
    cv::Mat gray,scene;
    cv::cvtColor(region,gray,cv::COLOR_BGR2GRAY);
    cv::resize(gray,scene,{890,190},0,0,cv::INTER_AREA);
    return scene;
}

namespace {
using Points=std::vector<cv::Point2f>;
struct Tracks {
    Points xy;
    std::vector<std::uint64_t> id;
};
struct Landmarks {
    std::vector<cv::KeyPoint> keys;
    cv::Mat descriptors;
    void Extract(const cv::Mat& img) {
        cv::Mat mask(img.size(),CV_8U,cv::Scalar(255));
        mask(cv::Rect(394,99,72,91)).setTo(0);
        cv::ORB::create(550,1.2f,5,15,0,2,cv::ORB::HARRIS_SCORE,25,6)
            ->detectAndCompute(img,mask,keys,descriptors);
    }
    std::vector<PanPair> Match(const Landmarks& other) const {
        std::vector<PanPair> pairs;
        if(descriptors.rows<15 || other.descriptors.rows<15)return pairs;
        auto neighbors=[](const cv::Mat& a,const cv::Mat& b) {
            std::vector<std::vector<cv::DMatch>> m;
            cv::BFMatcher(cv::NORM_HAMMING).knnMatch(a,b,m,2);
            std::vector<int> v(a.rows,-1);
            for(auto& p:m)if(p.size()==2 && p[0].distance<.82*p[1].distance)v[p[0].queryIdx]=p[0].trainIdx;
            return v;
        };
        auto ab=neighbors(descriptors,other.descriptors),ba=neighbors(other.descriptors,descriptors);
        for(int i=0;i<int(ab.size());++i) {
            int j=ab[i];
            if(j<0 || ba[j]!=i)continue;
            PanPair p{keys[i].pt,other.keys[j].pt};
            if(std::none_of(pairs.begin(),pairs.end(),[&](auto& q){return q.before==p.before;}))pairs.push_back(p);
        }
        return pairs;
    }
};

struct Snapshot {
    Time at;
    double heading;
    Tracks tracks;
    cv::Mat frame;
    std::optional<Landmarks> features;
    const Landmarks& Features() {
        if(!features) features.emplace().Extract(frame);
        return *features;
    }
};
struct KnownView {
    Time at;
    double heading,pitch;
    cv::Mat frame;
    std::optional<Landmarks> features;
};
struct MotionTracks {
    Tracks current;
    cv::Mat previous;
    std::uint64_t next=0;
    Time filled{};
    std::vector<PanPair> Advance(const cv::Mat& img,Time at,bool flying=false) {
        std::vector<PanPair> shortMatches;
        auto& x=current.xy;
        auto& ids=current.id;
        if(!x.empty()){
            Points y,back;
            std::vector<uchar> ok,rev;
            std::vector<float> err,tmp;
            const cv::TermCriteria stop(3,18,.02);
            cv::calcOpticalFlowPyrLK(previous,img,x,y,ok,err,{19,19},3,stop,0,2e-6);
            cv::calcOpticalFlowPyrLK(img,previous,y,back,rev,tmp,{19,19},3,stop,0,2e-6);
            size_t n=0;
            for(size_t i=0;i<x.size();++i) {
                auto p=y[i];
                if(!ok[i] || !rev[i] || cv::norm(x[i]-back[i])>=.7 || err[i]>=10 ||
                    p.x<=4 || p.y<=4 || p.x>=885 || p.y>=185 || (p.y>=100 && std::abs(p.x-430)<=35)) continue;
                if(flying || (x[i].y<94 && p.y<94))shortMatches.push_back({x[i],p});
                x[n]=p; ids[n++]=ids[i];
            }
            x.resize(n);ids.resize(n);
        }
        if(x.size()<100 || (x.size()<425 && at-filled>=95ms)){
            cv::Mat mask(img.size(),CV_8U,cv::Scalar(255));
            mask(cv::Rect(394,99,72,91)).setTo(0);
            for(auto p:x)cv::circle(mask,p,10,0,-1);
            Points added;
            cv::goodFeaturesToTrack(img,added,425-int(x.size()),.0003,10,mask,5);
            for(auto p:added){x.push_back(p);ids.push_back(next++);}
            filled=at;
        }
        previous=img;
        return shortMatches;
    }
    std::vector<PanPair> Pairs(const Tracks& ref) const {
        std::vector<PanPair> pairs;
        for(size_t i=0,j=0;i<ref.id.size() && j<current.id.size();) {
            if(ref.id[i]<current.id[j]) ++i;
            else if(ref.id[i]>current.id[j]) ++j;
            else {pairs.push_back({ref.xy[i],current.xy[j]}); ++i;++j;}
        }
        return pairs;
    }
};
}

struct PanTracker::State {
    Tracker tracker;
    FlightPitch flight;
    bool flying=false;
    MotionTracks motion;
    std::deque<Snapshot> refs;
    std::deque<KnownView> known;
    std::deque<std::pair<Time,double>> corrections;
    std::optional<Location> position;
    Time last{},keyTime{},trackedAt{},manualAt{};
    bool tracking=false;
    void ResetFlow(){
        tracker.Clear();
        tracking=false;
        corrections.clear();
    }
    std::optional<PanFix> Absolute(Snapshot& now,bool needReference) {
        std::optional<PanFix> best;
        Snapshot* alternative=nullptr;
        double maxTurn=0;
        // At most seven baselines per sample, covering 0.2 to 3 seconds.
        for(int offset:{1,2,3,5,8,10,15}) {
            if(int(refs.size())<offset)break;
            auto& old=refs[refs.size()-offset];
            const double turn=std::remainder(now.heading-old.heading,360.);
            if(!(std::abs(turn)>2.5 && std::abs(turn)<39)) continue;
            auto m=SolvePan(motion.Pairs(old.tracks),turn);
            if(m && (!best || best->quality<m->quality))best=m;
            if(std::abs(turn)>maxTurn && std::abs(turn)<26) {
                maxTurn=std::abs(turn);
                alternative=&old;
            }
        }
        // A fast sweep can leave too few continuous LK tracks. Try one
        // descriptor baseline, capped independently of the history length.
        if(!best && needReference && alternative && maxTurn>=5) {
            auto matches=alternative->Features().Match(now.Features());
            best=SolvePan(matches,std::remainder(now.heading-alternative->heading,360.));
        }
        return best;
    }
    std::optional<double> Recover(Snapshot& now) {
        if(known.size()<2)return {};
        std::vector<double> angles;
        int checked=0;
        for(auto it=known.rbegin();it!=known.rend() && checked<5;++it){
            double turn=std::remainder(now.heading-it->heading,360.);
            if(std::abs(turn)>=25 || now.at-it->at<600ms)continue;
            if(!it->features)it->features.emplace().Extract(it->frame);
            auto reading=MatchTilt(it->features->Match(now.Features()),it->pitch,turn);
            ++checked;
            if(reading)angles.push_back(reading->pitch);
        }
        if(angles.size()<2)return {};
        double mid=Median(angles);
        std::erase_if(angles,[&](double a){return std::abs(a-mid)>=.8;});
        if(angles.size()<2)return {};
        return Median(angles);
    }
    PanResult Step(cv::Mat scene,Time at,std::optional<double> heading,std::optional<Location> pos,
                   std::optional<double> manual,Time positionAt) {
        if(last!=Time{} && at<=last)return {};
        if(last!=Time{} && at-last>referenceLifetime) *this=State{};
        const auto before=last;
        last=at;
        const bool fast=flight.Observe(at,pos,positionAt,heading);
        if(fast!=flying) {
            ResetFlow();
            refs.clear();known.clear();
            keyTime=trackedAt=manualAt={};
            flying=fast;
        }
        if(flying)return flight.Step(at,motion.Advance(scene,at,true));
        if(!pos || pos!=position)known.clear();
        position=pos;
        while(!known.empty() && at-known.front().at>12s)known.pop_front();
        if(tracking && at-trackedAt>referenceLifetime) ResetFlow();
        if(manual && std::abs(*manual)<68){
            ResetFlow();
            refs.clear();known.clear();manualAt=at;
        } else manual.reset();
        auto strip=scene.rowRange(0,97);
        PanResult out;
        auto shortMatches=motion.Advance(scene,at);
        // Do not apply velocities from a dropped or obscured frame to the
        // older reference that survived it.
        if(trackedAt!=before)shortMatches.clear();
        if(manual || tracking) {
            out.view=tracker.Push(strip,at,manual.value_or(0.),&shortMatches);
            if(out.view){
                tracking=true;trackedAt=at;
                out.source=manual?Source::Manual:Source::Flow;
            }
        }
        if((keyTime!=Time{} && at-keyTime<190ms) || !heading || !(*heading>=0 && *heading<360))return out;
        keyTime=at;
        while(!refs.empty() && at-refs.front().at>3100ms)refs.pop_front();
        Snapshot now{at,*heading,motion.current,scene,{}};
        auto fix=Absolute(now,!out.view);
        // Preserve a fresh manual reset. A bad turn must not replace a
        // visually tracked angle in one frame.
        if(fix && out.view && !manual && (manualAt==Time{} || at-manualAt>=2s)){
            while(!corrections.empty() && at-corrections.front().first>6s)corrections.pop_front();
            corrections.emplace_back(at,fix->pitch-out.view->pitch);
            std::vector<double> votes;
            for(auto& [t,bias]:corrections)votes.push_back(bias);
            const double bias=Median(votes);
            const double delta=std::clamp(bias,-.65,.65);
            if(std::abs(out.view->pitch+delta)<68 && std::abs(bias)<8){
                tracker.Correct(delta);
                out.view->pitch+=delta;
                for(auto& e:corrections)e.second-=delta;
                out.source=Source::Turn;
            }
        } else if(!out.view) {
            std::optional<double> pitch;
            if(fix)pitch=fix->pitch;
            else pitch=Recover(now);
            if(pitch && std::abs(*pitch)<68){
                ResetFlow();
                out.view=tracker.Push(strip,at,*pitch);
                if(out.view){
                    tracking=true;trackedAt=at;
                    out.source=fix?Source::Turn:Source::Recovered;
                    if(fix)corrections.emplace_back(at,0.);
                }
            }
        }
        if(pos && out.view && out.source==Source::Turn &&
           (known.empty() || at-known.back().at>=550ms ||
            std::abs(std::remainder(*heading-known.back().heading,360.))>=2)){
            known.push_back({at,*heading,out.view->pitch,scene,now.features});
            if(known.size()>12)known.pop_front();
        }
        refs.push_back(std::move(now));
        if(refs.size()>16)refs.pop_front();
        return out;
    }
};

PanTracker::PanTracker(): state(std::make_unique<State>()) {}
PanTracker::~PanTracker()=default;
void PanTracker::Clear(){ *state=State{}; }
PanResult PanTracker::Push(cv::Mat scene,Time at,std::optional<double> heading,
                           std::optional<Location> pos,std::optional<double> manual,Time positionAt) {
    if(scene.size()!=cv::Size(890,190) || scene.type()!=CV_8U)return {};
    return state->Step(std::move(scene),at,heading,pos,manual,positionAt);
}
}
