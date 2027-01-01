#pragma once
#include "DirectionCue.h"
#include "AnchorAlignment.h"
#include "MarkerElevation.h"
#include "NavigationHeight.h"
#include <array>
#include <chrono>

namespace DirectionHud {
// A session starts with the lens fully pulled back. Zoom estimates are
// deliberately local to the active game, not persisted across focus loss.
struct CameraView {
    double pitch;
    double travel; // 0 = far, 1 = near
    double horizontalFov=68.;
    // Only populated by a visually confirmed, forward flight track.
    double eastSpeed=0,southSpeed=0;
    double rightOffset=0; // player pivot to the right of the optical axis, metres
    AnchorAlignment adjustment{};
    AnchorPivot pivot = AnchorPivot::Surveyed;
    AnchorHeading bearing{};
    double Arm() const { return 6.3 - 5.6*travel; }
    double Lift() const {
        // Static scene correspondences at 2560x1440 expand about y=706
        // at 55% and y=673 at full travel. Convert these deviations from
        // y=720 to camera-up metres (delta arm * pixel shift / focal).
        // The animated in-game badge is not a world-space reference.
        return travel <= .55 ? .023*travel/.55 : .023+(.140-.023)*(travel-.55)/.45;
    }
};

// Field-test assumptions at sensitivity 50. A reset is a camera reference,
// never position evidence. All measurements live on the overlay thread.
struct CameraInput {
    double motion,travel;
    std::optional<double> recentered;
};

class PitchEstimate {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr double degreesPerCount = .0466;
    static constexpr double resetDegrees = -10.;

    void Forget() { resetAt.reset(); wheel=0; }
    void Recenter(Clock::time_point now) { resetAt=now; pitch=resetDegrees; }
    bool Settling(Clock::time_point now) const {
        return resetAt && now<*resetAt+std::chrono::milliseconds(1600);
    }
    double Travel() const { return double(wheel)/fullRange; }
    void Wheel(int delta) {
        // One normal detent is 120 units. Keep fractional and coalesced
        // reports. A recenter resets tilt alone, not the user's zoom.
        wheel=std::clamp(wheel+std::clamp(delta,-fullRange,fullRange),0,fullRange);
    }
    void Move(Clock::time_point now, long dy) {
        if (!resetAt || now < *resetAt + std::chrono::milliseconds(300)) return;
        pitch-=dy*degreesPerCount;
        // At a camera stop we can no longer know which deltas the game ignored.
        if (std::abs(pitch)>80.) resetAt.reset();
    }
    std::optional<double> Read(Clock::time_point now) const {
        if (!resetAt || Settling(now)) return {};
        return pitch;
    }
    std::optional<CameraView> View(Clock::time_point now) const {
        if (auto tilt=Read(now)) return CameraView{*tilt,Travel()};
        return {};
    }
private:
    static constexpr int fullRange=45*120;
    int wheel=0;
    std::optional<Clock::time_point> resetAt;
    double pitch=resetDegrees;
};

// A display-only check for sustained travel. The ordinary guard can fail
// to acquire at 10 Hz if every step is outside its walking budget. Test the
// newest *measurement* against a line fitted to earlier fixes only. Never
// publish that prediction, modify a timestamp or seed the ordinary guard.
class ForwardTravel {
    using Fix = NavigationHeight::Fix;
    using Time = NavigationHeight::Clock::time_point;
    std::array<Fix,4> samples{};
    size_t count = 0;

    static double seconds(Time a, Time b) {
        return std::chrono::duration<double>(a-b).count();
    }
public:
    bool Matches(const Fix& fix, Time now, std::optional<double> heading) {
        using namespace std::chrono_literals;
        if (!fix.Fresh(now) || !std::isfinite(fix.x) || !std::isfinite(fix.y)) return false;
        const auto& last = samples.back();
        if (count && fix.at < last.at) return false;
        if (!count || fix.at != last.at) {
            if (count && (fix.at-last.at > 180ms || fix.at-last.at < 50ms ||
                std::abs(double(fix.z)-last.z) > 2+24*seconds(fix.at,last.at))) count=0;
            std::move(samples.begin()+1,samples.end(),samples.begin());
            samples.back()=fix;
            count=std::min(count+1,samples.size());
        } else if (fix.x!=last.x || fix.y!=last.y || fix.z!=last.z) return false;
        if (count<samples.size() || !heading || !std::isfinite(*heading) || now-fix.at>200ms ||
            fix.at-samples.front().at<250ms) return false;

        double mx=0, my=0, mt=0;
        for (int i=0;i<3;++i) {
            mx+=samples[i].x/3;
            my+=samples[i].y/3;
            mt+=seconds(samples[i].at,fix.at)/3;
        }
        double vx=0, vy=0, variance=0;
        for (int i=0;i<3;++i) {
            const double t=seconds(samples[i].at,fix.at)-mt;
            vx+=(samples[i].x-mx)*t;
            vy+=(samples[i].y-my)*t;
            variance+=t*t;
        }
        vx/=variance;
        vy/=variance;
        const double speed=std::hypot(vx,vy);
        if (!(speed>22 && speed<65) ||
            std::abs(std::remainder(std::atan2(vx,-vy)/rad-*heading,360.))>25) return false;
        for (int i=0;i<4;++i) {
            const auto& s=samples[i];
            const double t=seconds(s.at,fix.at)-mt;
            if (std::hypot(s.x-mx-vx*t,s.y-my-vy*t) > (i==3 ? 1.6 : 1.25)) return false;
            if (i && (s.x-samples[i-1].x)*vx+(s.y-samples[i-1].y)*vy<=.5*speed) return false;
        }
        return true;
    }
};

// Additional on-foot continuity check for drawing a precise anchor only.
// Never feed a held fix back to localization or to route completion.
class AnchorPositionGuard {
    using Fix=NavigationHeight::Fix;
    // Height-only readouts can be 270-350 ms apart. Give identical XYZ
    // observations one interval plus delivery time, without retiming them.
    static constexpr std::chrono::milliseconds stationaryWindow{400};
    std::optional<Fix> previous;
    ForwardTravel travel;
    NavigationHeight::Clock::time_point lastForward{};
    bool confirmed=false, stationary=false;
public:
    // A fast-only observation must never become a walking interpolation
    // origin or be followed by an older held reading when the view changes.
    bool ForwardOnly(const std::optional<Fix>& fix) const {
        return fix && lastForward!=NavigationHeight::Clock::time_point{} && fix->at==lastForward;
    }
    std::optional<Fix> Update(const std::optional<Fix>& input, NavigationHeight::Clock::time_point now,
                              const std::optional<CameraView>& camera={},
                              std::optional<double> heading={}) {
        using namespace std::chrono_literals;
        if (previous && !previous->Fresh(now)) { previous.reset(); confirmed=false; }
        if (input && input->Fresh(now) && std::isfinite(input->x) && std::isfinite(input->y) &&
            (!previous || input->at>previous->at)) {
            stationary=false;
            if (!previous || (!confirmed && input->at-previous->at>stationaryWindow)) {
                previous=input;
                confirmed=false;
            } else {
                const double dt=std::chrono::duration<double>(input->at-previous->at).count();
                const double dx=input->x-previous->x,dy=input->y-previous->y;
                // Allow only an independently corroborated, short continuation.
                // Neither a new speed alone nor a held coordinate buys extra time.
                const double speed=camera ? std::hypot(camera->eastSpeed,camera->southSpeed) : 0;
                const bool continuing=confirmed && speed>18 && speed<42 && dt<=.4 &&
                    std::hypot(dx-camera->eastSpeed*dt,dy-camera->southSpeed*dt)<=1.6;
                if ((std::hypot(dx,dy)<=2+22*dt || continuing) &&
                    std::abs(double(input->z)-previous->z)<=2+24*dt) {
                    stationary=input->x==previous->x && input->y==previous->y && input->z==previous->z;
                    previous=input;
                    confirmed=true;
                } else if (!confirmed) previous=input;
            }
        }
        if (input && travel.Matches(*input,now,camera ? heading : std::nullopt) &&
            input->at>=lastForward && (!previous || previous->at<input->at ||
                                      (!confirmed && previous->at==input->at))) {
            lastForward=input->at;
            return input;
        }
        if (confirmed && previous && previous->at>=lastForward &&
            now-previous->at<=(stationary ? stationaryWindow : 200ms)) return previous;
        return {};
    }
};

struct Anchor {
    double x, y;
    int distance;
};

// Project the actual height, including small offsets suppressed by the arrow.
// The world axes here are east, south, up. Back the camera away from the
// character pivot along its viewing axis; never reflect points from behind it.
inline std::optional<Anchor> ProjectOffset(int width, int height, double east, double south,
        double headingDegrees, CameraView camera, double dz) {
    if (width<=0 || height<=0 || !std::isfinite(dz) || !(camera.travel>=0 && camera.travel<=1) ||
        !std::isfinite(headingDegrees) || !std::isfinite(camera.pitch) || !std::isfinite(camera.rightOffset) ||
        !std::isfinite(east) || !std::isfinite(south)) return {};
    // Approximate fit to the two zoom endpoints at the surveyed chest.
    const double horizontalFov=camera.horizontalFov;
    if (!(horizontalFov>0 && horizontalFov<180)) return {};
    constexpr double pivotAbovePlayer=.6;
    const double horizontal=std::hypot(east,south);
    const double yaw=std::remainder(std::atan2(east,-south)-headingDegrees*rad,2*std::numbers::pi);
    const double pitch=camera.pitch*rad;
    const double forward=horizontal*std::cos(yaw);
    const double right=horizontal*std::sin(yaw)+camera.rightOffset;
    const double up=dz-pivotAbovePlayer;
    const double along=forward*std::cos(pitch)+up*std::sin(pitch);
    const double vertical=up*std::cos(pitch)-forward*std::sin(pitch)-camera.Lift();
    const double distance=std::hypot(horizontal,dz);
    if (along<=0 || distance<3 || distance>100000) return {};
    const double focal=width*.5/std::tan(horizontalFov*.5*rad);
    const double scale=focal/(along+camera.Arm());
    const double x=width*.5+right*scale, y=height*.5-vertical*scale;
    const double ui=std::max(.8,std::min(width/1920.,height/1080.));
    if (x<54*ui || x>width-54*ui || y<66*ui || y>height-20*ui) return {};
    return Anchor{x,y,int(std::lround(distance))};
}

// Also used by the synthetic, fixed-zoom geometry previews.
inline std::optional<Anchor> ProjectAnchor(int width, int height, double east, double south,
        double headingDegrees, double pitchDegrees, MarkerElevation target, std::optional<int> z) {
    if (!target.Usable() || !z) return {};
    return ProjectOffset(width,height,east,south,headingDegrees,{pitchDegrees,0},target.centimeters*.01-*z);
}

inline std::optional<Anchor> ProjectWorldAnchor(int width,int height,double heading,CameraView camera,
        std::string_view id,MarkerElevation verified,const std::optional<NavigationHeight::Fix>& player,
        NavigationHeight::Clock::time_point now,const std::optional<NavigationHeight::Fix>& readout={},
        AnchorPosition* resolvedTarget=nullptr) {
    if (!player || !player->Fresh(now)) return {};
    const auto target=LookupAnchorPosition(id,verified);
    if (!target) return {};
    // Minimap interpolation can move the display point off its integer
    // cell. Only the original observation at the same time defines that cell.
    const auto& source=readout && readout->at==player->at ? *readout : *player;
    const auto a=camera.adjustment.Resolve(camera.pivot,source.x,source.y,source.at,now);
    // Let the display predictor reuse this verified point. The output
    // is written only on success, after the same frustum and depth tests.
    auto result=ProjectOffset(width,height,target->x-player->x-a.east,target->y-player->y-a.south,
                         heading+a.yaw,camera,target->z-player->z-a.up);
    if (result && resolvedTarget) *resolvedTarget=*target;
    return result;
}
}
