#include "Runtime/WindowTracker.h"
#include "Runtime/AnchorHeading.h"
#include "Runtime/AnchorCapture.h"
#include "../tools/MouseCamera/SceneMotion.h"
#include <thread>
#include <opencv2/imgproc.hpp>
#include <iostream>
#include <stdexcept>

using namespace DirectionHud::Vision;
using namespace std::chrono_literals;
namespace {
void require(bool ok, const char* name) {
    if (!ok)
        throw std::runtime_error(name);
}

cv::Matx33d basis(double heading, double pitch) {
    double a = heading * CV_PI / 180, b = pitch * CV_PI / 180;
    return {cos(a),          -sin(a),         0,     sin(a) * sin(b), cos(a) * sin(b), -cos(b),
            sin(a) * cos(b), cos(a) * cos(b), sin(b)};
}

// Paint identical camera pixels into a taller or wider client. The scene
// solver should see the same rays, while the HUD stays at the real edges.
void captureGeometry() {
    cv::Mat original(720,1280,CV_8UC4);
    cv::RNG rng(6349);
    rng.fill(original,cv::RNG::UNIFORM,0,255);
    cv::Mat gray, reference;
    cv::cvtColor(original,gray,cv::COLOR_BGRA2GRAY);
    cv::resize(gray,reference,{960,540},0,0,cv::INTER_AREA);
    for (auto size : {cv::Size(1280,720), cv::Size(1280,800), cv::Size(1720,720), cv::Size(2560,720)}) {
        const cv::Rect centre((size.width-1280)/2,(size.height-720)/2,1280,720);
        cv::Mat full(size,CV_8UC4,cv::Scalar(200,100,50,255));
        original.copyTo(full(centre));
        auto regions=TrackingRegions(hud::Layout::For(size),true);
        std::vector<cv::Rect> boxes;
        std::vector<cv::Mat> parts;
        for (auto box : regions) {
            if (box.empty()) continue;
            require((box & cv::Rect({},size))==box,"invalid capture bounds");
            boxes.push_back(box);
            parts.push_back(full(box).clone().reshape(4,1));
        }
        cv::Mat packed;
        cv::hconcat(parts,packed);
        if (size.width>1280) require(packed.total()<full.total(),"ultrawide copied unused wings");
        auto image=CapturePixels::Packed(packed,size,boxes);
        for (auto hudBox : hud::CaptureRegions(hud::Layout::For(size)))
            require(cv::norm(image(hudBox),full(hudBox),cv::NORM_INF)==0,"client HUD crop shifted");
        cv::Mat panel, wide;
        require(PrepareScene(image,panel,wide),"packed scene not readable");
        require(cv::norm(wide,reference,cv::NORM_INF)==0,"outer view stretched");
        require(cv::norm(panel,gray(cv::Rect(210,60,890,384)),cv::NORM_INF)==0,"central crop shifted");
        const auto hudOnly=TrackingRegions(hud::Layout::For(size),false);
        require(hudOnly.back().empty(),"disabled tracker requested a scene");
        const auto box=hudOnly.front();
        auto partial=CapturePixels::Packed(full(box).clone().reshape(4,1),size,{box});
        require(!PrepareScene(partial,panel,wide),"HUD-only transition became a camera sample");
    }
}

void exercise(double initial, double pitch, double step) {
    cv::Mat texture(900, 1700, CV_8U);
    cv::RNG rng(591);
    rng.fill(texture, cv::RNG::UNIFORM, 30, 180);
    cv::GaussianBlur(texture, texture, {5, 5}, 1.1);
    const double f = 640. / tan(37. * CV_PI / 180);
    const cv::Matx33d source(f, 0, 849.5, 0, f, 449.5, 0, 0, 1), dest(f, 0, 429.5, 0, f, 299.5, 0, 0, 1);
    WindowTracker tr;
    auto start = Clock::time_point{} + 30s;
    const Location at{18, -48, 37};
    WindowState result{};
    for (int i = 0; i <= 54; ++i) {
        const double delta = std::clamp(i - 10, 0, 12) * step;
        const double heading = fmod(initial + delta + 360, 360);
        cv::Mat panel;
        auto warp = dest * basis(heading, pitch) * basis(initial, pitch).t() * source.inv();
        cv::warpPerspective(texture, panel, warp, {890, 384});
        auto now = start + i * 33333us;
        std::optional<double> reading;
        if (i % 3 == 0)
            reading = heading;
        result = tr.Push(panel, now, reading, at, start + (i / 3) * 99999us, {});
        if (i <= 9)
            require(!result.tracked.view, "static cold start cannot observe tilt");
        if (i == 30 || i == 54) {
            require(result.tracked.view.has_value(), "reference lost after pan");
            require(std::abs(result.tracked.view->pitch - pitch) < 3, "pan recovered incorrect elevation");
            require(!result.instrument.Forward(), "background is not a reticle");
        }
    }
    cv::Mat fixed;
    cv::resize(texture, fixed, {890, 384});
    require(!tr.Push(fixed, start + 1850ms, initial, Location{1020, -82, 37}, start + 1850ms, {}).tracked.view,
            "teleport must invalidate the previous pose");
    auto black = cv::Mat::zeros(384, 890, CV_8U);
    require(!tr.Push(black, start + 3s, initial, at, start + 3s, {}).tracked.view,
            "capture gap leaked across a reset");
    require(!tr.Push({}, start + 4s, initial, at, start + 4s, {}).tracked.view, "empty panel");
    tr.Clear();
    require(!tr.Push(black, start + 5s, initial, at, start + 5s, {}).tracked.view, "explicit clear");
}

// Exercise the production entry point with no gauges and no prior pose.
// Both image crops use the same virtual camera, including compass wrap.
void scene(double initial, double pitch, double step, cv::Size client={1280,720}) {
    cv::Mat texture(900, 1700, CV_8U);
    cv::RNG rng(119);
    rng.fill(texture, cv::RNG::UNIFORM, 30, 180);
    cv::GaussianBlur(texture, texture, {5, 5}, 1.1);
    const double f = 640. / tan(37. * CV_PI / 180.);
    const cv::Matx33d source(f, 0, 849.5, 0, f, 449.5, 0, 0, 1);
    const double focal=f*std::min(client.width/1280.,client.height/720.);
    const cv::Matx33d dest(focal, 0, (client.width-1)*.5, 0, focal, (client.height-1)*.5, 0, 0, 1);
    SceneTracker tr;
    const auto start = Clock::time_point{} + 30s;
    const Location at{18, -48, 37};
    cv::Mat panel, wide;
    for (int i = 0; i <= 36; ++i) {
        double delta = std::clamp(i - 9, 0, 12) * step;
        double h = std::fmod(initial + delta + 360, 360);
        cv::Mat frame;
        cv::warpPerspective(texture, frame, dest * basis(h, pitch) * basis(initial, pitch).t() * source.inv(),client);
        cv::Mat bgra;
        cv::cvtColor(frame,bgra,cv::COLOR_GRAY2BGRA);
        panel.release();
        wide.release();
        require(PrepareScene(bgra,panel,wide),"rotating client rejected");
        auto now = start + i * 33333us;
        std::optional<double> heading;
        if (i % 3 == 0)
            heading = h;
        auto r = tr.Push(panel, wide, now, heading, at, start + (i / 3) * 99999us);
        const auto stats = tr.TakeStats();
        if (i == 15)
            require(!stats.still, "scene remained stationary after pan began");
        if (i <= 9)
            require(!r.view, "unobservable fixed scene");
        if (i == 30 || i == 36) {
            require(stats.still && stats.orbit == -999 && stats.fit == -999,
                    "a stationary scene reused an old pan as new evidence");
            require(r.view && std::abs(r.view->pitch - pitch) < 3, "scene pan without an instrument");
            require(r.source != Source::Flight && r.source != Source::Gauge,
                    "scene unexpectedly used a HUD cue");
        }
    }
    auto tick = start + 1233333us;
    require(!tr.Push(panel, wide, tick, initial, Location{900, -45, 37}, tick).view,
            "teleport retained pose");
    tr.Clear();
    require(!tr.Push(panel, wide, tick, initial, at, tick).view, "clear retained background observation");
    require(!tr.Push(panel, wide, tick, initial, at, tick).view, "repeated timestamp accepted");
    auto seed = tr.Push(panel, wide, tick + 33ms, initial, at, tick, -17.);
    require(seed.source == Source::Manual, "manual re-centre was not consumed");
    auto result = tr.Push(panel, wide, tick + 66ms, {}, at, tick);
    require(result.view && std::abs(result.view->pitch + 17) < .2, "manual seed lost or overwritten");
    require(!tr.Push(panel, wide, tick + 350ms, initial, at, tick + 350ms).view, "gap retained manual pose");
    require(!tr.Push(panel, {}, tick + 380ms, initial, at, tick + 350ms).view, "invalid outer crop");
}

void sampleCadence() {
    // The fourth frame has no fan. The following frame may recover
    // display heading but must not shift the solver's next exposure.
    SceneTracker tr;
    const auto t = Clock::time_point{} + 2s;
    cv::Mat gray = cv::Mat::zeros(384,890,CV_8U);
    cv::Mat wide = cv::Mat::zeros(540,960,CV_8U);
    DirectionHud::FanReadings compass;
    for (int i = 0; i <= 12; ++i) {
        compass.unique = i != 3;
        compass.peaks[0] = {45., i == 3 ? 0. : 30.};
        const auto now = t + i*33ms;
        auto sample = tr.Push(gray, wide, now, {}, Location{1,2,3}, now, {}, &compass);
        const auto stats = tr.TakeStats();
        require(bool(stats.key) == (i%3 == 0 && i != 3), "missing compass shifted solver sampling");
        if (i == 4) require(sample.bearing.Fresh(now), "draw heading waited for a fit");
        require(!sample.view, "a compass alone established pitch");
    }
}

void headingContinuity() {
    using DirectionHud::AnchorHeading;
    using DirectionHud::FanReadings;
    using DirectionHud::ProjectionHeading;
    HeadingTracker tracker;
    const auto start = Clock::time_point{} + 30s;
    auto push = [&](int ms, double turn, double best, double second = -1., int support = 85) {
        FanReadings fan;
        if (best >= 0) fan.peaks[0] = {best, 36};
        if (second >= 0) fan.peaks[1] = {second, 32};
        fan.unique = best >= 0 && second < 0;
        return tracker.Update(fan, start + std::chrono::milliseconds(ms), turn, support, 450.);
    };
    require(!push(0, 0, 22, 326).Fresh(start), "ambiguous fan invented a cold start");
    auto first = push(33, 0, 358);
    auto north = push(66, 3, 52, 1);
    require(north.resolved && north.angle == 1 && north.observed == start+66ms, "resolve second peak across north");
    auto gap = push(100, 2, -1);
    require(gap.angle == 3 && gap.observed == north.observed, "optical yaw or compass clock");
    gap = push(140, 1, -1);
    auto projected = ProjectionHeading(gap, first, start+180ms);
    require(projected.Fresh(start+180ms) && projected.angle == 4., "heading failed across two missed captures");
    require(!gap.Fresh(start+139ms) && !gap.Fresh(start+250ms), "future or stale propagation");
    require(!push(173, 0, -1, -1, 3).Fresh(start+173ms), "weak flow continued compass");
    require(!push(206, 0, 4, 52).Fresh(start+206ms), "broken integral resumed on ambiguous evidence");
    auto fresh = push(239, 0, 4);
    require(fresh.angle == 4 && fresh.Fresh(start+240ms), "fresh fan not recovered");
    AnchorHeading rogue{start+250ms, start+250ms, 120};
    require(!ProjectionHeading(fresh, rogue, start+251ms).Fresh(start+251ms), "single source jumped to another fan");
    auto rejected = push(272, 0, 120);
    require(rejected.conflict && !ProjectionHeading(rejected, rogue, start+273ms).Fresh(start+273ms),
            "rejected heading leaked to display");
    require(push(305, 0, 121).angle == 121, "confirmed new direction not reacquired");
    for (int i=1; i<=60; ++i) {
        auto frame = push(305+33*i, 0, 121, 250);
        if (i>=50) require(!frame.Fresh(start+305ms+33ms*i), "two ambiguous peaks sustained each other");
    }
    // The same map texture can win consistently for half a second.
    // Association may continue, but the display must time out.
    for (int i=0; i<5; ++i) push(2350+33*i, 0, 215);
    for (int i=1; i<=16; ++i) {
        const auto t = start + 2482ms + i*33ms;
        auto frame = push(2482+33*i, 0, 325);
        auto angle = ProjectionHeading(frame, {t,t,325}, t);
        require(!angle.Fresh(t) || (angle.angle == 215 && i <= 6), "persistent false fan overrode level flow");
    }
    require(push(3043, 0, 215).Fresh(start+3043ms), "real fan failed to recover after conflict");
    auto bad = push(3076, 0, 75, -1, 0);
    auto blank = push(3109, 0, -1);
    AnchorHeading cached{start+3076ms, start+3076ms, 75};
    require(bad.conflict && !ProjectionHeading(blank,cached,start+3109ms).Fresh(start+3109ms),
            "rejected fan revived during loss of optical support");
    tracker = {};
    push(2350, 0, 215);
    for (int i=1; i<=12; ++i) {
        auto frame = push(2350+33*i, .1, -1);
        if (i>=8) require(!frame.Fresh(start+2350ms+33ms*i), "missing compass renewed by flow");
    }
}

void walkingView() {
    cv::Mat texture(384, 1200, CV_8U);
    cv::RNG rng(1744);
    rng.fill(texture, cv::RNG::UNIFORM, 30, 220);
    cv::GaussianBlur(texture, texture, {5, 5}, 1.1);
    const auto wide = cv::Mat::zeros(540, 960, CV_8U);
    const auto start = Clock::time_point{} + 40s;
    SceneTracker tracker;
    for (int i = 0; i <= 155; ++i) {
        // Sideways steps on level ground, alternating direction before
        // a long stereo baseline or a camera turn can be established.
        const int offset = std::abs(i % 40 - 20);
        const auto now = start + i * 100ms;
        auto frame = texture(cv::Rect(20 + offset * 3, 0, 890, 384)).clone();
        const Location xyz{80. + .4 * offset, -80., 150.};
        auto result = tracker.Push(frame, wide, now, 0., xyz, now,
                                   i == 0 ? std::optional<double>(-6.) : std::nullopt);
        if (i >= 72 && i <= 116)
            require(result.view && std::abs(result.view->pitch + 6) < 1, "level walking lost supported pitch");
        if (i == 155)
            require(!result.view, "translation without absolute observations kept pitch forever");
    }
}

void stationaryView() {
    cv::Mat panel(384, 890, CV_8U);
    cv::RNG rng(621);
    rng.fill(panel, cv::RNG::UNIFORM, 20, 210);
    cv::GaussianBlur(panel, panel, {5, 5}, 1.1);
    const auto wide = cv::Mat::zeros(540, 960, CV_8U);
    const auto start = Clock::time_point{} + 40s;
    const Location point{-7449, -271, -361};
    SceneTracker tracker;
    auto push = [&](int i, const cv::Mat& frame, std::optional<double> compass, Clock::time_point fixAt) {
        return tracker.Push(frame, wide, start + i * 100ms, compass, point, fixAt,
                            i == 0 ? std::optional<double>(-3.1) : std::nullopt);
    };
    for (int i = 0; i <= 95; ++i) {
        auto result = push(i, panel, 322., start + i * 100ms);
        if (i >= 3)
            require(result.view && std::abs(result.view->pitch + 3.1) < .05,
                    "verified stationary pose expired or drifted");
    }
    cv::Mat shifted;
    cv::warpAffine(panel, shifted, cv::Matx23d(1, 0, 0, 0, 1, 9), panel.size());
    auto motion = push(96, shifted, 322., start + 9600ms);
    require(motion.view && motion.view->pitch > -2.8 && !tracker.TakeStats().still,
            "resume tracking on the first movement after a long rest");
    for (int i = 97; i <= 103; ++i) {
        const auto result = push(i, shifted, {}, start + i * 100ms);
        require(i < 102 || !result.view, "missing compass retained pose");
    }
    tracker.Clear();
    for (int i = 1; i <= 85; ++i)
        require(!push(i, panel, 322., start + i * 100ms).view, "static evidence invented cold pose");

    // Subpixel steps pass the adjacent-frame test, but the scene has
    // moved well past the fixed reference when the absolute pose expires.
    tracker.Clear();
    for (int i = 0; i <= 86; ++i) {
        cv::warpAffine(panel, shifted, cv::Matx23d(1, 0, 0, 0, 1, .15 * std::max(0, i - 55)), panel.size());
        const auto result = push(i, shifted, 322., start + i * 100ms);
        if (i >= 80)
            require(!result.view, "a slow pan renewed a stationary reference");
    }
    tracker.Clear();
    for (int i = 0; i <= 84; ++i) {
        const auto result = push(i, panel, 322., start + std::min(i, 64) * 100ms);
        if (i >= 76)
            require(!result.view, "a stale location kept a stationary pose alive");
    }
    tracker.Clear();
    for (int i = 0; i <= 109; ++i) {
        const auto result = push(i, i < 80 ? panel : shifted, 322., start + i * 100ms);
        if (i == 86)
            require(result.view && result.view->pitch > -2.8, "continuous tracks dropped before a new fit");
        if (i >= 104)
            require(!result.view, "a changed view cannot renew the original stationary pose");
    }
}

// Use two genuine frames to check the worker, including its shutdown path.
void delayedPatch() {
    Scene::Motion motion;
    SceneStats stats;
    Scene::Capture first{};
    first.at = Clock::time_point{} + 30s;
    first.fov = 74;
    first.panel.create(384, 890, CV_8U);
    cv::RNG rng(72);
    rng.fill(first.panel, cv::RNG::UNIFORM, 10, 230);
    cv::GaussianBlur(first.panel, first.panel, {5, 5}, 1.25);
    first.wide = cv::Mat::zeros(540, 960, CV_8U);
    auto second = first;
    second.at += 33ms;
    second.panel.release();
    cv::warpAffine(first.panel, second.panel, cv::Matx23d(1, 0, 0, 0, 1, 32), first.panel.size());
    motion.Submit(first, stats);
    motion.Submit(second, stats);
    const auto deadline = Clock::now() + 5s;
    std::vector<Scene::Observation> updates;
    while (updates.empty() && Clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
        updates = motion.Drain(stats);
    }
    require(updates.size() == 1 && updates.front().at == second.at && updates.front().tilt &&
                std::abs(*updates.front().tilt - 2.1) < .25,
            "late patch has wrong timestamp or sign");
    first.at = second.at + 33ms;
    motion.Submit(first, stats);
    motion.Clear();
    second.at = first.at + 33ms;
    motion.Submit(second, stats);
    first.at = second.at + 33ms;
    motion.Submit(first, stats);
    const auto end = Clock::now() + 5s;
    updates.clear();
    while (updates.empty() && Clock::now() < end) {
        std::this_thread::sleep_for(1ms);
        updates = motion.Drain(stats);
    }
    require(updates.size() == 1 && updates.front().at == first.at && updates.front().tilt &&
                *updates.front().tilt < -1.8,
            "old patch crossed a capture reset");
}
} // namespace

int main() try {
    cv::setNumThreads(1);
    require(WindowRegion({2560, 1440}) == cv::Rect(420, 120, 1780, 768), "capture footprint");
    require(WindowRegion({1280, 720}) == cv::Rect(210, 60, 890, 384), "scaled footprint");
    require(WindowRegion({2560, 1600}) == cv::Rect(420, 200, 1780, 768), "16:10 keeps the lens centre");
    require(WindowRegion({3440, 1440}) == cv::Rect(860, 120, 1780, 768), "21:9 keeps the lens centre");
    require(WindowRegion({5120, 1440}) == cv::Rect(1700, 120, 1780, 768), "32:9 keeps the lens centre");
    require(WindowRegion({1920, 539}).empty(), "short ultrawide frame");
    require(WindowRegion({1024, 768}).empty(), "unknown geometry");
    captureGeometry();
    require(!ReadInstrument(cv::Mat::zeros(384, 890, CV_8U)).Forward(), "blank HUD");
    auto now = Clock::time_point{} + 10s;
    DirectionHud::AnchorAlignment a{now - 100ms, now, 1, 2, -1, 1};
    require(a.Applies(now - 100ms, now), "eligible render offset");
    require(!a.Applies(now - 80ms, now), "a new reading cannot reuse the previous correction");
    require(!a.Applies(now - 100ms, now + 130ms), "stale camera adjustment");
    exercise(353., -26., 1.32);
    exercise(5., -9., -1.6);
    exercise(92., 12., 1.18);
    scene(353., -26., 1.32);
    scene(5., -9., -1.6);
    scene(92., 12., 1.18);
    scene(353., -26., 1.32, {1920,1200});
    scene(5., -9., -1.6, {2560,1080});
    scene(92., 12., 1.18, {3840,1080});
    stationaryView();
    walkingView();
    headingContinuity();
    sampleCadence();
    delayedPatch();
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
