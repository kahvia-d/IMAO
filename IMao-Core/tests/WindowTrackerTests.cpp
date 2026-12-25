#include "Runtime/WindowTracker.h"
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
} // namespace

int main() try {
    cv::setNumThreads(1);
    require(WindowRegion({2560, 1440}) == cv::Rect(420, 120, 1780, 768), "capture footprint");
    require(WindowRegion({1280, 720}) == cv::Rect(210, 60, 890, 384), "scaled footprint");
    require(WindowRegion({1024, 768}).empty(), "unknown geometry");
    require(!ReadInstrument(cv::Mat::zeros(384, 890, CV_8U)).Forward(), "blank HUD");
    auto now = Clock::time_point{} + 10s;
    DirectionHud::AnchorAlignment a{now - 100ms, now, 1, 2, -1, 1};
    require(a.Applies(now - 100ms, now), "eligible render offset");
    require(!a.Applies(now - 80ms, now), "a new reading cannot reuse the previous correction");
    require(!a.Applies(now - 100ms, now + 130ms), "stale camera adjustment");
    exercise(353., -26., 1.32);
    exercise(5., -9., -1.6);
    exercise(92., 12., 1.18);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
