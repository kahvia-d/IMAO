#pragma once
#include <iostream>
#include <thread>
#include <atomic>
#include "CameraFrames.h"

namespace camera {
using Tick = long long;
constexpr Tick settle = 450000, resetWait = 900000, maxTrial = 30000000;
inline Tick Now() {
    static const Tick frequency=[] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    LARGE_INTEGER q{};
    QueryPerformanceCounter(&q);
    return q.QuadPart/frequency*1000000+(q.QuadPart%frequency)*1000000/frequency;
}
struct Trial {
    int id=0;
    HWND window=nullptr;
    DWORD pid=0;
    Tick begin=0, last=0;
    long long x=0, y=0, packets=0;
    bool Foreground() const {
        DWORD who=0;
        return window && window==GetForegroundWindow() && IsWindowVisible(window) && !IsIconic(window)
            && GetWindowThreadProcessId(window,&who) && who==pid;
    }
    bool Settled(Tick capture) const {
        return capture>=begin+resetWait && capture>=last+settle && capture<begin+maxTrial;
    }
    void Move(Tick now, long dx, long dy) {
        x+=dx; y+=dy; last=now; ++packets;
    }
};
inline std::ofstream Table(const std::filesystem::path& path, const char* header) {
    std::ofstream out;
    out.exceptions(std::ios::badbit|std::ios::failbit);
    out.open(path);
    out << header << '\n' << std::fixed << std::setprecision(4) << std::flush;
    return out;
}
// The camera may move without input reports. Compare the background in
// memory at low frequency so a second pose does not depend on a mouse event.
struct VisualStop {
    cv::Mat last, anchor;
    Tick checked=0, changed=0;
    bool Due(Tick when) const { return last.empty() || when-checked>=150000; }
    bool Observe(const cv::Mat& scene, Tick when) {
        cv::Mat small, gray;
        cv::resize(scene,small,{96,54},0,0,cv::INTER_AREA);
        cv::cvtColor(small,gray,cv::COLOR_BGRA2GRAY);
        gray(cv::Rect(34,16,28,38)).setTo(0);
        checked=when;
        if (last.empty() || cv::norm(gray,last,cv::NORM_L1)/gray.total()>2.5) changed=when;
        last=gray;
        if (!anchor.empty() && (when-changed<settle || cv::norm(gray,anchor,cv::NORM_L1)/gray.total()<6))
            return false;
        anchor=gray;
        return true;
    }
};
class SceneLog {
    std::ofstream frames, matches;
    std::optional<Landscape> previous;
    long long sampled=-1;
    int trial=0, pose=0;
    cv::Size size{};
    VisualStop visual;
public:
    explicit SceneLog(const std::filesystem::path& dir):
        frames(Table(dir/"frames.csv","trial,us,width,height,yaw,pose,features,matches")),
        matches(Table(dir/"matches.csv","trial,pose,x0,y0,x1,y1")) {}
    template<class ReadScene>
    void Add(const Trial& state, Tick when, cv::Size client, const cv::Mat& ring, ReadScene read) {
        if (trial!=state.id) {
            previous.reset(); trial=state.id; pose=0; size=client; sampled=-1;
            visual={};
        }
        if (size!=client) throw std::runtime_error("resized during measurement");
        const auto yaw=DirectionHud::CameraHeading(ring);
        int key=0, features=0, count=0;
        const auto crop=Landscape::Region(size);
        cv::Mat scene;
        if (state.Settled(when)) {
            if (state.packets==0 && visual.Due(when)) {
                scene=read(crop);
                if (!visual.Observe(scene,when)) scene.release();
            } else if (state.packets>0 && sampled!=state.packets) scene=read(crop);
        }
        if (!scene.empty()) {
            Landscape next(scene);
            key=++pose;
            features=int(next.points.size());
            if (previous) {
                const auto pairs=previous->Matches(next);
                for (auto p:pairs) {
                    matches<<trial<<','<<key<<','<<p[0]+crop.x<<','<<p[1]+crop.y<<','
                           <<p[2]+crop.x<<','<<p[3]+crop.y<<'\n';
                }
                count=int(pairs.size());
                matches.flush();
            }
            previous=std::move(next);
            sampled=state.packets;
            std::cout<<"trial="<<trial<<" pose="<<key<<" dx="<<state.x<<" dy="<<state.y
                     <<" yaw="<<(yaw?std::to_string(*yaw):"unavailable")
                     <<" features="<<features<<" matches="<<count<<'\n';
        }
        frames<<trial<<','<<when-state.begin<<','<<size.width<<','<<size.height<<',';
        if (yaw) frames<<*yaw;
        frames<<','<<key<<','<<features<<','<<count<<'\n';
        if (key) frames.flush();
    }
    void Flush() { frames.flush(); }
};
}
