#pragma once
#include "Measurement.h"

namespace camera::zoom {
// A fixed-size in-game chest badge is easier to track than the moving
// character. Reject ambiguous targets and targets too close to the optical axis.
struct Pose {
    double x, y, heading;
};

class Tracker {
    cv::Mat reference;
    std::optional<cv::Point> last;
    const char* reason="initial";
public:
    const char* Status() const { return reason; }
    static cv::Rect Region(cv::Size s) {
        return {s.width/8,s.height/5,s.width*3/4,s.height*3/5};
    }

    std::optional<Pose> Read(const cv::Mat& scene,cv::Size size,double heading) {
        const auto area=Region(size);
        if (scene.size()!=area.size()) throw std::runtime_error("invalid zoom crop");
        cv::Mat gray,mask;
        cv::cvtColor(scene,gray,cv::COLOR_BGRA2GRAY);
        const double scale=hud::Layout::For(size).scale/1.6;
        cv::threshold(gray,mask,170,255,cv::THRESH_BINARY);
        std::vector<std::vector<cv::Point>> contours;
        cv::findContours(mask,contours,cv::RETR_LIST,cv::CHAIN_APPROX_SIMPLE);
        std::optional<cv::Point2d> center;
        for (const auto& c:contours) {
            const auto r=cv::boundingRect(c);
            if (std::abs(r.width/scale-54)>5 || std::abs(r.height/scale-54)>5 ||
                std::abs(r.width-r.height)>2 || cv::contourArea(c)<.70*r.area()) continue;
            const cv::Point2d p(r.x+(r.width-1)*.5,r.y+(r.height-1)*.5);
            if (std::abs(p.x+area.x-size.width*.5)<180*scale) continue;
            auto mean=[&](int x,int y,int w,int h) {
                return cv::mean(gray(cv::Rect(cvRound(p.x+x*scale),cvRound(p.y+y*scale),
                                              cvRound(w*scale),cvRound(h*scale))))[0];
            };
            if (mean(-11,-10,22,3)<175 || mean(-11,4,22,3)<165 ||
                mean(-10,-19,20,4)>120 || mean(-10,15,20,4)>120 ||
                mean(-4,0,8,3)>180) continue;
            if (center && cv::norm(p-*center)>3) { reason="ambiguous_badge"; return {}; }
            center=p;
        }
        if (!center && !last) { reason="no_initial_badge"; return {}; }
        // Match the same interior on every frame, independent of the background.
        // Even the corners of the square must be inside the 26 px radius.
        const int r=cvRound(scale*17);
        // The thin outer ring can disappear against changing illumination.
        // Only recover the same high-confidence interior within one step.
        const cv::Point p=center?cv::Point(cvRound(center->x),cvRound(center->y)):*last;
        const int pad=center?3:cvRound(32*scale);
        const cv::Rect crop(p.x-r,p.y-r,2*r+1,2*r+1);
        const cv::Rect search(crop.x-pad,crop.y-pad,crop.width+2*pad,crop.height+2*pad);
        if ((search&cv::Rect({},gray.size()))!=search) { reason="badge_at_edge"; return {}; }
        if (reference.empty()) reference=gray(crop).clone();
        if (reference.size()!=crop.size()) throw std::runtime_error("zoom size changed");
        cv::Mat scores;
        cv::matchTemplate(gray(search),reference,scores,cv::TM_CCOEFF_NORMED);
        cv::Point peak;
        double score=0;
        cv::minMaxLoc(scores,nullptr,&score,nullptr,&peak);
        if (score<(center?.87:.92) || peak.x<=0 || peak.x>=2*pad || peak.y<=0 || peak.y>=2*pad) {
            reason="badge_match_lost";
            return {};
        }
        auto offset=[&](cv::Point unit) {
            const double a=scores.at<float>(peak-unit), b=scores.at<float>(peak+unit);
            return 2*score-a-b>1e-5 ? .5*(b-a)/(2*score-a-b) : 0.;
        };
        last=p+peak-cv::Point(pad,pad);
        reason=center?"badge":"badge_interior";
        return Pose{last->x+area.x+offset({1,0}),last->y+area.y+offset({0,1}),heading};
    }
};

// Time is in microseconds on the same QPC clock as the captured frame.
// A requested notch is never counted as movement without visual confirmation.
struct Sweep {
    enum Phase { Home, In, Out, Done };
    Phase phase=Home;
    int sent=0, moved=0, still=0, inward=0, outward=0;
    std::optional<Pose> prior;
    Pose farEnd{}, nearEnd{};
    double center=0,scale=1;
    explicit Sweep(cv::Size client) : center(client.width*.5),scale(hud::Layout::For(client).scale/1.6) {}
    const char* Name() const { return phase==Home?"home":phase==In?"in":phase==Out?"out":"done"; }
    int Sign() const { return phase==Done?0:phase==In?1:-1; }
    double Progress(Pose p) const {
        const double a=farEnd.x-center, b=nearEnd.x-center;
        return (1-a/(p.x-center))/(1-a/b);
    }
    bool Accept(Pose p) {
        if (phase==Done) throw std::logic_error("completed sweep");
        if (!prior) { prior=p; return false; }
        const double dx=(p.x-prior->x)*(prior->x<center?-1:1)*Sign()/scale;
        const double dy=std::abs(p.y-prior->y)/scale;
        if (dx < -.65 || dx>28 || dy>10 || (dx<=.65 && dy>1.5))
            throw std::runtime_error("unexpected badge motion");
        const bool advanced=dx>.65;
        if (advanced) {
            ++moved;
            still=0;
            prior=p;
        } else ++still;
        if (still>=2) {
            if (phase==Home) {
                farEnd=p;
                phase=In;
            } else if (phase==In) {
                if (moved<5 || std::abs(farEnd.x-p.x)<15*scale)
                    throw std::runtime_error("no confirmed zoom range");
                inward=moved;
                nearEnd=p;
                phase=Out;
            } else {
                outward=moved;
                const double error=std::hypot(p.x-farEnd.x,p.y-farEnd.y);
                if (error>2*scale || inward!=outward)
                    throw std::runtime_error("round trip mismatch in="+std::to_string(inward)+
                        " out="+std::to_string(outward)+" end_error_px="+std::to_string(error));
                phase=Done;
            }
            prior=p;
            sent=moved=still=0;
        }
        return advanced;
    }
    void Sent() {
        if (!prior || phase==Done || sent>=64) throw std::logic_error("invalid wheel request");
        ++sent;
    }
};

template<class Record>
bool AcceptAndRecord(Sweep& sweep,Pose pose,Record record) {
    const bool initial=!sweep.prior;
    bool moved=false;
    try { moved=sweep.Accept(pose); }
    catch (const std::runtime_error&) {
        record("rejected");
        throw;
    }
    record(initial?"initial":moved?"moved":"unchanged");
    return moved;
}

// Several independent post-input frames, including a minimum delay for the
// game to respond. Give apparent non-responses extra time before counting them.
struct Stable {
    Tick start, since=0, last=0;
    int frames=0;
    Pose anchor{};
    void Miss() { frames=0; }
    bool Add(Tick when,Pose p,const Sweep& sweep) {
        if (when<=last || when<=start) return false;
        if (!frames || when-last>200000 || std::hypot(p.x-anchor.x,p.y-anchor.y)>.48*sweep.scale) {
            since=when;
            anchor=p;
            frames=0;
        }
        ++frames;
        last=when;
        const bool same=!sweep.prior || std::abs(p.x-sweep.prior->x)<=.65*sweep.scale;
        return when-start >= (same?1200000:700000) && when-since>=300000 && frames>=5;
    }
};
}
