#pragma once
#include "ZoomSweep.h"

namespace camera::zoom {
inline bool Down(int key) { return (GetAsyncKeyState(key)&0x8000)!=0; }

inline void VerifyTarget(const Trial& game,cv::Size size) {
    RECT client{};
    POINT cursor{};
    if (!game.Foreground() || !GetClientRect(game.window,&client) ||
        client.right!=size.width || client.bottom!=size.height)
        throw std::runtime_error("game lost focus or changed size");
    if (!GetCursorPos(&cursor) || GetAncestor(WindowFromPoint(cursor),GA_ROOT)!=game.window ||
        !ScreenToClient(game.window,&cursor) || !PtInRect(&client,cursor))
        throw std::runtime_error("mouse outside game");
    for (int key:{VK_F7,VK_ESCAPE,VK_LBUTTON,VK_MBUTTON,VK_RBUTTON,VK_MENU,VK_CONTROL,
                  VK_SHIFT,VK_LWIN,VK_RWIN,VK_SPACE,VK_TAB,0x57,0x41,0x53,0x44})
        if (Down(key)) throw std::runtime_error("user stopped measurement");
}

// The only active input path. Never batch, change focus, retry a blocked
// SendInput call, or install a hook. The existing recording modes do not use it.
inline void SendNotch(const Trial& game,cv::Size size,int direction) {
    if (direction!=1 && direction!=-1) throw std::logic_error("invalid notch");
    INPUT input{};
    input.type=INPUT_MOUSE;
    input.mi.dwFlags=MOUSEEVENTF_WHEEL;
    input.mi.mouseData=static_cast<DWORD>(direction*WHEEL_DELTA);
    VerifyTarget(game,size);
    SetLastError(0);
    if (SendInput(1,&input,sizeof(input))!=1)
        throw std::runtime_error("wheel not accepted by Windows, error "+std::to_string(GetLastError()));
}

inline int Run(const std::filesystem::path& dir,Trial (*foreground)()) {
    namespace fs=std::filesystem;
    using namespace std::chrono_literals;
    winrt::handle mutex{CreateMutexW(nullptr,FALSE,L"Local\\IMaoMouseCameraV1")};
    if (!mutex || GetLastError()==ERROR_ALREADY_EXISTS) throw std::runtime_error("camera probe already running");
    if (!fs::create_directories(dir)) throw std::runtime_error("new output directory required");
    auto status=Table(dir/"diagnostic.log","zoom sweep");
    auto rows=Table(dir/"zoom.csv","us,phase,sent,event,x,y,heading,width,height");
    auto trace=Table(dir/"observations.csv","us,phase,sent,x,y,heading,source");
    auto note=[&](const std::string& s) { status<<s<<std::endl; std::cout<<s<<'\n'; };
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        note("Ready. Face one chest off center. Press and release F7 in game to begin automatic scrolling. F7/Esc or switch away to stop.");
        Tick limit=Now()+180000000;
        Trial game{};
        bool released=false;
        while (true) {
            if (Now()>=limit || fs::exists(dir/"STOP")) throw std::runtime_error("not armed");
            std::this_thread::sleep_for(16ms);
            if (!game.window) {
                if (!Down(VK_F7)) { released=true; continue; }
                if (released) game=foreground();
                released=false;
            } else {
                if (!game.Foreground()) throw std::runtime_error("focus lost during arming");
                if (!Down(VK_F7)) break;
            }
        }
        RECT bounds{};
        if (!GetClientRect(game.window,&bounds)) throw std::runtime_error("game has no client area");
        const cv::Size size(bounds.right,bounds.bottom);
        VerifyTarget(game,size);
        CameraFrames capture(game.window);
        Tracker tracker;
        Sweep sweep(size);
        const Tick begin=Now();
        Stable wait{begin};
        Tick next=begin;
        const char* missing=nullptr;
        std::optional<double> heading;
        std::vector<Pose> inward,outward;
        auto check=[&]() {
            if (fs::exists(dir/"STOP") || Now()-begin>210000000)
                throw std::runtime_error("stopped or overall timeout");
            VerifyTarget(game,size);
        };
        while (sweep.phase!=Sweep::Done) {
            std::this_thread::sleep_for(10ms);
            check();
            if (Now()-wait.start>4000000)
                throw std::runtime_error(std::string("sample timeout: ")+(missing?missing:"no stable fresh frames"));
            if (Now()<next) continue;
            auto frame=capture.Next();
            if (!frame) continue;
            const Tick when=frame.SystemRelativeTime().count()/10;
            if (when<=wait.start || when<=wait.last || when>Now() || Now()-when>150000) continue;
            next=Now()+55000;
            const auto client=capture.Client(frame);
            if (client.size()!=size) throw std::runtime_error("captured size changed");
            auto ring=capture.Read(frame,hud::MapBox(size,hud::kMinimap)+client.tl(),0);
            const auto yaw=DirectionHud::CameraHeading(ring);
            if (yaw && heading && std::abs(std::remainder(*yaw-*heading,360.))>1.5)
                throw std::runtime_error("camera heading changed");
            std::optional<Pose> pose;
            if (yaw) pose=tracker.Read(capture.Read(frame,Tracker::Region(size)+client.tl(),1),size,*yaw);
            if (!pose) {
                // Do not advance, send or count a notch while evidence is missing.
                // Resume only after a new continuous stable window. The same
                // four-second sample deadline applies throughout the pause.
                wait.Miss();
                missing=yaw?tracker.Status():"no_minimap_heading";
                trace<<when-begin<<','<<sweep.Name()<<','<<sweep.sent<<",,,";
                if (yaw) trace<<*yaw;
                trace<<','<<missing<<std::endl;
                continue;
            }
            missing=nullptr;
            if (!heading) heading=yaw;
            // Keep intermediate positions to distinguish a delayed response
            // from a large step. Do not save window pixels.
            trace<<when-begin<<','<<sweep.Name()<<','<<sweep.sent<<','<<pose->x<<','<<pose->y<<','<<*yaw<<','<<tracker.Status()<<'\n';
            if (!wait.Add(when,*pose,sweep)) continue;
            const auto phase=sweep.phase;
            const auto name=sweep.Name();
            const auto sent=sweep.sent;
            trace.flush();
            const auto record=[&](const char* event) {
                rows<<when-begin<<','<<name<<','<<sent<<','<<event
                    <<','<<pose->x<<','<<pose->y<<','<<*yaw<<','<<size.width<<','<<size.height<<std::endl;
            };
            const bool moved=AcceptAndRecord(sweep,*pose,record);
            if (moved && phase==Sweep::In) inward.push_back(*pose);
            if (moved && phase==Sweep::Out) outward.push_back(*pose);
            if (sweep.phase==Sweep::Done) break;
            check();
            if (Now()-when>150000 || sweep.sent>=64)
                throw std::runtime_error("stale sample or step limit");
            SendNotch(game,size,sweep.Sign());
            wait=Stable{Now()};
            sweep.Sent();
            rows<<wait.start-begin<<','<<sweep.Name()<<','<<sweep.sent<<",sent,,,,,"<<std::endl;
        }
        auto curve=Table(dir/"curve.csv","notch,in_x,in_y,out_x,out_y,in_progress,out_progress");
        inward.insert(inward.begin(),sweep.farEnd);
        outward.insert(outward.begin(),sweep.nearEnd);
        std::reverse(outward.begin(),outward.end());
        double worst=0;
        for (size_t i=0;i<inward.size();++i) {
            const auto a=inward[i], b=outward.at(i);
            curve<<i<<','<<a.x<<','<<a.y<<','<<b.x<<','<<b.y<<','<<sweep.Progress(a)<<','<<sweep.Progress(b)<<'\n';
            worst=std::max(worst,std::hypot(a.x-b.x,a.y-b.y));
        }
        curve.flush();
        note("round trip in="+std::to_string(sweep.inward)+" out="+std::to_string(sweep.outward)+
             " max_pair_error_px="+std::to_string(worst));
        if (worst>2*sweep.scale) throw std::runtime_error("in/out trajectories differ, inspect curve");
        note("completed");
        return 0;
    } catch (const winrt::hresult_error& e) {
        status<<"WGC failure "<<e.code().value<<' '<<winrt::to_string(e.message())<<std::endl;
        throw;
    } catch (const std::exception& e) {
        status<<"aborted: "<<e.what()<<std::endl;
        throw;
    }
}
}
