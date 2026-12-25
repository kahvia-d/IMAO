// Binary input per observation: 60 Hz tick (int32), x,y,z,score,heading
// (five doubles), then grayscale central crop and full scene at 30 Hz.
#include "Runtime/SpatialAnchor.h"
#include "Runtime/WindowTracker.h"
#include "Runtime/AnchorHeading.h"
#include <fstream>
#include <iomanip>
#include <iostream>
#include <thread>

namespace DirectionHud::Vision {
using namespace std::chrono_literals;
using Time = Clock::time_point;
struct Stream {
    WindowTracker original;
    SceneTracker win;
    bool baseline = false;
    AnchorHeading direct{};
    DirectionHud::AnchorPositionGuard guard;
    NavigationHeight gps;
    int past = -1000, sampled = -1000;
    Time compass{};
    std::optional<double> bearing;
    struct Packet {
        int i;
        double x, y, z, score;
    };
    std::deque<Packet> pending;
    double east = 0, south = 0;
    static Time clockOf(int t) { return Time{} + 20s + std::chrono::microseconds(t * 1000000LL / 60); }
    void push(int t, const double* d, const cv::Mat& panel, const cv::Mat& wide, const cv::Mat& ring) {
        if (t <= past)
            throw std::runtime_error("clock did not increase");
        if (t - past > 15) {
            original.Clear();
            win.Clear();
            guard = {};
            gps = {};
            east = south = 0;
            pending.clear();
            sampled = -1000;
            compass = {};
            direct = {};
            bearing.reset();
        }
        past = t;
        double hd = -1;
        if (t - sampled >= 6 && (d[3] > 0 || (ring.empty() && d[4] >= 0))) {
            pending.push_back({t, d[0], d[1], d[2], d[3]});
            sampled = t;
            hd = d[4];
        }
        auto at = clockOf(t);
        while (!pending.empty() && pending.front().i <= t - 2) {
            auto x = pending.front();
            pending.pop_front();
            if (x.score > .79) {
                east = x.x;
                south = x.y;
            }
            gps.Observe(1, 1, x.i, clockOf(x.i), x.x, x.y, int(x.z), float(x.score));
        }
        auto player = gps.Read(1, 1, at, east, south);
        std::optional<Location> pos;
        Time measured{};
        if (player && at - player->at <= 400ms) {
            pos = Location{player->x, player->y, double(player->z)};
            measured = player->at;
        }
        std::optional<double> heading;
        if (hd >= 0 && hd < 360) {
            heading = hd;
            compass = at;
            bearing = hd;
        }

        auto start = Clock::now();
        FanReadings fan;
        if (!ring.empty()) {
            fan = ReadFan(ring);
            if (fan.unique)
                direct = {at, at, fan.peaks[0].angle};
            heading.reset();
        }
        auto o = baseline ? original.Push(panel, at, heading, pos, measured, {}).tracked
                          : win.Push(panel, wide, at, heading, pos, measured, {}, ring.empty() ? nullptr : &fan);
        const auto use = ProjectionHeading(o.bearing, direct, at);
        if (!ring.empty()) {
            bearing = use.Fresh(at) ? std::optional<double>(use.angle) : std::nullopt;
            compass = use.at;
            hd = bearing.value_or(-1);
        }
        std::optional<DirectionHud::CameraView> camera;
        if (o.view)
            camera = DirectionHud::CameraView{
                o.view->pitch, 0, o.horizontalFov, o.eastSpeed, o.southSpeed, o.rightOffset, o.adjustment, o.pivot};
        auto accepted = guard.Update(player, at, camera,
            at - compass <= 100ms && (ring.empty() || use.observed == use.at) ? bearing : std::nullopt);

        double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        auto p = pos.value_or(Location{});
        const auto offset = pos ? o.adjustment.ForHeading(compass).Resolve(o.pivot, p[0], p[1], measured, at)
                                : DirectionHud::AnchorOffset{};
        auto s = win.TakeStats();
        for (double v : std::initializer_list<double>{double(t),
                                                      p[0],
                                                      p[1],
                                                      p[2],
                                                      std::chrono::duration<double>(at - measured).count(),
                                                      hd,
                                                      o.view ? o.view->pitch : -999.,
                                                      o.horizontalFov,
                                                      o.rightOffset,
                                                      offset.east,
                                                      offset.south,
                                                      offset.up,
                                                      offset.yaw,
                                                      double(accepted && accepted->at == measured),
                                                      ms,
                                                      double(s.patches),
                                                      double(s.turns),
                                                      double(s.lifts),
                                                      double(s.recovered),
                                                      double(s.expired),
                                                      double(s.dropped),
                                                      s.maxLagMs,
                                                      s.tilt, s.turn, double(s.support), s.orbit, s.fit,
                                                      s.between, double(s.still),
                                                      o.eastSpeed, o.southSpeed,
                                                      double(accepted.has_value()), double(s.verified)})
            std::cout << v << ' ';
        if (!ring.empty())
            std::cout << s.resolved << ' ' << s.predicted << ' ' << s.walking << ' '
                      << (o.bearing.Fresh(at) ? o.bearing.angle : -1.) << ' '
                      << (o.bearing.Fresh(at) ? std::chrono::duration<double, std::milli>(at-o.bearing.observed).count() : -1.);
        std::cout << '\n';
    }
};
} // namespace DirectionHud::Vision
int main(int argc, char** argv) {
    using namespace DirectionHud::Vision;
    if (argc != 3 && !(argc == 4 && std::string_view(argv[2]) == "fan"))
        return 2;
    std::ifstream rings;
    cv::Mat ring;
    if (std::string_view(argv[2]) == "fan") {
        if (argc != 4) return 2;
        rings.open(argv[3], std::ios::binary);
        if (!rings) return 3;
        ring.create(246, 246, CV_8UC3);
    }
    std::ifstream input(argv[1], std::ios::binary);
    if (!input)
        return 3;
    cv::setNumThreads(1);
    Stream stream;
    std::string_view mode(argv[2]);
    stream.baseline = mode == "baseline" || mode == "masked-baseline";
    std::cout << std::setprecision(12)
              << "t x y z age h follow ofov ooff sx sy sz dh eligible cost patches turns lifts restored "
                 "expired dropped lag tilt turn support orbit fit between still east south held verified";
    if (!ring.empty()) std::cout << " resolved predicted walking worker observedAge";
    std::cout << '\n';
    Time deadline{};
    int t;
    while (input.read((char*)&t, sizeof(t))) {
        double d[5];
        cv::Mat panel(384, 890, CV_8U), wide(540, 960, CV_8U);
        if (!input.read((char*)d, sizeof(d)) || !input.read((char*)panel.data, panel.total()) ||
            !input.read((char*)wide.data, wide.total()))
            return 4;
        if (mode.starts_with("masked")) {
            panel(cv::Rect(70, 95, 174, 289)).setTo(0);
            panel(cv::Rect(610, 95, 180, 289)).setTo(0);
            wide(cv::Rect(210, 116, 131, 217)).setTo(0);
            wide(cv::Rect(615, 116, 135, 217)).setTo(0);
        }
        if (t - stream.past > 15)
            deadline = Clock::now();
        else
            deadline += Stream::clockOf(t) - Stream::clockOf(stream.past);
        if (!stream.baseline)
            std::this_thread::sleep_until(deadline);
        if (!ring.empty() && !rings.read((char*)ring.data, ring.total()*ring.elemSize())) return 6;
        stream.push(t, d, panel, wide, ring);
    }
    if (!ring.empty() && rings.peek() != std::char_traits<char>::eof()) return 6;
    return input.eof() && !input.gcount() && stream.past >= 0 ? 0 : 5;
}
