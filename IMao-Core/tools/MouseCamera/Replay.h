#pragma once
#include "Measurement.h"

namespace camera {
inline cv::Mat TestRing(double yaw) {
    cv::Mat ring(246,246,CV_8UC4);
    for (int y=0;y<ring.rows;++y) for (int x=0;x<ring.cols;++x) {
        const double a=std::atan2(x+.5-ring.cols*.506,ring.rows*.509-y-.5)*180/CV_PI;
        auto k=static_cast<uchar>(50+((x+2*y)%15)/3+(std::abs(std::remainder(a-yaw,360.))<32.5?28:0));
        ring.at<cv::Vec4b>(y,x)={k,k,k,255};
    }
    return ring;
}

// End-to-end GPU readback against our own unactivated test window only.
inline int CheckCapture() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    const cv::Size size(960,540);
    cv::Mat pattern(size,CV_8UC4,cv::Scalar(80,80,80,255));
    const auto box=SampleMinimapEnvelope(size);
    cv::resize(TestRing(37),pattern(box),box.size());
    BITMAPINFO info{};
    info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=size.width;
    info.bmiHeader.biHeight=-size.height;
    info.bmiHeader.biPlanes=1;
    info.bmiHeader.biBitCount=32;
    HWND fixture=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"STATIC",L"IMao Camera Self Test",
        WS_POPUP,0,0,size.width,size.height,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    if (!fixture) throw std::runtime_error("test window unavailable");
    SetWindowPos(fixture,HWND_BOTTOM,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW|SWP_NOACTIVATE);
    bool ok=false;
    {
        CameraFrames capture(fixture);
        for (int i=0;i<100&&!ok;++i) {
            MSG msg{};
            while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
            HDC dc=GetDC(fixture);
            pattern.at<cv::Vec4b>(0,0)[0]=static_cast<uchar>(i);
            SetDIBitsToDevice(dc,0,0,size.width,size.height,0,0,0,size.height,pattern.data,&info,DIB_RGB_COLORS);
            GdiFlush();
            ReleaseDC(fixture,dc);
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            if (auto f=capture.Next()) {
                auto client=capture.Client(f);
                auto h=DirectionHud::CameraHeading(capture.Read(f,box+client.tl(),0));
                auto age=Now()-f.SystemRelativeTime().count()/10;
                if (h && std::abs(*h-37)<2 && age>=0 && age<250000) {
                    std::cout<<"WGC fixture yaw="<<*h<<" age_us="<<age<<'\n';
                    ok=true;
                }
            }
        }
    }
    DestroyWindow(fixture);
    if (!ok) throw std::runtime_error("WGC fixture missing or unsynchronised");
    return 0;
}
inline int CheckImage(const std::filesystem::path& file) {
    auto image=cv::imread(file.string());
    if (image.empty()) throw std::runtime_error("cannot decode");
    auto heading=DirectionHud::CameraHeading(image(hud::MapBox(image.size(),hud::kMinimap)));
    cv::Mat scene;
    cv::cvtColor(image(Landscape::Region(image.size())),scene,cv::COLOR_BGR2BGRA);
    Landscape view(scene);
    std::cout<<image.size()<<" yaw="<<(heading?std::to_string(*heading):"unavailable")
             <<" features="<<view.points.size()<<'\n';
    return heading?0:2;
}
inline int SelfTest() {
    VisualStop stop;
    cv::Mat background(108,192,CV_8UC4,cv::Scalar(80,80,80,255));
    if (!stop.Observe(background,1000000) || stop.Due(1100000)) throw std::runtime_error("visual initial pose");
    auto moving=background.clone();
    moving(cv::Rect(68,32,56,76)).setTo(255);
    if (stop.Observe(moving,1600000)) throw std::runtime_error("player animation counted as a turn");
    moving.setTo(cv::Scalar(110,110,110,255));
    if (stop.Observe(moving,1900000) || stop.Observe(moving,2300000) || !stop.Observe(moving,2400000) ||
        stop.Observe(moving,3000000)) throw std::runtime_error("visual stop without mouse");
    Trial trial{};
    trial.begin=trial.last=1000000;
    if (trial.Settled(1899999) || !trial.Settled(1900000)) throw std::runtime_error("reset delay");
    trial.Move(2010000,15,-52);
    trial.Move(2020000,-40,7);
    if (trial.Settled(2469999) || !trial.Settled(2470000) || trial.Settled(31000000) ||
        trial.x!=-25 || trial.y!=-45 || trial.packets!=2) throw std::runtime_error("settle / count");
    if (trial.Foreground() || DirectionHud::CameraHeading(cv::Mat::zeros(160,160,CV_8UC4)))
        throw std::runtime_error("false target / fan");
    for (int deg: {1,35,90,175,235,304,359}) {
        auto a=DirectionHud::CameraHeading(TestRing(deg));
        if (!a || std::abs(std::remainder(*a-deg,360.))>2) throw std::runtime_error("heading");
    }
    std::cout<<"PASS reset, stationary gate, signed input, expiry, no target, missing fan, headings\n";
    return 0;
}

// Replay known perspective rotations through the same detector, feature matcher
// and output format. No window, input injection, or game files are needed.
inline int Simulate(const std::filesystem::path& dir) {
    if (!std::filesystem::create_directories(dir)) throw std::runtime_error("new output directory required");
    auto mouse=Table(dir/"mouse.csv","trial,us,dx,dy");
    auto events=Table(dir/"events.csv","trial,us,event");
    SceneLog log(dir);
    const cv::Size size(1600,900);
    cv::Mat pattern(size,CV_8UC4,cv::Scalar(70,70,70,255));
    cv::RNG rng(1035);
    for (int i=0;i<5800;++i) {
        int b=rng.uniform(0,256);
        cv::circle(pattern,{rng.uniform(0,1600),rng.uniform(0,900)},rng.uniform(2,13),{double(b),double(b),double(b),255},-1,cv::LINE_AA);
    }
    const cv::Matx33d k(950,0,799.5,0,950,449.5,0,0,1);
    for (int id=1;id<=8;++id) {
        Trial t{};
        t.id=id;
        events<<id<<",0,middle\n";
        int sign=(id%2)?1:-1;
        int step=id<=4?5:4;
        int dx=id<=4?step*sign:0, dy=id>4?step*sign:0;
        int steps= (id%4<=1)?40:30;
        const int interval=id%4<=1?12000:4000;
        const double yaw=dx*steps*.06, pitch=-dy*steps*.045;
        auto emit=[&](int us, double fraction) {
            log.Add(t,us,size,TestRing(354+yaw*fraction),[&](cv::Rect roi) {
                cv::Matx33d r;
                cv::Rodrigues(cv::Vec3d(-pitch*CV_PI/180,-yaw*CV_PI/180,0)*fraction,r);
                cv::Mat scene;
                cv::warpPerspective(pattern,scene,k*r*k.inv(),size);
                return scene(roi).clone();
            });
        };
        for (int us=0;us<=1200000;us+=40000) emit(us,0.);
        for (int i=1;i<=steps;i++) {
            const int us=1200000+interval*i;
            t.Move(us,dx,dy);
            mouse<<id<<','<<us<<','<<dx<<','<<dy<<'\n';
            if (i%4==0) emit(us,double(i)/steps);
        }
        for (int j=1;j<=24;++j) emit(int(t.last)+40000*j,1.);
        events<<id<<','<<t.last+1050000<<",focus_lost\n";
    }
    log.Flush();
    return 0;
}
}
