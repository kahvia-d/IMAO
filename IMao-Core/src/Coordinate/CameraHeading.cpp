#include "CameraHeading.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace DirectionHud {
FanReadings CameraFan(const cv::Mat& minimap) {
    const int size = minimap.cols;
    if (size < 80 || std::abs(size - minimap.rows) > 2 ||
        (minimap.type() != CV_8UC3 && minimap.type() != CV_8UC4)) return {};
    // Sample the ring outside the character pointer and inside the bezel. A fan
    // brightens most radii on entry, then darkens them together ~65 degrees later.
    // Clipping each vote prevents a handful of bright icons from winning.
    static const auto rays = [] {
        std::array<cv::Point2f, 360> result;
        for (int i = 0; i < 360; ++i) {
            const double a = i * CV_PI / 180;
            result[i] = {float(std::sin(a)), float(-std::cos(a))};
        }
        return result;
    }();
    constexpr int count = 24;
    int samples[360][count];
    const int channels = minimap.channels();
    for (int a = 0; a < 360; ++a) {
        for (int i = 0; i < count; ++i) {
            const float r = size * (.155f + i * .013f);
            const int x = int(size * .506f + r * rays[a].x);
            const int y = int(minimap.rows * .509f + r * rays[a].y);
            const auto* pixel = minimap.ptr(y) + channels * x;
            samples[a][i] = (pixel[0] + 2 * pixel[1] + pixel[2]) / 4;
        }
    }
    std::array<double,360> edges{};
    for (int a = 0; a < 360; ++a) {
        int sum = 0, votes = 0;
        for (int i = 0; i < count; ++i) {
            const int d = samples[(a+3)%360][i] - samples[(a+357)%360][i];
            sum += std::clamp(d, -32, 32);
            votes += (d >= 8) - (d <= -8);
        }
        if (std::abs(votes) >= count / 2) edges[a] = double(sum) / count;
    }
    std::array<double,720> scores{};
    for (int a = 0; a < 360; ++a) {
        if (edges[a] < 8) continue;
        for (int span = 60; span <= 70; ++span) {
            const double exit = -edges[(a+span)%360];
            if (exit < 8) continue;
            auto& score = scores[(2*a+span)%720];
            score = std::max(score, std::min(edges[a], exit) + .4*(edges[a]+exit) - .6*std::abs(span-65));
        }
    }
    FanReadings result;
    auto remaining = scores;
    for (auto& candidate : result.peaks) {
        const int peak = int(std::max_element(remaining.begin(), remaining.end()) - remaining.begin());
        if (remaining[peak] < 18) break;
        double weighted = 0, total = 0;
        for (int offset = -18; offset <= 18; ++offset) {
            const int index = (peak + 720 + offset) % 720;
            remaining[index] = 0;
            if (std::abs(offset) <= 8) {
                weighted += offset * scores[index] * scores[index];
                total += scores[index] * scores[index];
            }
        }
        candidate = {std::fmod(360 + .5 * (peak + weighted/total), 360.), scores[peak]};
        if (&candidate == &result.peaks.front()) {
            result.unique = *std::max_element(remaining.begin(), remaining.end()) <= .78 * scores[peak];
            if (result.unique) break;
        }
    }
    return result;
}

std::optional<double> CameraHeading(const cv::Mat& minimap) {
    const auto fan = CameraFan(minimap);
    if (!fan.unique) return {};
    return fan.peaks[0].angle;
}
}
