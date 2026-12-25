#pragma once
#include "Runtime/WindowTracker.h"

namespace DirectionHud::Vision::Scene {
using Time = Clock::time_point;
struct Mark {
    unsigned id;
    cv::Point2f xy;
};
struct Capture {
    Time at{}, measured{};
    std::optional<Location> player;
    double heading = -1, speed{}, tilt{}, fov{}, turn{}, angle{}, prior{};
    int count{}, initial{};
    cv::Mat panel, wide;
    std::vector<Mark> marks;
};
struct Observation {
    Time at{};
    std::optional<double> tilt, turn, lift;
    bool supported = false, correctionOnly = false;
};

// Independent, bounded image queues. Submit and drain run exclusively on
// the vision worker. Clear invalidates even work already in flight.
class Motion {
  public:
    Motion();
    ~Motion();
    void Clear();
    void Submit(Capture input, SceneStats& stats);
    std::vector<Observation> Drain(SceneStats& stats);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace DirectionHud::Vision::Scene
