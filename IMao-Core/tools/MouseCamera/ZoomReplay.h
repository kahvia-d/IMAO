#pragma once
#include "ZoomSweep.h"
#include <source_location>

namespace camera::zoom {
inline int CheckImages(wchar_t** files) {
    Tracker tracker;
    cv::Size size{};
    Pose samples[3]{};
    for (int i=0;i<3;++i) {
        std::ifstream in(std::filesystem::path(files[i]),std::ios::binary);
        if (!in) throw std::runtime_error("cannot open image");
        std::vector<uchar> bytes(std::istreambuf_iterator<char>{in},{});
        const auto frame=cv::imdecode(bytes,cv::IMREAD_COLOR);
        if (frame.empty() || (i && frame.size()!=size)) throw std::runtime_error("inconsistent images");
        size=frame.size();
        const auto yaw=DirectionHud::CameraHeading(frame(hud::MapBox(size,hud::kMinimap)));
        if (!yaw || (i && std::abs(std::remainder(*yaw-samples[0].heading,360.))>1.5))
            throw std::runtime_error("missing or inconsistent heading");
        auto p=tracker.Read(frame(Tracker::Region(size)),size,*yaw);
        if (!p) throw std::runtime_error("no unique chest badge in image "+std::to_string(i+1));
        samples[i]=*p;
        std::cout<<std::fixed<<std::setprecision(3)<<"sample "<<i<<" x="<<p->x<<" y="<<p->y<<" yaw="<<p->heading<<'\n';
    }
    Sweep sweep(size);
    sweep.farEnd=samples[0];
    sweep.nearEnd=samples[2];
    const double a=samples[0].x-sweep.center, b=samples[1].x-sweep.center, c=samples[2].x-sweep.center;
    if (!(a/b>0 && a/b<1 && b/c>0 && b/c<1)) throw std::runtime_error("expected far, middle, near");
    std::cout<<"estimated forward progress="<<100*sweep.Progress(samples[1])<<"%\n";
    return 0;
}

inline int SelfTest() {
    const cv::Size size(2560,1440);
    const auto require=[](bool ok,std::source_location at=std::source_location::current()) {
        if (!ok) throw std::runtime_error("zoom replay assertion failed at line "+std::to_string(at.line()));
    };
    auto reject=[&](auto action) {
        try { action(); } catch (const std::runtime_error&) { return; }
        throw std::runtime_error("invalid zoom accepted");
    };
    Tracker tracker;
    require(!tracker.Read(cv::Mat::zeros(Tracker::Region(size).size(),CV_8UC4),size,0));
    auto fixture=[&](int x,bool ring,bool multiple=false) {
        cv::Mat image(Tracker::Region(size).size(),CV_8UC4,cv::Scalar::all(60));
        auto mark=[&](cv::Point p) {
            if (ring) cv::circle(image,p,27,cv::Scalar::all(240),2);
            for (int y:{-9,5})
                cv::line(image,p+cv::Point(-12,y),p+cv::Point(12,y),cv::Scalar::all(245),4);
        };
        mark({x,300});
        if (multiple) mark({450,300});
        return tracker.Read(image,size,73);
    };
    require(!fixture(1300,false));
    const auto original=fixture(1300,true);
    require(original.has_value());
    const auto recovered=fixture(1305,false);
    require(recovered && std::abs(recovered->x-original->x-5)<.1);
    require(!fixture(1390,false) && !fixture(1305,true,true));
    require(!tracker.Read(cv::Mat::zeros(Tracker::Region(size).size(),CV_8UC4),size,0));
    const Pose start{1620,609,73};
    for (int n:{42,45,46}) for (int side:{-1,1}) for (int initial:{0,23,n}) {
        Sweep sweep(size);
        int pos=initial, count=0;
        Tick now=0;
        while (sweep.phase!=Sweep::Done) {
            Stable wait{now};
            const double t=double(pos)/n;
            Pose p{1280+side*340/(1-t*(1-340./506)),609-8*std::sin(3.14*t),73};
            require(!wait.Add(now,p,sweep));
            for (int i=1;i<=15;++i) {
                now+=100000;
                const bool ready=wait.Add(now,p,sweep);
                if (ready) { require(i>=7); break; }
                require(i<15);
            }
            sweep.Accept(p);
            if (!sweep.Sign()) break;
            pos=std::clamp(pos+sweep.Sign(),0,n);
            sweep.Sent();
            require(++count<160);
        }
        require(sweep.inward==n && sweep.outward==n && pos==0 && count==initial+2*n+6);
        require(std::abs(sweep.Progress(sweep.nearEnd)-1)<1e-6);
    }
    Sweep stuck(size);
    stuck.Accept(start);
    for (int i=0;i<3;++i) { stuck.Sent(); stuck.Accept(start); }
    reject([&] { stuck.Sent(); stuck.Accept(start); });
    Sweep invalid(size);
    invalid.Accept(start);
    reject([&] { invalid.Accept({1625,609,73}); });
    reject([&] { invalid.Accept({1619,621,73}); });
    // A single larger return step can reach the same endpoint in fewer
    // notches. Keep the last observation, but never validate such a curve.
    Sweep skew(size);
    std::vector<std::string> events;
    auto emit=[&](int dx) {
        if (skew.prior) skew.Sent();
        AcceptAndRecord(skew,{start.x+dx,start.y,73},[&](const char* s) { events.emplace_back(s); });
    };
    for (int x:{0,0,0,3,6,9,12,15,18,18,18,15,12,6,3,0,0}) emit(x);
    reject([&] { emit(0); });
    require(skew.inward==6 && skew.outward==5 && events.size()==18 && events.back()=="rejected");
    Stable gate{0};
    for (int i=1;i<25;++i) require(!gate.Add(i*100000,{1620.+i,609,73},invalid));
    require(!gate.Add(2400000,start,invalid));
    Stable pause{0};
    const Pose shifted{1617,609,73};
    for (int i=1;i<=6;++i) require(!pause.Add(i*100000,shifted,invalid));
    pause.Miss();
    for (int i=14;i<18;++i) require(!pause.Add(i*100000,shifted,invalid));
    require(pause.Add(1800000,shifted,invalid));
    std::cout<<"PASS zoom: both sides, 42/45/46, mid-start, home, reverse, no response, drift, unstable frames\n";
    return 0;
}
}
