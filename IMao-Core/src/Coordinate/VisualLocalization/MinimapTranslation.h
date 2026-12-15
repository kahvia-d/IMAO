#pragma once
#include <opencv2/core/types.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <vector>

namespace MinimapTranslation {
struct TranslationVote {
    cv::Point2d mapCenter;
    cv::Point2f minimapPoint;
    float descriptorDistance = 0.0f;
};

// Compare independent minimap landmarks within each *proposed* position.
// Globally removing duplicates would also discard the same landmark's
// legitimate hypotheses on other maps. Keep the strongest descriptor per
// corner, including adjacent octaves, before computing any median.
inline std::vector<std::size_t> Support(const std::vector<TranslationVote>& votes, double radius) {
    std::vector<std::size_t> order(votes.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](auto i, auto j) {
        const auto& a = votes[i].mapCenter;
        const auto& b = votes[j].mapCenter;
        return a.x != b.x ? a.x < b.x : (a.y != b.y ? a.y < b.y : i < j);
    });
    std::vector<std::size_t> best, support;
    double bestSpread = std::numeric_limits<double>::infinity();
    std::size_t left = 0;
    for (auto anchor : order) {
        const auto center = votes[anchor].mapCenter;
        while (votes[order[left]].mapCenter.x < center.x - radius) ++left;
        support.clear();
        for (auto i = left; i < order.size(); ++i) {
            const auto index = order[i];
            const auto& vote = votes[index];
            const auto delta = vote.mapCenter - center;
            if (delta.x > radius) break;
            if (delta.dot(delta) > radius * radius) continue;
            const auto duplicate = std::find_if(support.begin(), support.end(), [&](auto other) {
                const auto d = votes[other].minimapPoint - vote.minimapPoint;
                return d.dot(d) < 9.f;
            });
            if (duplicate == support.end()) support.push_back(index);
            else if (vote.descriptorDistance < votes[*duplicate].descriptorDistance) *duplicate = index;
        }
        if (support.size() < best.size()) continue;
        double spread = 0;
        for (auto i : support) spread += cv::norm(votes[i].mapCenter - center);
        if (support.size() > best.size() || spread < bestSpread) {
            best = support;
            bestSpread = spread;
        }
    }
    return best;
}
}
