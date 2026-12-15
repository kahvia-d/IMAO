#pragma once

#include "GlobalVisualLocalizer.h"
#include "MinimapTrackingGeometry.h"
#include "../../Feature/Match/ExactDescriptorMatcher.h"
#include <opencv2/calib3d.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <tuple>

namespace MinimapTerrainRefinement {
using Pair = std::array<cv::DMatch, 2>;

// A pair of reciprocal SURF matches can request a finer measurement, never a fix.
// Work only in the north-up frame. Neither a world coordinate nor an old lock
// is allowed to create a seed. Reject competing translations within a tile.
inline std::optional<cv::Point2d> Seed(const ImageFeatureData& map, const ImageFeatureData& query,
    std::span<const Pair> forward, std::span<const int> reverse, cv::Point2d center, double scale) {
    if (!std::isfinite(scale) || scale <= 0 || reverse.size() != query.imgKeypoints.size()) return {};
    struct Vote { cv::Point2d point, position; };
    std::array<Vote, 64> votes;
    size_t count = 0;
    std::optional<cv::Point2d> result;
    for (const auto& [first, second] : forward) {
        if (static_cast<size_t>(first.queryIdx) >= map.imgKeypoints.size() ||
            static_cast<size_t>(first.trainIdx) >= reverse.size()) return {};
        if (first.distance >= 0.5f || first.distance >= 0.65f * second.distance ||
            reverse[first.trainIdx] != first.queryIdx) continue;
        const cv::Point2d source = query.imgKeypoints[first.trainIdx].pt;
        const cv::Point2d target = map.imgKeypoints[first.queryIdx].pt;
        const auto position = target - (source - center) * scale;
        if (count == votes.size()) return {};
        for (size_t i = 0; i < count; ++i) {
            const auto& other = votes[i];
            if (cv::norm(position - other.position) > 2.0 || cv::norm(source - other.point) < 40.0) continue;
            const auto midpoint = (position + other.position) * 0.5;
            if (result && cv::norm(*result - midpoint) > 6.0) return {};
            if (!result) result = midpoint;
        }
        votes[count++] = {source, position};
    }
    return result;
}

// Check the proposed translation with additional low-contrast landmarks. Only
// compare descriptors near the projection and of compatible keypoint size.
// Retain one-to-one correspondences, then fit the pose independently of the seed.
inline std::optional<VisualLocalizationCandidate> Verify(const ImageFeatureData& map,
    const ImageFeatureData& detail, cv::Size size, int scene, double scale, cv::Point2d seed,
    const std::function<bool()>& interrupted = {}) {
    constexpr int minimum = 8;
    constexpr double window = 12.0;
    const int n = detail.imgDescriptors.rows;
    if (size.empty() || !std::isfinite(scale) || scale <= 0 || !std::isfinite(seed.x) || !std::isfinite(seed.y) ||
        n < minimum || n > 512 || map.imgDescriptors.cols != 128 ||
        detail.imgKeypoints.size() != static_cast<size_t>(n) ||
        map.imgKeypoints.size() != static_cast<size_t>(map.imgDescriptors.rows) ||
        detail.imgDescriptors.cols != 128 || detail.imgDescriptors.type() != CV_32FC1) return {};
    const cv::Point2d center(size.width * 0.5, size.height * 0.5);
    struct Projected { cv::Point2d point; double size; int row = -1; float distance = 0.6f; };
    std::vector<Projected> projected;
    projected.reserve(n);
    for (const auto& key : detail.imgKeypoints)
        projected.push_back({seed + (cv::Point2d(key.pt) - center) * scale, key.size * scale});
    std::vector<cv::DMatch> matches;
    float descriptor[128];
    const double radius = size.width * 0.5 * scale + window;
    for (int row = 0; row < map.imgDescriptors.rows; ++row) {
        if ((row & 255) == 0 && interrupted && interrupted()) throw SearchInterrupted{};
        const auto& key = map.imgKeypoints[row];
        if (std::abs(key.pt.x - seed.x) > radius || std::abs(key.pt.y - seed.y) > radius) continue;
        int best = -1;
        bool decoded = false;
        // Keep an absolute distance cap even if the window has only one observation.
        float first = 0.8f, second = 0.8f;
        for (int j = 0; j < n; ++j) {
            auto& p = projected[j];
            const double dx = key.pt.x - p.point.x, dy = key.pt.y - p.point.y;
            if (dx * dx + dy * dy > window * window || key.size < p.size * 0.8 || key.size > p.size * 1.25) continue;
            if (!decoded) {
                map.CopyDescriptorRowTo(row, descriptor);
                decoded = true;
            }
            const float d = std::sqrt(cv::hal::normL2Sqr_(descriptor, detail.imgDescriptors.ptr<float>(j), 128));
#ifdef IMAO_VISUAL_REGRESSION
            ++replayMinimapPairs;
#endif
            if (d < p.distance) { p.distance = d; p.row = row; }
            if (d < first) { second = first; first = d; best = j; }
            else if (d < second) second = d;
        }
        if (best >= 0 && first < 0.72f * second) matches.emplace_back(row, best, first);
    }
    std::erase_if(matches, [&](const auto& m) { return projected[m.trainIdx].row != m.queryIdx; });
    if (matches.size() < minimum) return {};
    std::sort(matches.begin(), matches.end(), [](const auto& a, const auto& b) {
        return std::tie(a.distance, a.queryIdx) < std::tie(b.distance, b.queryIdx);
    });
    std::vector<cv::Point2f> src, dst;
    for (const auto& match : matches) {
        const auto& q = detail.imgKeypoints[match.trainIdx].pt;
        const auto& p = map.imgKeypoints[match.queryIdx].pt;
        // Multiple octaves at one corner count as one landmark.
        bool duplicate = false;
        for (size_t i = 0; i < src.size(); ++i)
            if (cv::norm(src[i] - q) < 3 || cv::norm(dst[i] - p) < 3) { duplicate = true; break; }
        if (!duplicate) { src.push_back(q); dst.push_back(p); }
    }
    if (src.size() < minimum) return {};
    cv::Mat mask;
    const auto fit = cv::estimateAffinePartial2D(src, dst, mask, cv::RANSAC, 3.0, 500, 0.99, 10);
    if (fit.empty() || cv::countNonZero(mask) < 6) return {};
    const auto x = fit.at<double>(0, 0), y = fit.at<double>(1, 0);
    if (std::abs(std::hypot(x, y) / scale - 1.0) > 0.05 || std::abs(std::atan2(y, x)) > 0.08) return {};
    const auto fixed = FitMinimapTrackingTranslation(src, dst, size, mask, scale);
    if (fixed.empty()) return {};
    const cv::Point2d position(fixed.at<double>(0, 2) + center.x * scale,
                               fixed.at<double>(1, 2) + center.y * scale);
    if (cv::norm(position - seed) > 3.0) return {};
    std::array<bool, 4> quadrants{};
    std::vector<double> errors;
    for (int i = 0; i < mask.rows; ++i) {
        if (!mask.at<uint8_t>(i)) continue;
        const auto delta = cv::Point2d(src[i]) - center;
        quadrants[(delta.x >= 0) + 2 * (delta.y >= 0)] = true;
        errors.push_back(cv::norm(position + delta * scale - cv::Point2d(dst[i])));
    }
    const int coverage = static_cast<int>(std::count(quadrants.begin(), quadrants.end(), true));
    if (coverage < 2 || errors.size() < minimum || errors.size() * 2 < src.size()) return {};
    std::sort(errors.begin(), errors.end());
    if (errors[errors.size()/2] > 1.5) return {};
    VisualLocalizationCandidate result;
    if (coverage == 2) {
        if (errors.size() < .65 * src.size() || errors[errors.size()/2] > 1.2 ||
            !HasDistributedTerrain(src, dst, mask, center, position, scale)) return {};
        result.distributedTerrain = true;
    }
    result.sceneId = scene;
    result.mapCenter = {position.x, position.y};
    result.affineEstimated = result.scaleWithinExpectedRange = true;
    result.scale = scale;
    result.mutualMatchCount = static_cast<int>(src.size());
    result.inlierCount = static_cast<int>(errors.size());
    result.inlierRatio = static_cast<double>(errors.size()) / src.size();
    result.coveredQuadrants = coverage;
    result.medianReprojectionError = errors[errors.size()/2];
    result.quality = VisualLocalizationQuality::Marginal;
    return result;
}
}
