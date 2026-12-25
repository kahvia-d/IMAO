#pragma once
#include "PanTracker.h"
#include <algorithm>

namespace DirectionHud::Vision {

// Flow tangent to the radius cancels translation along the viewing axis
// and isotropic zoom. For a camera tilted by p, a horizontal turn dh
// contributes both -f*cos(p)*dh horizontally and sin(p)*dh about the
// optical axis. Ignoring the latter confuses a dive into a turn with loss
// of tracking. Use the midpoint of a short LK track for the linearization.
struct FlightFlow {
    double horizontal,vertical,spin; // image motion and rotation at radius 640, in crop pixels
    int inliers;
    bool forward;
};

inline std::optional<FlightFlow> SolveFlightFlow(const std::vector<PanPair>& pairs,
                                                 std::optional<double> expectedSpinRatio={}) {
    struct Row { double a,b,c,d,radial,weight; };
    std::vector<Row> rows;
    rows.reserve(pairs.size());
    constexpr double unit=640.;
    for(const auto& [p,q]:pairs) {
        const auto clear=[](cv::Point2f v) {
            // Exclude the two flight banners, the music bar and the cue.
            return (v.y>110 || (v.x>215 && v.x<630)) &&
                   (std::abs(v.x-430)>45 || (v.y>17 && v.y<99));
        };
        if(!clear(p) || !clear(q))continue;
        const double x=(p.x+q.x)*.5-429.5,y=(p.y+q.y)*.5-299.5;
        const double u=q.x-p.x,v=q.y-p.y,r=std::hypot(x,y);
        if(!(r>1))continue;
        const double a=-y/r,b=x/r;
        const double d=a*u+b*v;
        rows.push_back({a,b,r/unit,d,b*u-a*v,std::abs(d)<90 ? 1. : 0.});
    }
    const int n=int(rows.size());
    if(n<(expectedSpinRatio ? 22 : 32))return {};
    cv::Vec3d rotation{};
    for(double cut:{3.,1.,.6,.35,.25,.20}) {
        cv::Matx33d m=cv::Matx33d::zeros();
        cv::Vec3d rhs{};
        for(const auto& t:rows) {
            const cv::Vec3d v(t.a,t.b,t.c);
            rhs+=v*(t.weight*t.d);
            m+=v*v.t()*t.weight;
        }
        if(!(cv::determinant(m)>1e-7*std::pow(m(0,0)+m(1,1),3)))return {};
        rotation=m.inv()*rhs;
        for(auto& t:rows) {
            const double e=t.a*rotation[0]+t.b*rotation[1]+t.c*rotation[2]-t.d;
            t.weight=cut*cut/std::max(cut*cut,e*e);
        }
    }
    const double u=rotation[0],v=rotation[1],spin=rotation[2];
    if(!(std::abs(u)<62 && std::abs(v)<42 && std::abs(spin)<35))return {};
    int valid=0,outward=0,inward=0,left=0,right=0;
    double aa=0,ab=0,bb=0;
    // Rapid yaw creates long, blurred tracks. A short continuation can
    // use noisier tangents only if their independently fitted spin agrees
    // with the previous orientation. Never seed a pose from this test.
    const bool consistent=expectedSpinRatio && std::abs(u)>7 &&
        std::abs(spin-u*(*expectedSpinRatio))<1.8+.09*std::abs(u);
    const double tolerance=.42+(consistent ? .023 : .009)*std::hypot(u,v);
    for(const auto& t:rows) {
        if(std::abs(t.a*u+t.b*v+t.c*spin-t.d)>tolerance)continue;
        ++valid;
        aa+=t.a*t.a;ab+=t.a*t.b;bb+=t.b*t.b;
        const double expansion=t.radial-(t.b*u-t.a*v)*(1+t.c*t.c);
        if(expansion<-.4)++inward;
        if(expansion>.3)++outward;
        if(t.b<-.15)++left;
        if(t.b>.15)++right;
    }
    const bool forward=valid>=.72*n && outward>=.22*n && inward<=.16*n && left>=8 && right>=8;
    if(valid<(consistent ? .52 : .62)*n || valid<18 || aa*bb-ab*ab<.045*valid*valid || (!expectedSpinRatio && !forward))return {};
    return FlightFlow{u,v,spin,valid,forward};
}

// Separate from ground turn calibration. Only the vision worker owns the
// history, and only distinct, original readout times count as observations.
class FlightPitch {
    using Time=Clock::time_point;
    static constexpr double rad=CV_PI/180.;
    // Effective 16:9 horizontal angles from normal and boosted turns.
    static constexpr double cruiseFov=86.,boostFov=94.;
    struct Sample {Time at; Location p;};
    struct Course {
        double east,south,rise;
        double Speed() const {return std::hypot(east,south);}
        double Pitch() const {return std::atan2(rise,Speed())/rad;}
    };
    std::deque<Sample> trail;
    std::optional<Course> course,velocity;
    Time fastUntil{},bearingAt{},last{},reference{},began{};
    double bearing=0,pitch=0,angle=cruiseFov;
    bool locked=false;
    static double Seconds(Time a,Time b){return std::chrono::duration<double>(a-b).count();}

    // Trim single OCR spikes before fitting the vertical slope. A whole metre
    // of quantization over one readout interval would dwarf the real climb.
    std::optional<Course> Fit(double duration) const {
        const auto& end=trail.back();
        const auto begin=std::find_if(trail.begin(),trail.end(),[&](const Sample& s){
            return Seconds(end.at,s.at)<=duration;
        });
        const double span=Seconds(end.at,begin->at);
        if(trail.end()-begin<4 || span<.48)return {};
        std::vector<double> slopes[3];
        for(auto i=begin;i!=trail.end();++i)for(auto j=i+1;j!=trail.end();++j) {
            const double dt=Seconds(j->at,i->at);
            if(dt<span*.42)continue;
            for(int k=0;k<3;++k)slopes[k].push_back((j->p[k]-i->p[k])/dt);
        }
        auto median=[](std::vector<double>& a) {
            std::sort(a.begin(),a.end());
            return (a[a.size()/2]+a[(a.size()-1)/2])*.5;
        };
        Location speed{},origin{};
        for(int k=0;k<3;++k) {
            speed[k]=median(slopes[k]);
            std::vector<double> offsets;
            for(auto i=begin;i!=trail.end();++i)
                offsets.push_back(i->p[k]-speed[k]*Seconds(i->at,end.at));
            origin[k]=median(offsets);
        }
        double count=0,sum=0,sum2=0;
        Location pos{},cross{};
        for(auto i=begin;i!=trail.end();++i) {
            const double dt=Seconds(i->at,end.at);
            auto error=[&](int k){return i->p[k]-origin[k]-dt*speed[k];};
            if(std::hypot(error(0),error(1))>1.9 || std::abs(error(2))>1.15) {
                if(i->at==end.at)return {};
                continue;
            }
            ++count;sum+=dt;sum2+=dt*dt;
            for(int k=0;k<3;++k) {pos[k]+=i->p[k];cross[k]+=i->p[k]*dt;}
        }
        const double den=count*sum2-sum*sum;
        if(count<4 || count<.72*(trail.end()-begin) || den<.25)return {};
        auto slope=[&](int k){return (cross[k]*count-pos[k]*sum)/den;};
        return Course{slope(0),slope(1),slope(2)};
    }
    struct Rotation {Time at;double yawPixels,tiltDegrees,spin;};
    Time lastForward{};
    std::deque<Rotation> recent;
    void Lose() {locked=false;recent.clear();began={};}
public:
    bool Observe(Time now,std::optional<Location> pos,Time measured,std::optional<double> heading) {
        using namespace std::chrono_literals;
        if(heading && *heading>=0 && *heading<360){bearing=*heading;bearingAt=now;}
        if(pos && measured!=Time{} && measured<=now && now-measured<=400ms &&
           (trail.empty() || measured>trail.back().at) &&
           std::all_of(pos->begin(),pos->end(),[](double x){return std::isfinite(x);})) {
            if(!trail.empty() && measured-trail.back().at>400ms)trail.clear();
            trail.push_back({measured,*pos});
            while(measured-trail.front().at>1400ms || trail.size()>24)trail.pop_front();
            // A change of direction can invalidate the long calibration
            // while a shorter, independently trimmed velocity remains useful
            // to check the next display-only step.
            course.reset();
            velocity.reset();
            const auto shortFit=Fit(.8);
            if(shortFit && shortFit->Speed()>18 && shortFit->Speed()<42) {
                velocity=shortFit;
                fastUntil=measured+650ms;
                const auto longFit=Fit(1.4);
                if(longFit && longFit->Speed()>18 && longFit->Speed()<42 &&
                   std::abs(longFit->Pitch()-shortFit->Pitch())<4 &&
                   std::abs(longFit->Pitch())<35)course=longFit;
            }
        }
        if(now<fastUntil)return true;
        Lose();
        return false;
    }

    PanResult Step(Time now,const std::vector<PanPair>& pairs) {
        using namespace std::chrono_literals;
        PanResult out{{},Source::Flight};
        if(trail.empty() || now<=last || now>=fastUntil)return out;
        if(last==Time{} || now-last>100ms) Lose();
        const double dt=std::clamp(Seconds(now,last),0.,.08);
        last=now;
        std::optional<double> expected;
        if(locked)expected=-std::tan(pitch*rad)*std::tan(angle*.5*rad);
        const auto flow=SolveFlightFlow(pairs,expected);
        if(!flow || (!flow->forward && now-lastForward>250ms)) {Lose();return out;}
        if(flow->forward)lastForward=now;
        if(began==Time{})began=now;
        if(course && now-trail.back().at<=250ms) {
            const double speed=std::hypot(course->Speed(),course->rise);
            if(!locked)angle=speed>29 ? boostFov : cruiseFov;
            else if(speed<27 || speed>31) {
                const double desired=speed>31 ? boostFov : cruiseFov;
                angle+=std::clamp(desired-angle,-dt*22,dt*22);
            }
        }
        const double f=640/std::tan(angle*.5*rad);
        const double delta=flow->vertical/(f*rad);
        recent.push_back({now,flow->horizontal,delta,flow->spin});
        while(now-recent.front().at>1600ms)recent.pop_front();
        if(locked) {
            pitch+=delta;
            if(now-reference>1600ms || std::abs(pitch)>45)locked=false;
        }

        // A yaw gives an independent pitch constraint through the ratio
        // of optical-axis rotation to horizontal flow. Transport each vote
        // to the current frame before checking for agreement across frames.
        std::vector<double> votes;
        double yaw=0,tilt=0,change=0,correction=0;
        const double span=Seconds(trail.back().at,trail.front().at);
        for(auto i=recent.rbegin();i!=recent.rend();++i) {
            if(now-i->at<400ms) {
                yaw+=std::abs(i->yawPixels);
                tilt+=std::abs(i->tiltDegrees);
                if(std::abs(i->yawPixels)>6 && now-i->at<300ms) {
                    const double p=std::atan(-i->spin*f/(640*i->yawPixels))/rad+change+.5*i->tiltDegrees;
                    if(std::abs(p)<42) votes.push_back(p);
                }
            }
            // A slope over the trailing path measures the mean direction
            // during the fit. Integrate only the part of each rotation not
            // already present in the slope (linear regression on uniform
            // samples gives the cumulative weight 3x^2 - 2x^3).
            const double x=std::clamp(Seconds(i->at,trail.front().at)/std::max(.01,span),0.,1.);
            correction+=x*x*(3-2*x)*i->tiltDegrees;
            change+=i->tiltDegrees;
        }
        const bool current=course && now-trail.back().at<=300ms && now-bearingAt<=320ms;
        const double mismatch=current ? std::abs(std::remainder(
            std::atan2(course->east,-course->south)/rad-bearing,360.)) : 360;
        const bool settled=now-began>=180ms && recent.size()>=4 && flow->forward;
        if(settled && std::abs(flow->horizontal)>5 && yaw>32 && votes.size()>=3) {
            std::sort(votes.begin(),votes.end());
            const double mid=votes[votes.size()/2];
            const auto agree=std::count_if(votes.begin(),votes.end(),[&](double v){return std::abs(v-mid)<3;});
            if(agree>=3 && agree*3>=int(votes.size())*2) {
                if(locked && std::abs(pitch-mid)<6) {
                    pitch+=std::clamp(mid-pitch,-.16,.16);
                    reference=now;
                } else if(!locked && mismatch<20 && std::abs(mid-course->Pitch()-correction)<6) {
                    pitch=mid;locked=true;reference=now;
                }
            }
        }
        if(settled && mismatch<12 && yaw<45 && tilt<3) {
            const double measured=course->Pitch()+correction;
            if(!locked && std::abs(correction)<7 && std::abs(measured)<40) {
                pitch=measured;locked=true;reference=now;
            } else if(locked && std::abs(pitch-measured)<5) {
                pitch+=std::clamp(measured-pitch,-.09,.09);
                reference=now;
            }
        }
        if(!locked || now-bearingAt>400ms || now-trail.back().at>400ms)return out;
        out.view=Reading{pitch,flow->inliers};
        out.horizontalFov=angle;
        // Normal flight frames the rider to camera-right. During boost
        // the view recentres. Blend the offset with the observed zoom.
        out.rightOffset=1.15*(boostFov-angle)/(boostFov-cruiseFov);
        if(velocity && now-trail.back().at<=250ms && flow->forward) {
            out.eastSpeed=velocity->east;
            out.southSpeed=velocity->south;
        }
        return out;
    }
};
}
