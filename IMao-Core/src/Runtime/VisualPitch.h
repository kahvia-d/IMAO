#pragma once
#include <opencv2/core.hpp>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <optional>
#include <vector>

namespace DirectionHud::Vision {
using Clock = std::chrono::steady_clock;
inline constexpr double fov = 74.;
inline constexpr double resetPitch = -7.5;
inline constexpr std::chrono::milliseconds referenceLifetime{850};
// Only the active preview asks the WGC producer for scenery.
inline std::atomic_bool requested{false};

inline cv::Rect Region(cv::Size size) {
    if (size.height < 540 || std::abs(double(size.width)/size.height - 16./9.) > .005) return {};
    const auto x=[&](int a){return int(std::lround(size.width*a/2560.));};
    const auto y=[&](int a){return int(std::lround(size.height*a/1440.));};
    return {x(420), y(120), x(2200)-x(420), y(314)-y(120)};
}

inline cv::Rect PanRegion(cv::Size size) {
    auto box=Region(size);
    if (!box.empty()) box.height=int(std::lround(size.height*500./1440.))-box.y;
    return box;
}

inline cv::Rect WindowRegion(cv::Size size) {
    auto box=Region(size);
    if (!box.empty()) box.height=int(std::lround(size.height*888./1440.))-box.y;
    return box;
}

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
