#pragma once
#include "PanTracker.h"

namespace DirectionHud::Vision {
// Short, local coordinate frame. Never retained across captures after reset.
struct Instrument {
    double boost = -1;     // -1 = no forward reticle
    double depression = 0; // negative only for the steep orbit gauge
    bool Forward() const { return boost >= 0; }
    double Fov() const { return Forward() ? 86 + 8 * boost : fov; }
    double Offset() const { return Forward() ? 1.15 * (1 - boost) : 0; }
};
Instrument ReadInstrument(const cv::Mat& panel);

struct WindowFit {
    Clock::time_point at{};
    double heading{}, pitch{}, sigma{}, span{}, shift{};
    int count{};
    cv::Vec3d correction{}; // at capture, east, south, up
    double bias{};
    double residual{};
    bool aligned{};
};
struct WindowState {
    Instrument instrument{};
    PanResult tracked{};
    std::optional<WindowFit> fit;
    double tilt{}, turn{}, angle{}, spread{}, slope{}, speed{}, mismatch{};
    int inliers{};
};
class WindowTracker {
  public:
    WindowTracker();
    ~WindowTracker();
    void Clear();
    WindowState Push(const cv::Mat& panel, Clock::time_point at, std::optional<double> heading,
                     std::optional<Location> player, Clock::time_point measured, std::optional<double> pitch);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace DirectionHud::Vision
