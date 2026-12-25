#pragma once
#include <opencv2/core.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <numbers>
#include <optional>
#include <vector>

namespace DirectionHud::Vision {
using Clock = std::chrono::steady_clock;
inline constexpr double fov = 74.;
inline constexpr double resetPitch = -7.5;
inline constexpr std::chrono::milliseconds referenceLifetime{850};
// Only the active preview asks the WGC producer for scenery.
inline std::atomic_bool requested{false};

// The optical solvers share a centred 1280x720 pinhole camera. Take the
// largest such view without stretching either axis. HUD boxes remain in
// client coordinates, including those outside this part of the scene.
inline cv::Rect SceneRegion(cv::Size size) {
    if (size.height < 540) return {};
    const double aspect = double(size.width) / size.height;
    if (aspect < 16./10. - .005 || aspect > 32./9. + .005) return {};
    const int w = (std::min)(size.width, int(std::lround(size.height * (16./9.))));
    const int h = (std::min)(size.height, int(std::lround(size.width * (9./16.))));
    return {(size.width-w)/2, (size.height-h)/2, w, h};
}

// The tracker estimates horizontal FOV inside the crop. The projection
// uses the full client width, so preserve the measured focal length in px.
inline double ClientFov(cv::Size client, double measured) {
    const auto scene = SceneRegion(client);
    if (scene.empty() || !(measured > 0 && measured < 180)) return 0;
    if (scene.width == client.width) return measured;
    constexpr double halfDegree = std::numbers::pi / 360.;
    return std::atan(std::tan(measured * halfDegree) * client.width / scene.width) / halfDegree;
}

inline cv::Rect ScenePanel(cv::Size size, int bottom) {
    const auto scene = SceneRegion(size);
    if (scene.empty()) return {};
    const auto x=[&](int a){return scene.x + int(std::lround(scene.width*a/2560.));};
    const auto y=[&](int a){return scene.y + int(std::lround(scene.height*a/1440.));};
    return {x(420), y(120), x(2200)-x(420), y(bottom)-y(120)};
}

inline cv::Rect Region(cv::Size size) { return ScenePanel(size,314); }
inline cv::Rect PanRegion(cv::Size size) { return ScenePanel(size,500); }
inline cv::Rect WindowRegion(cv::Size size) { return ScenePanel(size,888); }

cv::Mat Strip(const cv::Mat& region);
cv::Mat Scenery(const cv::Mat& region);
double RefineHeading(const cv::Mat& minimap, double coarse);

struct Reading {
    double pitch;
    int inliers;
};
struct PanPair {cv::Point2f before,after;};
class Tracker {
public:
    std::optional<Reading> Push(cv::Mat strip, Clock::time_point time, double initialPitch,
                                const std::vector<PanPair>* liveTracks=nullptr);
    void Clear() { history.clear(); }
    void Correct(double degrees) {
        for (auto& ref:history) ref.pitch+=degrees;
    }
private:
    struct Reference {
        cv::Mat pixels;
        Clock::time_point time;
        double pitch;
        std::vector<cv::KeyPoint> keys;
        cv::Mat descriptors;
        bool extracted=false;
        void Extract();
    };
    std::deque<Reference> history;
};
}
