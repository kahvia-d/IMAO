#pragma once
#include "App/MapViewportCandidates.h"
#include "App/MapViewportMatch.h"
#include "Feature/Match/OwnedFlannMatcher.h"
#include <nlohmann/json.hpp>
#include <chrono>
#include <map>

// Offline only. Reuse fixed map tiles across arbitrary winning windows.
// Time index construction separately to measure the optimistic case where
// every partition is already built and resident. No snapshot files change.
class ViewportPartitions {
    using Clock = std::chrono::steady_clock;
    using Pairs = std::vector<std::vector<cv::DMatch>>;
    struct Shard {
        std::vector<std::uint32_t> rows;
        std::unique_ptr<OwnedFlannMatcher> index;
        size_t bytes = 0;
        uint64_t touched = 0;
    };
    ViewportWorkerPool workers_;
    std::map<std::uint32_t, Shard> shards_;
    size_t bytes_ = 0;
    uint64_t tick_ = 0;
    static double Ms(Clock::time_point t) {
        return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
    }
    static bool Same(const ImageFeatureData& map, int a, int b) {
        if (a == b) return true;
        if (map.imgKeypoints[a].pt != map.imgKeypoints[b].pt) return false;
        std::array<float, MapVisualIndex::DescriptorColumns> left, right;
        map.CopyDescriptorRowTo(a, left.data());
        map.CopyDescriptorRowTo(b, right.data());
        return std::memcmp(left.data(), right.data(), sizeof(left)) == 0;
    }
    static void Merge(const ImageFeatureData& map, const cv::DMatch& candidate, std::vector<cv::DMatch>& top) {
        // Tile windows overlap. The same physical observation cannot serve
        // as both neighbours in the ratio test, including encoded aliases.
        for (const auto& previous : top)
            if (Same(map, candidate.trainIdx, previous.trainIdx)) return;
        const auto position = std::lower_bound(top.begin(), top.end(), candidate,
            [](const auto& a, const auto& b) {
                return a.distance != b.distance ? a.distance < b.distance : a.trainIdx < b.trainIdx;
            });
        if (position == top.end() && top.size() == 2) return;
        top.insert(position, candidate);
        if (top.size() > 2) top.pop_back();
    }

public:
    nlohmann::json Compare(const RuntimeFeatureResources& resources, const cv::Mat& crop,
        const ViewportExperimentSample& sample, const MapViewportLocalizationResult& baseline) {
        using namespace MapViewportCandidates;
        if (sample.tiles.empty() || sample.query.imgDescriptors.empty() ||
            resources.map.imgDescriptors.cols != MapVisualIndex::DescriptorColumns)
            throw std::runtime_error("missing viewport experiment sample");
        const auto& query = sample.query.imgDescriptors;
        Pairs pairs;
        double windowMs, windowSearch, windowGeometry;
        size_t windowBytes;
        MapViewportLocalizationResult reference;
        {
            const auto start = Clock::now();
            auto candidates = SelectSceneCandidates(resources, sample.tiles);
            OwnedFlannMatcher whole(candidates.imgDescriptors);
            windowMs = Ms(start);
            windowBytes = whole.IndexBytes() + whole.DescriptorBytes() +
                candidates.imgKeypoints.capacity() * sizeof(cv::KeyPoint);
            const auto search = Clock::now();
            whole.knnMatch(query, pairs, 2, &workers_);
            windowSearch = Ms(search);
            const auto verify = Clock::now();
            reference.accepted = MapViewportMatch::TryMatch(sample.query, crop, candidates,
                FilterGoodMatches(pairs), reference);
            windowGeometry = Ms(verify);
        }
        double buildMs = 0, searchMs = 0;
        size_t hits = 0, needed = 0, indexBytes = 0;
        Pairs top(query.rows);
        for (auto& row : top) row.reserve(3);
        for (const auto tile : sample.tiles) {
            if (tile >= resources.visualIndex.tiles.size() || TileScene(resources, tile) != baseline.sceneId)
                throw std::runtime_error("unrelated map tile in viewport experiment");
            auto it = shards_.find(tile);
            if (it == shards_.end()) {
                const auto start = Clock::now();
                Shard shard;
                const auto selected = SelectCandidateRows(resources, {tile});
                shard.rows = UniqueFeatureRows(resources.map, selected);
                if (!shard.rows.empty()) {
                    const auto features = MaterializeUniqueRows(resources.map, shard.rows, {});
                    shard.index = std::make_unique<OwnedFlannMatcher>(features.imgDescriptors);
                    shard.bytes = shard.rows.capacity()*sizeof(uint32_t) +
                        shard.index->DescriptorBytes() + shard.index->IndexBytes();
                }
                while (!shards_.empty() && (bytes_ + shard.bytes > 48 * 1024 * 1024 || shards_.size() >= 256)) {
                    auto victim = std::min_element(shards_.begin(), shards_.end(),
                        [](const auto& a, const auto& b) { return a.second.touched < b.second.touched; });
                    bytes_ -= victim->second.bytes;
                    shards_.erase(victim);
                }
                bytes_ += shard.bytes;
                it = shards_.emplace(tile, std::move(shard)).first;
                buildMs += Ms(start);
            } else ++hits;
            auto& shard = it->second;
            shard.touched = ++tick_;
            if (shard.index) {
                indexBytes += shard.index->IndexBytes();
                needed += shard.bytes;
                const auto start = Clock::now();
                shard.index->knnMatch(query, pairs, std::min(2, int(shard.rows.size())), &workers_);
                for (const auto& row : pairs) for (auto match : row) {
                    match.trainIdx = static_cast<int>(shard.rows.at(match.trainIdx));
                    Merge(resources.map, match, top[match.queryIdx]);
                }
                searchMs += Ms(start);
            }
            if (bytes_ > 48 * 1024 * 1024) {
                bytes_ -= shard.bytes;
                shards_.erase(it);
            }
        }
        MapViewportLocalizationResult merged;
        const auto verify = Clock::now();
        merged.accepted = MapViewportMatch::TryMatch(sample.query, crop, resources.map,
            FilterGoodMatches(top), merged);
        const double geometry = Ms(verify);
        const auto delta = [&](const auto& r) {
            return r.accepted ? std::hypot(r.centerMapCoordinate.x - baseline.centerMapCoordinate.x,
                r.centerMapCoordinate.y - baseline.centerMapCoordinate.y) : -1.;
        };
        return {{"tiles", sample.tiles.size()}, {"hits", hits}, {"queryRows", query.rows},
            {"windowBuildMs", windowMs}, {"windowSearchMs", windowSearch}, {"windowGeometryMs", windowGeometry},
            {"windowBytes", windowBytes}, {"windowAccepted", reference.accepted}, {"windowDelta", delta(reference)},
            {"partitionBuildMs", buildMs}, {"partitionSearchMs", searchMs}, {"partitionGeometryMs", geometry},
            {"partitionBytes", needed}, {"indexBytes", indexBytes}, {"cacheBytes", bytes_},
            {"partitionAccepted", merged.accepted}, {"partitionDelta", delta(merged)},
            {"inliers", merged.inlierCount}, {"windowInliers", reference.inlierCount}};
    }
};
