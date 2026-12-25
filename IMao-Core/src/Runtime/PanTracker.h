#pragma once
#include "VisualPitch.h"
#include "AnchorAlignment.h"
#include <array>
#include <memory>

namespace DirectionHud::Vision {
// Pixel coordinates in the 890 x 190 scenery crop of a 1280 x 720 view.
struct PanFix {
    double pitch, yaw, quality;
    int inliers;
};
std::optional<PanFix> SolvePan(const std::vector<PanPair>& points,double observedTurn);
std::optional<Reading> MatchTilt(const std::vector<PanPair>& points,double pitch,double turn);

using Location = std::array<double,3>;
enum class Source { None, Flow, Manual, Turn, Recovered, Flight, Window, Gauge };
struct PanResult {
    std::optional<Reading> view;
    Source source=Source::None;
    double horizontalFov=fov;
    double eastSpeed=0,southSpeed=0;
    double rightOffset=0;
    AnchorAlignment adjustment{};
    AnchorPivot pivot = AnchorPivot::Surveyed;
    AnchorHeading bearing{};
};

// All frames and poses are transient and owned by the vision worker.
class PanTracker {
public:
    PanTracker();
    ~PanTracker();
    void Clear();
    PanResult Push(cv::Mat scene,Clock::time_point at,std::optional<double> heading,
                   std::optional<Location> position,std::optional<double> manualSeed={},
                   Clock::time_point positionAt={});
private:
    struct State;
    std::unique_ptr<State> state;
};
}
