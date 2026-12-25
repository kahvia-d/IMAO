#include "Runtime/VisualPitch.h"
#include "Runtime/PanTracker.h"
#include "Runtime/FlightPitch.h"
#include <opencv2/imgproc.hpp>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace DirectionHud::Vision;
using namespace std::chrono_literals;

void Check(bool value, const char* name) { if (!value) throw std::runtime_error(name); }

void TestFlight() {
    // Pinhole projection of unrelated landmarks at different depths.
    // Move forward one metre and rotate about the camera's right axis.
    const auto scene=[](double tilt,double forward) {
        std::vector<PanPair> pairs;
        for(int x=-336;x<=336;x+=28)for(int y=-265;y<-125;y+=21) {
            const double z=70+((x+350)*3-y)%165;
            const double X=x*z/640,Y=y*z/640;
            const double Z=(z-forward)*std::cos(tilt)-Y*std::sin(tilt);
            const double V=Y*std::cos(tilt)+(z-forward)*std::sin(tilt);
            cv::Point2f a(float(429.5+x),float(299.5+y));
            cv::Point2f b(float(429.5+640*X/Z),float(299.5+640*V/Z));
            pairs.push_back({a,b});
        }
        return pairs;
    };
    auto translated=scene(0,1);
    const auto steady=SolveFlightFlow(translated);
    Check(steady && std::abs(steady->vertical)<.01,"forward translation is not pitch");
    auto turning=scene(-.005,1);
    for(size_t i=0;i<turning.size();i+=7)turning[i].after={300,115};
    const auto tilt=SolveFlightFlow(turning);
    Check(tilt && std::abs(tilt->vertical+3.2)<.08,"tilt amid parallax and outliers");
    Check(!SolveFlightFlow(scene(0,0)) && !SolveFlightFlow(scene(.004,0)) &&
          !SolveFlightFlow(scene(0,-1)),"static, pure turn and contraction cannot seed flight");
    const auto start=Clock::time_point(10s);
    FlightPitch flight,duplicate,sideways,walking;
    PanResult view;
    for(int i=0;i<=45;++i) {
        const auto now=start+40ms*i;
        const int sample=i-i%3;
        const Location pos{0.,-double(sample),350.-sample*.1};
        const auto at=start+40ms*sample;
        Check(!duplicate.Observe(now,pos,start,0),"repeated observation cannot establish speed");
        Check(!walking.Observe(now,Location{0.,-sample*.3,350.},at,0),"running remains on ground model");
        if(sideways.Observe(now,pos,at,90))
            Check(!sideways.Step(now,translated).view,"no calibration looking across travel");
        if(flight.Observe(now,pos,at,0))view=flight.Step(now,translated);
    }
    Check(view.source==Source::Flight && view.view && std::abs(view.view->pitch+5.71059)<.05 &&
          std::abs(view.southSpeed+25)<.01 && view.horizontalFov>fov,"slope and parallax agree");
    auto down=flight.Step(start+1840ms,scene(-.005,1));
    Check(down.view && down.view->pitch<view.view->pitch-.1,"follow a downward rotation");
    Check(!flight.Step(start+1880ms,{}).view && !flight.Step(start+1920ms,translated).view,
          "no stale flight pose after obscuration");
    Check(!flight.Observe(start+3s,{},start+1800ms,0),"flight state expires");
}

void TestBankedView() {
    // Rotate the world about vertical, expressed in the tilted camera's
    // coordinates, while moving forward. The camera itself has zero roll.
    for(double pitch:{-.31,.23})for(double yaw:{-.055,.055}) {
        const cv::Vec3d axis(0,std::cos(pitch),-std::sin(pitch));
        std::vector<PanPair> scene;
        for(int y=-270;y<-125;y+=14)for(int x=-350;x<=350;x+=17) {
            const double z=50+((x+350)*3-y)%150;
            const cv::Vec3d a(x*z/640,y*z/640,z-1.);
            const cv::Vec3d b=std::cos(yaw)*a+std::sin(yaw)*axis.cross(a)+
                (1-std::cos(yaw))*axis.dot(a)*axis;
            cv::Point2f after(float(429.5+640*b[0]/b[2]),float(299.5+640*b[1]/b[2]));
            if(cv::Rect2f(0,0,890,190).contains(after))
                scene.push_back({{float(429.5+x),float(299.5+y)},after});
        }
        const auto turn=SolveFlightFlow(scene);
        Check(turn && turn->forward && std::abs(turn->vertical)<.25,
              "yaw at nonzero pitch keeps forward flight locked");
        Check(std::abs(std::atan(-turn->spin/turn->horizontal)-pitch)<.02,
              "optical-axis component recovers tilt for either turn direction");
    }
}

void TestPan() {
    Check(PanRegion({2560,1440})==cv::Rect(420,120,1780,380),"extended scenery");
    constexpr double rad=CV_PI/180;
    const double f=640/std::tan(37*rad);
    for (double delta:{-14.,12.}) for (double pitch:{-23.,-6.,11.}) {
        std::vector<PanPair> pairs;
        // Independently project the same distant landmarks through two cameras.
        auto project=[&](double az,double el,double heading,double tilt) {
            double h=(az-heading)*rad,p=tilt*rad,y=std::tan(el*rad);
            double z=std::cos(h)*std::cos(p)+y*std::sin(p);
            return cv::Point2f(float(429.5+f*std::sin(h)/z),
                float(299.5-f*(y*std::cos(p)-std::cos(h)*std::sin(p))/z));
        };
        for(int az=-24;az<=24;az+=2) for(int el=6;el<=14;el+=2) {
            auto a=project(az,pitch+el,0,pitch);
            auto b=project(az,pitch+el,delta,pitch-2);
            if(cv::Rect2f(0,0,890,190).contains(a) && cv::Rect2f(0,0,890,190).contains(b))
                pairs.push_back({a,b});
        }
        for(size_t i=0;i<pairs.size();i+=5) pairs[i].after={430,90};
        auto m=SolvePan(pairs,delta);
        Check(m && std::abs(m->pitch-(pitch-2))<.05 && std::abs(m->yaw-delta)<.05,"absolute pitch from turn");
        Check(!SolvePan(pairs,-delta),"minimap conflict");
        Check(!SolvePan(pairs,0),"no turn");
        for(auto& pair:pairs) pair.after=pair.before;
        Check(!SolvePan(pairs,delta),"static scene cannot invent tilt");
    }
    PanTracker pan;
    const auto start=Clock::now();
    cv::Mat scene(190,890,CV_8U);
    cv::RNG(123).fill(scene,cv::RNG::UNIFORM,0,255);
    Check(!pan.Push(scene,start,70,{}).view,"no implicit pitch");
    Check(!pan.Push(scene,start+220ms,70,{}).view,"static cannot seed");
    auto seeded=pan.Push(scene,start+250ms,70,{},-7.5);
    Check(seeded.view && seeded.view->inliers==0,"manual seed waits for match");
    auto locked=pan.Push(scene,start+290ms,70,{});
    Check(locked.view && locked.view->inliers>=8,"manual tracking");
    Check(!pan.Push(scene,start+290ms,70,{}).view,"duplicate timestamp");
    Check(!pan.Push(scene,start+3s,70,{}).view,"stale calibration");
    pan.Clear();
    Check(!pan.Push(scene,start+3100ms,70,{}).view,"forget after focus change");

    // Move a textured background through a camera yaw. Neither the manual
    // reset angle nor any target coordinates are supplied to the live tracker.
    pan.Clear();
    const double p=-13*rad,c=std::cos(p),s=std::sin(p);
    const cv::Matx33d K(f,0,429.5,0,-f,299.5,0,0,1);
    const cv::Matx33d B(1,0,0,0,c,s,0,-s,c);
    PanResult sample;
    for(int i=0;i<=8;i++) {
        double d=std::min(i,6)*1.25*rad;
        cv::Matx33d yaw(std::cos(d),0,-std::sin(d),0,1,0,std::sin(d),0,std::cos(d));
        cv::Mat next;
        cv::warpPerspective(scene,next,K*B.t()*yaw*B*K.inv(),scene.size());
        sample=pan.Push(next,start+std::chrono::milliseconds(34*i),
                        std::fmod(357.+d/rad,360.),{});
    }
    Check(sample.view && sample.view->inliers>=8 && std::abs(sample.view->pitch+13)<1.,
        "acquire from scenery across north without recenter");
    auto lost=pan.Push(cv::Mat::zeros(scene.size(),CV_8U),start+320ms,5,{});
    Check(!lost.view,"no projection through occlusion");
    pan.Clear();
    Check(!pan.Push(scene,start+350ms,5,{}).view,"no state across sessions");
}

void SelfTest() {
    Check(Region({2560,1440})==cv::Rect(420,120,1780,194), "strip boundaries");
    Check(Region({800,600}).empty(), "unsupported viewport");
    cv::Mat image(194,1780,CV_8UC4);
    cv::RNG rng(834);
    rng.fill(image,cv::RNG::UNIFORM,0,255);
    const auto a=Strip(image);
    Check(a.size()==cv::Size(890,97) && a.type()==CV_8U, "strip shape");
    cv::Mat b;
    cv::Mat transform=(cv::Mat_<double>(2,3)<<1,0,1,0,1,2);
    cv::warpAffine(a,b,transform,a.size());
    const auto t=Clock::now();
    Tracker tracker;
    Check(tracker.Push(a,t,-7.5)->pitch==-7.5, "recenter");
    Check(!tracker.Push(cv::Mat::zeros(a.size(),CV_8U),t+40ms,0), "occlusion");
    auto r=tracker.Push(b,t+100ms,0);
    Check(r && r->inliers>=8 && r->pitch > -7.46 && r->pitch < -7.26,"recovery and pitch sign");
    Check(!tracker.Push(b,t+100ms,0),"no duplicate frames");
    Check(!tracker.Push(b,t+2s,0),"expired reference");
    tracker.Clear();
    Check(tracker.Push(a,t+3s,-4)->pitch==-4,"reset");
    Check(!tracker.Push(cv::Mat(),t+4s,0),"no strip");
    Check(RefineHeading(cv::Mat::zeros(246,246,CV_8UC4),64)==64, "no fabricated fan");
}

void Replay(const char* path,int stride,int offset) {
    std::ifstream f(path,std::ios::binary);
    Check(bool(f) && stride>0 && offset>=0 && offset<stride,"bad replay arguments");
    const auto t=Clock::now();
    Tracker tracker;
    std::cout<<"frame,pitch,inliers,cost_ms\n";
    for(int i=0;;i++) {
        cv::Mat a(97,890,CV_8U);
        f.read(reinterpret_cast<char*>(a.data),a.total());
        if (!f) { Check(f.eof() && !f.gcount() && i>0,"truncated footage");break; }
        if(i%stride!=offset)continue;
        const auto start=Clock::now();
        auto m=tracker.Push(a,t+std::chrono::microseconds(i*1000000LL/60),resetPitch);
        const double ms=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        std::cout<<i<<',';
        if(m)std::cout<<m->pitch;
        std::cout<<','<<(m?m->inliers:0)<<','<<ms<<'\n';
    }
}

void ReplayPan(const char* path) {
    std::ifstream f(path,std::ios::binary);
    Check(bool(f),"open pan recording");
    const auto start=Clock::now();
    PanTracker tracker;
    std::cout<<"frame,pitch,source,cost_ms\n";
    for(int i=0;;++i) {
        double inputs[4];
        f.read(reinterpret_cast<char*>(inputs),sizeof inputs);
        if (!f) {Check(f.eof() && !f.gcount() && i>0,"truncated pan header"); break;}
        cv::Mat image(190,890,CV_8U);
        f.read(reinterpret_cast<char*>(image.data),image.total());
        Check(bool(f),"truncated pan frame");
        Location pos{inputs[0],inputs[1],inputs[2]};
        auto t=Clock::now();
        auto r=tracker.Push(image,start+std::chrono::microseconds(i*1000000LL/30),inputs[3],pos);
        double ms=std::chrono::duration<double,std::milli>(Clock::now()-t).count();
        std::cout<<i*2<<',';
        if (r.view && r.view->inliers) std::cout<<r.view->pitch;
        std::cout<<','<<int(r.source)<<','<<ms<<'\n';
    }
}

int main(int argc,char** argv) try {
    cv::setNumThreads(1);
    SelfTest();
    TestPan();
    TestFlight();
    TestBankedView();
    if(argc==3 && std::string(argv[1])=="--pan") ReplayPan(argv[2]);
    else if(argc==4) Replay(argv[1],std::stoi(argv[2]),std::stoi(argv[3]));
    else Check(argc==1,"usage: [grayscale-strip-file stride offset]");
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
