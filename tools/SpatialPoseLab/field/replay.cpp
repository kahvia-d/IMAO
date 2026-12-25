// Offline, forward-only playback of the exact native pose estimator.
// The binary stream contains NO reference boxes or target coordinates.
#include "Runtime/WindowTracker.h"
#include "Runtime/SpatialAnchor.h"
#include <fstream>
#include <iostream>
#include <iomanip>
using namespace DirectionHud::Vision;
using namespace std::chrono_literals;
int main(int argc, char** argv) {
    if (argc < 3)
        return 1;
    cv::setNumThreads(1);
    const int period = argc > 3 ? std::atoi(argv[3]) : 6;
    const int delay = argc > 4 ? std::atoi(argv[4]) : 2;
    const int stride = argc > 5 ? std::atoi(argv[5]) : 2;
    if (period <= 0 || delay < 0 || stride <= 0)
        return 1;
    std::ifstream src(argv[1], std::ios::binary);
    std::ofstream out(argv[2]);
    if (!src || !out)
        return 2;
    out << "t,x,y,z,age,h,source,ofov,ooff,boost,steep,pitch,sigma,turn,dist,count,bias,dx,dy,dz,err,aligned,"
           "cost,tilt,rot,angle,spread,inliers,slope,speed,mismatch,follow,sx,sy,sz,dh,east,south,eligible\n"
        << std::setprecision(9);
    const int low = argc > 6 ? std::atoi(argv[6]) : 0;
    const int restart = argc > 7 ? std::atoi(argv[7]) : 0;
    int epoch = -1;
    const int high = std::string(argv[1]).find("N.frames") != std::string::npos && argc > 6
                         ? (low == 0     ? 100
                            : low == 100 ? 182
                            : low == 182 ? 310
                                         : 500)
                         : 500;
    int i = 0, past = -1000, sampled = -1000;
    WindowTracker win;
    DirectionHud::AnchorPositionGuard guard;
    NavigationHeight gps;
    struct Packet {
        int i;
        double x, y, z, score, h;
    };
    Packet data{};
    std::deque<Packet> pending;
    double east = 0, south = 0, hd = -1;
    auto time = [](int f) { return Clock::time_point{} + 20s + std::chrono::microseconds(f * 1000000LL / 60); };
    while (src.read((char*)&i, 4)) {
        double d[5];
        cv::Mat panel(384, 890, CV_8U);
        if (!src.read((char*)d, sizeof(d)) || !src.read((char*)panel.data, 384 * 890))
            return 3;
        if (i < low * 60)
            continue;
        if (i >= high * 60)
            break;
        if (i - past > 15 || (restart > 0 && i / (60 * restart) != epoch)) {
            if (restart > 0)
                epoch = i / (60 * restart);
            win.Clear();
            guard = {};
            gps = {};
            pending.clear();
            sampled = -1000;
            hd = -1;
        }
        past = i;
        if (i - sampled >= period && (d[3] > 0 || d[4] >= 0)) {
            pending.push_back({i, d[0], d[1], d[2], d[3], d[4]});
            sampled = i;
            hd = d[4];
        }
        if (i % stride)
            continue;
        auto at = time(i);
        while (!pending.empty() && pending.front().i <= i - delay) {
            data = pending.front();
            pending.pop_front();
            if (data.score > .79) {
                east = data.x;
                south = data.y;
            }
            gps.Observe(1, 1, data.i, time(data.i), data.x, data.y, int(data.z), float(data.score));
        }
        auto player = gps.Read(1, 1, at, east, south);
        std::optional<Location> pos;
        Clock::time_point measured{};
        if (player && at - player->at <= 400ms) {
            pos = Location{player->x, player->y, double(player->z)};
            measured = player->at;
        }
        std::optional<double> heading;
        if (hd >= 0 && hd < 360)
            heading = hd;
        auto begin = Clock::now();
        auto w = win.Push(panel, at, heading, pos, measured, {});
        auto& o = w.tracked;
        std::optional<DirectionHud::CameraView> camera;
        if (o.view)
            camera = DirectionHud::CameraView{
                o.view->pitch, 0, o.horizontalFov, o.eastSpeed, o.southSpeed, o.rightOffset, o.adjustment, o.pivot};
        auto accepted = guard.Update(player, at, camera);
        bool eligible = accepted && accepted->at == measured;
        auto cost = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
        auto v = w.fit.value_or(WindowFit{});
        auto p = pos.value_or(Location{});
        const auto offset = pos ? o.adjustment.Resolve(o.pivot, p[0], p[1], measured, at)
                                : DirectionHud::AnchorOffset{};
        out << i << "," << p[0] << "," << p[1] << "," << p[2] << ","
            << std::chrono::duration<double>(at - measured).count() << "," << hd << "," << int(o.source) << ","
            << o.horizontalFov << "," << o.rightOffset << "," << w.instrument.boost << ","
            << w.instrument.depression << "," << v.pitch << "," << v.sigma << "," << v.span << "," << v.shift
            << "," << v.count << "," << v.bias << "," << v.correction[0] << "," << v.correction[1] << ","
            << v.correction[2] << "," << v.residual << "," << int(v.aligned) << "," << cost << "," << w.tilt
            << "," << w.turn << "," << w.angle << "," << w.spread << "," << w.inliers << "," << w.slope << ","
            << w.speed << "," << w.mismatch << "," << (o.view ? o.view->pitch : -999) << ","
            << offset.east << "," << offset.south << "," << offset.up
            << "," << offset.yaw << "," << w.tracked.eastSpeed << "," << w.tracked.southSpeed
            << "," << int(eligible) << "\n";
        hd = -1;
    }
    return out && (src.eof() || i >= high * 60) ? 0 : 4;
}
