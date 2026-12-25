#pragma once
#include "NavigationHeight.h"
#include <algorithm>
#include <deque>

namespace DirectionHud {
// The overlay shares one swap chain. Request a second presentation only while
// drawing the anchor. Leave capture, OCR, registration and PresentInterval alone.
class AnchorPacing {
    using Clock=NavigationHeight::Clock;
    Clock::time_point retry{};
    int overBudget=0;
public:
    bool Fast(bool visible, Clock::time_point start, Clock::time_point end) {
        using namespace std::chrono_literals;
        if (!visible || start<retry) { overBudget=0; return false; }
        if (end-start>20ms) ++overBudget; else overBudget=0;
        if (end-start>=100ms || overBudget>=3) {
            retry=end+2s;
            overBudget=0;
            return false;
        }
        return true;
    }
};

// An already registered minimap reports target minus player, in world metres.
// Only differences between registrations are meaningful here: the map pin
// and the surveyed target can have different absolute positions.
class AnchorMotion {
    using Clock=NavigationHeight::Clock;
    using Fix=NavigationHeight::Fix;
    struct Sample { Clock::time_point at; double east, south; };
    std::deque<Sample> samples;
    std::optional<Fix> origin;
    bool walking=false;
public:
    std::optional<Fix> Update(std::optional<Fix> reading, std::optional<Fix> checked,
            Clock::time_point captured, Clock::time_point now, double east, double south, bool registered) {
        using namespace std::chrono_literals;
        // Never infer a new observation from a repeated render or a held image.
        if (!registered || now<captured || now-captured>100ms ||
            !std::isfinite(east) || !std::isfinite(south)) {
            samples.clear();
            return checked;
        }
        if (!samples.empty()) {
            const auto& last=samples.back();
            const auto dt=captured-last.at;
            const double step=std::hypot(last.east-east,last.south-south);
            if (dt<0ms || dt>100ms || step>1.5+22*std::chrono::duration<double>(dt).count())
                samples.clear();
        }
        if (samples.empty() || samples.back().at<captured) samples.push_back({captured,east,south});
        while (samples.front().at+480ms<captured) samples.pop_front();
        if (checked && (!origin || checked->at>origin->at)) {
            walking=origin && checked->at-origin->at<=400ms &&
                (checked->x!=origin->x || checked->y!=origin->y || checked->z!=origin->z);
            origin=checked;
        }
        // An OCR rejection, including a newer spike, must not extend the guard.
        if (!origin || !reading || origin->at!=reading->at || !walking ||
            now<origin->at || now-origin->at>400ms || captured<=origin->at) return checked;
        const auto distance=[&](const Sample& s){return std::chrono::abs(s.at-origin->at);};
        const auto it=std::min_element(samples.begin(),samples.end(),
            [&](const Sample& a,const Sample& b){return distance(a)<distance(b);});
        if (distance(*it)>65ms || it->at==captured) return checked;
        const double dx=it->east-samples.back().east, dy=it->south-samples.back().south;
        const double elapsed=std::chrono::duration<double>(captured-it->at).count();
        if (std::hypot(dx,dy)>1.5+22*elapsed) return checked;
        // Preserve the original timestamp and height. Only the renderer sees this copy.
        return Fix{origin->z,origin->at,origin->x+dx,origin->y+dy};
    }
};

// Horizontal lead only. Use capture timestamps for velocity, so a second
// presentation of the same camera frame never looks like a sudden stop.
class AnchorLead {
    using Clock=NavigationHeight::Clock;
    Clock::time_point at{};
    double previous=0, speed=0;
    bool ready=false;
public:
    double Update(double x, Clock::time_point sample, Clock::time_point now, double scale) {
        using namespace std::chrono_literals;
        if (!std::isfinite(x) || !(scale>0) || sample>now || now-sample>80ms) {
            *this={};
            return x;
        }
        const auto dt=sample-at;
        if (!ready || dt<0ms || dt>90ms) speed=0;
        else if (dt>0ms) {
            const double delta=(x-previous)/scale;
            const double velocity=delta/std::chrono::duration<double>(dt).count();
            if (std::abs(delta)<1.5 || std::abs(delta)>85 || speed*velocity<0) speed=0;
            else speed=.55*speed+.45*std::clamp(velocity,-1700.,1700.);
        }
        if (!ready || sample!=at) { at=sample; previous=x; ready=true; }
        const double age=std::chrono::duration<double>(now-sample).count();
        const double lead=std::clamp(.054+age,.054,.090);
        return x+scale*std::clamp(speed*lead,-95.,95.);
    }
};

// Filter the final horizontal screen coordinate, never the measured poses.
// A single large correction can be an OCR step, so only follow a fast pan
// aggressively after multiple steps in the same direction.
class AnchorStabilizer {
    using Clock=NavigationHeight::Clock;
    struct Sample { Clock::time_point at; double x; };
    std::deque<Sample> history;
    double position=0, velocity=0;
public:
    double Update(double x, Clock::time_point now, double scale) {
        using namespace std::chrono_literals;
        if (!std::isfinite(x) || !(scale>0)) { history.clear(); return x; }
        const double input=x/scale; // tuning in 2560-wide pixels
        if (history.empty() || now<=history.back().at || now-history.back().at>90ms ||
            std::abs(input-history.back().x)>480) {
            history.clear();
            history.push_back({now,input});
            position=input;
            velocity=0;
            return x;
        }
        const double dt=std::chrono::duration<double>(now-history.back().at).count();
        history.push_back({now,input});
        while (now-history.front().at>112ms) history.pop_front();
        double path=0, largest=0;
        for (size_t i=1;i<history.size();++i) {
            const double step=std::abs(history[i].x-history[i-1].x);
            path+=step;
            largest=std::max(largest,step);
        }
        double pan=0;
        if (now-history.front().at>60ms && path>6) {
            const double consistency=std::abs(input-history.front().x)/path;
            pan=std::clamp((consistency-.6)*3,0.,1.)*std::clamp((path-largest-6)/18,0.,1.);
        }
        // Exact critical damping step. No frame-rate dependent per-frame gain.
        const double error=input-position;
        const double rate=23+28*std::clamp((std::abs(error)-36)/135,0.,1.)+30*pan;
        if (velocity*error<0) velocity=0;
        const double decay=std::exp(-dt*rate);
        const double change=(velocity-rate*error)*dt;
        const double next=input+(change-error)*decay;
        velocity=(velocity-rate*change)*decay;
        position=std::clamp(next,std::min(input,position),std::max(input,position));
        if (position==input) velocity=0;
        return position*scale;
    }
};
}
