#include "Runtime/VisualPitch.h"
#include "Runtime/PanTracker.h"
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>
#include <algorithm>
#include <array>
#include <numbers>

namespace DirectionHud::Vision {
namespace {
constexpr double rad=std::numbers::pi/180.;
using Points=std::vector<cv::Point2f>;
struct Pair { cv::Point2f a,b; };
using Pairs=std::vector<Pair>;

double Median(std::vector<double>& v) {
    auto m=v.begin()+v.size()/2;
    std::nth_element(v.begin(),m,v.end());
    return v.size()%2 ? *m : (*m+*std::max_element(v.begin(),m))*.5;
}

// The elevation of a distant ray remains the same under a horizontal pan.
// Local motion (grass, the avatar, parallax) must not dominate the estimate.
std::optional<Reading> Estimate(const Pairs& points,double pitch,std::optional<double> expected={}) {
    if (points.size()<8) return {};
    const double focal=640/std::tan(fov*.5*rad);
    const double s=std::sin(pitch*rad), c=std::cos(pitch*rad);
    struct Vote { double pitch,turn; float column; };
    std::vector<Vote> votes;
    std::vector<double> tilts, turns;
    for(auto [a,b]:points) {
        const double x=(a.x-429.5)/focal, y=(a.y-299.5)/focal;
        const double u=(b.x-429.5)/focal, v=(b.y-299.5)/focal;
        const double elevation=(s-y*c)/std::sqrt(1+x*x+y*y);
        const double arg=elevation*std::sqrt((1+u*u+v*v)/(1+v*v));
        if (!(std::abs(arg)<1)) continue;
        const double next=std::asin(arg)+std::atan(v);
        const double turn=(std::atan2(x,c+y*s)-std::atan2(u,std::cos(next)+v*std::sin(next)))/rad;
        if(std::abs(next/rad-pitch)>=15 || std::abs(turn)>=25) continue;
        votes.push_back({next/rad,turn,a.x});
        tilts.push_back(next/rad);
        turns.push_back(turn);
    }
    if (votes.size()<8) return {};
    const double tilt=Median(tilts), turn=Median(turns);
    if(expected && std::abs(turn-*expected)>3) return {};
    tilts.clear();
    std::array<bool,14> bins{};
    float lo=890,hi=0;
    for(auto v:votes) {
        if (std::abs(v.pitch-tilt)>=.18 || std::abs(v.turn-turn)>=.42) continue;
        lo=std::min(lo,v.column); hi=std::max(hi,v.column);
        bins[std::clamp(int(v.column/64),0,13)]=true;
        tilts.push_back(v.pitch);
    }
    if (tilts.size()<8 || tilts.size()<points.size()*.38 || hi-lo<140 ||
        std::count(bins.begin(),bins.end(),true)<3) return {};
    if(expected && (tilts.size()<15 || std::count(bins.begin(),bins.end(),true)<4))return {};
    return Reading{Median(tilts),int(tilts.size())};
}

Pairs Flow(const cv::Mat& a,const cv::Mat& b,bool reverse=false,bool dense=false) {
    Points src,dst,back;
    cv::goodFeaturesToTrack(a,src,dense?600:220,dense?.0002:.001,dense?7:11,cv::noArray(),5);
    if (src.size()<8) return {};
    std::vector<uchar> ok,rev;
    std::vector<float> err,err2;
    const cv::TermCriteria stop(3,20,.02);
    cv::calcOpticalFlowPyrLK(a,b,src,dst,ok,err,{21,21},3,stop,0,1.e-6);
    cv::calcOpticalFlowPyrLK(b,a,dst,back,rev,err2,{21,21},3,stop,0,1.e-6);
    Pairs pairs;
    for (size_t i=0;i<src.size();++i) {
        auto p=dst[i];
        if (!ok[i] || !rev[i] || err[i]>=10 || cv::norm(src[i]-back[i])>=.8 ||
            p.x<3 || p.y<3 || p.x>=b.cols-3 || p.y>=b.rows-3) continue;
        pairs.push_back(reverse ? Pair{p,src[i]} : Pair{src[i],p});
    }
    return pairs;
}

std::vector<int> Neighbors(const cv::Mat& a,const cv::Mat& b) {
    std::vector<std::vector<cv::DMatch>> matches;
    cv::BFMatcher().knnMatch(a,b,matches,2);
    std::vector<int> result(a.rows,-1);
    for (const auto& v:matches)
        if(v.size()==2 && v[0].distance<.82*v[1].distance) result[v[0].queryIdx]=v[0].trainIdx;
    return result;
}
}

std::optional<Reading> MatchTilt(const std::vector<PanPair>& points,double pitch,double turn) {
    Pairs matches;
    for(const auto& p:points)matches.push_back({p.before,p.after});
    return Estimate(matches,pitch,turn);
}

cv::Mat Strip(const cv::Mat& region) {
    if(region.empty() || region.depth()!=CV_8U || (region.channels()!=3 && region.channels()!=4))return {};
    cv::Mat gray,strip;
    cv::cvtColor(region,gray,cv::COLOR_BGR2GRAY);
    cv::resize(gray,strip,{890,97},0,0,cv::INTER_AREA);
    return strip;
}

void Tracker::Reference::Extract() {
    if(extracted)return;
    cv::SIFT::create(500,3,.004,14)->detectAndCompute(pixels,cv::noArray(),keys,descriptors);
    extracted=true;
}

std::optional<Reading> Tracker::Push(cv::Mat strip,Clock::time_point time,double initialPitch,
                                     const std::vector<PanPair>* liveTracks) {
    using namespace std::chrono_literals;
    if (strip.type()!=CV_8U || strip.size()!=cv::Size(890,97) || !(std::abs(initialPitch)<70))return {};
    Reference next{std::move(strip),time,initialPitch};
    if (history.empty()) {
        if (cv::countNonZero(next.pixels)==0) return {};
        history.push_back(std::move(next));
        return Reading{initialPitch,0};
    }
    const auto age=time-history.back().time;
    if (age<=Clock::duration::zero() || age>referenceLifetime) return {};
    std::optional<Reading> result;
    if(liveTracks && !liveTracks->empty()){
        Pairs pairs;
        for(const auto& p:*liveTracks)pairs.push_back({p.before,p.after});
        result=Estimate(pairs,history.back().pitch);
    }
    // Keep the last confirmed references through short occlusions. Recovery
    // runs off the render thread. Do not enqueue the frames it missed.
    for(size_t i=0;i<history.size() && !result;++i) {
        auto& ref=history[history.size()-1-i];
        if (time-ref.time>950ms) break;
        if(!i) result=Estimate(Flow(ref.pixels,next.pixels),ref.pitch);
        if (result || age<55ms) break;
        if(i<3) result=Estimate(Flow(next.pixels,ref.pixels,true),ref.pitch);
        // The live pan tracker has its own keyframe recovery. Do not exhaust
        // all five SIFT references for every frame of a prolonged occlusion.
        if(liveTracks)break;
        if(!result && !i) result=Estimate(Flow(next.pixels,ref.pixels,true,true),ref.pitch);
        if (result || age<=100ms) continue;
        ref.Extract();
        next.Extract();
        if (ref.keys.size()<8 || next.keys.size()<8) continue;
        const auto f=Neighbors(ref.descriptors,next.descriptors);
        const auto r=Neighbors(next.descriptors,ref.descriptors);
        Pairs pairs;
        for(int j=0;j<int(f.size());++j) {
            if(f[j]<0 || r[f[j]]!=j)continue;
            Pair pair{ref.keys[j].pt,next.keys[f[j]].pt};
            if(std::none_of(pairs.begin(),pairs.end(),[&](Pair p){return p.a==pair.a && p.b==pair.b;}))
                pairs.push_back(pair);
        }
        result=Estimate(pairs,ref.pitch);
    }
    if(!result || std::abs(result->pitch)>70) return {};
    next.pitch=result->pitch;
    history.push_back(std::move(next));
    if(history.size()>5)history.pop_front();
    return result;
}

double RefineHeading(const cv::Mat& minimap,double coarse) {
    if(minimap.empty() || minimap.depth()!=CV_8U || (minimap.channels()!=3 && minimap.channels()!=4) ||
       minimap.cols<100 || std::abs(minimap.rows-minimap.cols)>2 || !std::isfinite(coarse)) return coarse;
    // Subpixel fit about the measured fan centre. Both edges must agree.
    auto edge=[&](int sign)->std::optional<double> {
        cv::Mat1f xs(101,65), ys(101,65);
        const double scale=minimap.cols/246.;
        for(int i=0;i<101;i++) {
            const double a=(coarse+sign*32+(i-50)*.1)*rad;
            const double s=std::sin(a),c=std::cos(a);
            for(int j=0;j<65;j++) {
                xs(i,j)=float((125.96+s*(41+j))*scale-.5);
                ys(i,j)=float((126.69-c*(41+j))*scale-.5);
            }
        }
        cv::Mat pixels,gray;
        cv::remap(minimap,pixels,xs,ys,cv::INTER_LINEAR);
        cv::cvtColor(pixels,gray,cv::COLOR_BGR2GRAY);
        std::array<double,87> scores{};
        for(int i=0;i<87;i++) {
            auto a=gray.ptr<uchar>(i),b=gray.ptr<uchar>(i+14);
            for(int j=0;j<65;j++) scores[i]+=std::clamp((a[j]-b[j])*sign,-18,18);
        }
        const double peak=*std::max_element(scores.begin(),scores.end());
        if(peak<7*65) return {};
        double weight=0,sum=0;
        for(int i=0;i<87;i++) {
            const double v=std::max(0.,scores[i]-peak*.55);
            weight+=v*v;
            sum+=v*v*(i-43);
        }
        return coarse+sign*32+.1*sum/weight;
    };
    const auto left=edge(-1),right=edge(1);
    if(!left || !right || *right-*left<=61 || *right-*left>=67)return coarse;
    return std::fmod((*left+*right)*.5+360,360.);
}
}
