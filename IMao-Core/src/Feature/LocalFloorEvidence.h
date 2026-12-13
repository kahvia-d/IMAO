#pragma once
#include "LayeredFloorIndex.h"
#include "RuntimeFeatureRepository.h"
#include "../Coordinate/VisualLocalization/MinimapTerrainEvidence.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_set>
#ifdef IMAO_VISUAL_REGRESSION
#include "Match/LayerMatchReuse.h"
#endif

namespace LayeredFloors::Local {

// Descriptor rows and their projected positions stay aligned across mapping and
// quantization. Only the rows within sight of this fix are decoded.
struct Candidate {
    const ImageFeatureData& data;
    std::vector<int> rows;
    std::vector<cv::Point2f> points;
    std::vector<std::uint8_t> own;
    void Add(int row, cv::Point2f point) {
        rows.push_back(row);
        points.push_back(point);
    }
};

struct Support { int total = 0, own = 0, aligned = 0, alignedOwn = 0; };

inline Support Match(const ImageFeatureData& query, const Candidate& target, cv::Point2f center, float scale,
                     const std::vector<std::uint8_t>* ownMask = nullptr) {
    if (target.rows.size() < 2 || query.imgDescriptors.empty()) return {};
    std::vector<std::vector<cv::DMatch>> pairs;
#ifdef IMAO_VISUAL_REGRESSION
    if (!LayerMatchReuse::current || !LayerMatchReuse::current->Neighbors(target.data,query,target.rows,pairs))
#endif
    {
        cv::Mat decoded(static_cast<int>(target.rows.size()), target.data.imgDescriptors.cols, CV_32F);
        for (int i = 0; i < decoded.rows; ++i)
            target.data.CopyDescriptorRowTo(target.rows[i], decoded.ptr<float>(i));
        cv::BFMatcher(cv::NORM_L2).knnMatch(query.imgDescriptors, decoded, pairs, 2);
    }
    std::vector<std::uint8_t> used(target.rows.size());
    // The original test permits a lagging position. For the second test the
    // nearest neighbour must land close to its predicted position as well.
    constexpr std::uint8_t strict = 1, aligned = 2;
    struct Pair { cv::Point2f delta, point; bool own, clear; std::uint8_t tests; };
    std::vector<Pair> accepted;
    for (const auto& pair : pairs) {
        if (pair.size() < 2 || pair[0].distance >= .6f) continue;
        const auto& hit = pair[0];
        const bool clear = hit.distance < .75f * pair[1].distance;
        if (!clear && (!ownMask || hit.distance >= .95f * pair[1].distance)) continue;
        const auto offset = (query.imgKeypoints[hit.queryIdx].pt - cv::Point2f(92,92)) * scale;
        const auto delta = target.points[hit.trainIdx] - center - offset;
        const auto squared = delta.dot(delta);
        std::uint8_t tests = 0;
        if (clear && squared <= 32.f*32.f) tests |= strict;
        if (ownMask && squared <= 10.f*10.f) tests |= aligned;
        tests = static_cast<std::uint8_t>(tests & ~used[hit.trainIdx]);
        if (!tests) continue;
        used[hit.trainIdx] |= tests;
        accepted.push_back({delta,offset,!ownMask || (*ownMask)[hit.trainIdx] != 0,clear,tests});
    }
    Support best;
    for (const auto& anchor : accepted) {
        int count = 0, own = 0, tight = 0, art = 0, anchors = 0;
        bool spread = false;
        for (const auto& hit : accepted) {
            const auto both = anchor.tests & hit.tests;
            if (!both) continue;
            const auto residual = hit.delta - anchor.delta;
            const auto squared = residual.dot(residual);
            if ((both & strict) && squared <= 6.f*6.f) {
                ++count;
                if (hit.own) ++own;
            }
            if ((both & aligned) && squared <= 4.f*4.f) {
                ++tight;
                if (hit.own) ++art;
                if (hit.clear) ++anchors;
                const auto separation = hit.point - anchor.point;
                spread |= separation.dot(separation) >= 12.f*12.f;
            }
        }
        if (count > best.total || (count == best.total && own > best.own)) {
            best.total = count;
            best.own = own;
        }
        if (anchors >= 2 && spread &&
            (tight > best.aligned || (tight == best.aligned && art > best.alignedOwn))) {
            best.aligned = tight;
            best.alignedOwn = art;
        }
    }
    return best;
}

// Tile packs merge surface and layered appearances into the localization
// index. Projected SURF keypoints in both are not independent surface evidence.
inline std::uint64_t PointKey(cv::Point2f p) {
    const auto x = static_cast<std::uint32_t>(std::lround(p.x * 4));
    const auto y = static_cast<std::uint32_t>(std::lround(p.y * 4));
    return (static_cast<std::uint64_t>(x) << 32) | y;
}

// Some packs were built with an earlier scene calibration. Join the two
// indices in the pack's coordinates, but match each floor at its original XY.
struct PackProjection {
    double ratio = 1, dx = 0, dy = 0;
    cv::Point2f operator()(cv::Point2f p) const {
        return {static_cast<float>(p.x * ratio + dx), static_cast<float>(p.y * ratio + dy)};
    }
};

// Recheck one recent, directly confirmed minimap when the stored floor
// drawing lacks detail. This support can only retain an existing floor.
// A successful comparison never refreshes the reference.
struct FloorReference {
    using Clock = std::chrono::steady_clock;
    ImageFeatureData image;
    cv::Point2d position;
    Clock::time_point time;
    static bool Usable(const ImageFeatureData& f) {
        const auto& d = f.imgDescriptors;
        return d.rows >= 14 && d.rows <= 256 && d.type() == CV_32F &&
            d.cols == 128 && f.imgKeypoints.size() == static_cast<size_t>(d.rows);
    }
    bool Follows(const ImageFeatureData& query, cv::Point2d at, float scale, Clock::time_point now) const {
        if (now <= time || now-time > std::chrono::seconds(4) || !Usable(query) || !Usable(image)) return false;
        const auto delta = at-position;
        const double distance = delta.dot(delta);
        // Beyond half the radius of the normalized 184px minimap the old
        // image is too far away to vouch for the player's current area.
        const double limit = 46. * scale;
        if (distance < 4.*4. || distance > limit*limit) return false;
        std::vector<std::vector<cv::DMatch>> pairs;
        cv::BFMatcher(cv::NORM_L2).knnMatch(query.imgDescriptors,image.imgDescriptors,pairs,2);
        std::vector<bool> used(image.imgKeypoints.size());
        int tested = 0, agreed = 0;
        cv::Point2f first;
        bool spread = false;
        for (const auto& pair : pairs) {
            if (pair.size() < 2 || pair[0].distance >= .5f || pair[0].distance >= .75f*pair[1].distance) continue;
            const auto& m = pair[0];
            if (used[m.trainIdx]) continue;
            used[m.trainIdx] = true;
            ++tested;
            const auto pt = query.imgKeypoints[m.queryIdx].pt;
            const cv::Point2d shift = (pt-image.imgKeypoints[m.trainIdx].pt)*scale;
            const auto residual = shift+delta;
            if (residual.dot(residual)>3.*3. || shift.dot(shift)<2.*2.) continue;
            if (agreed == 0) first = pt;
            ++agreed;
            const auto offset = pt-first;
            spread |= offset.dot(offset) >= 24.f*24.f;
        }
        return agreed >= 14 && agreed*4 >= tested*3 && spread;
    }
};

// Only the strict winner can gain support. Check the other floors using
// both tests independently. A weaker pattern may prime the next vote.
inline bool AlignedWinner(const Classification& c) {
    if (c.votes.empty() || c.votes.front().aligned == 0) return false;
    return std::none_of(c.votes.begin()+1,c.votes.end(),[&](const auto& other) {
        return other.aligned * 2 > c.votes.front().aligned;
    });
}

inline bool AlignedLead(const Classification& c, bool held, bool hint = false) {
    if (c.votes.empty() || c.surfaceMatches > 1 || c.winnerMatches < 3 ||
        c.winnerMatches < 2*c.runnerUpMatches) return false;
    const auto& best = c.votes.front();
    if (hint) {
        if (best.aligned < 8 || best.alignedOwn < 2) return false;
    } else if (best.aligned < (held ? 5 : 6) || best.alignedOwn < 3 ||
               best.alignedOwn * 5 < best.aligned || best.ownMatches < 1) return false;
    return AlignedWinner(c);
}

// The outer ring may be rich in shared scenery while the only distinctive
// room is underneath the fixed player mask. A retry produces just one vote.
inline bool NeedsCenterVote(const Classification& outer, int layerId) {
    return layerId > 0 && outer.local && outer.winnerMatches < 3 && outer.surfaceMatches <= 1;
}

inline cv::Mat CenterMask(const cv::Mat& normalized) {
    if (normalized.size() != cv::Size(184,184) ||
        (normalized.type() != CV_8UC3 && normalized.type() != CV_8UC4)) return {};
    auto mask = MinimapTerrainEvidence::TerrainMask(normalized);
    cv::Mat center = cv::Mat::zeros(mask.size(), CV_8U);
    cv::circle(center, {92,92}, MinimapTerrainEvidence::PlayerMaskRadius, cv::Scalar(255), cv::FILLED);
    cv::bitwise_and(mask, center, mask);
    return mask;
}

inline bool UseCenterVote(const Classification& outer, const Classification& retry, int layerId,
                          const std::string& held = {}) {
    const bool same = !held.empty() && held == retry.floorId;
    if (!NeedsCenterVote(outer,layerId) || !retry.local || retry.layerId != layerId ||
        !retry.ownDominant || !AlignedLead(retry,same)) return false;
    // A partial room straddling the mask edge may support an existing floor.
    // Changing floors still requires an independently decisive strict vote.
    if ((!retry.identified || retry.winnerOwnMatches < 3) &&
        !(same && retry.winnerOwnMatches >= 2 && retry.votes.front().alignedOwn >= 4)) return false;
    // Preserve two independent exclusive landmarks pointing elsewhere.
    return std::none_of(outer.votes.begin(),outer.votes.end(),[&](const auto& v) {
        return v.floorId != retry.floorId && v.ownMatches >= 2;
    });
}

struct Neighborhood {
    cv::Point2f center;
    float scale;
    float radius;
    std::unordered_set<std::uint64_t> composites;
    std::vector<FloorVote> votes;
    int decodedRows = 0;
    const std::vector<bool>* linkedRows = nullptr;

    Neighborhood(double x, double y, double terrainScale) :
        center(static_cast<float>(x), static_cast<float>(y)),
        scale(static_cast<float>(terrainScale)), radius(92.f * scale + 38.f) {}

    bool Nearby(cv::Point2f point) const {
        return std::abs(point.x - center.x) <= radius && std::abs(point.y - center.y) <= radius;
    }
    void AddFloor(const ImageFeatureData& query, const FloorEntry& floor, const std::vector<cv::Point2f>& positions,
                  bool eligible, size_t index, PackProjection project = {}, const ImageFeatureData* map = nullptr) {
        const bool linked = !floor.sourceRows.empty();
        if (linked && !eligible) return;
        if (linked && (!map || !linkedRows || floor.sourceRows.size() != positions.size()))
            throw std::runtime_error("missing or unaligned layered feature source");
        Candidate target{linked ? *map : floor.features};
        for (size_t i = 0; i < positions.size(); ++i) {
            if (!linked) {
                const auto mapped = project(positions[i]);
                if (Nearby(mapped)) composites.insert(PointKey(mapped));
            }
            if (eligible && Nearby(positions[i])) {
                target.Add(linked ? static_cast<int>(floor.sourceRows[i]) : static_cast<int>(i), positions[i]);
                if (i < floor.ownArt.size()) target.own.push_back(floor.ownArt[i]);
            }
        }
        if (!eligible) return;
        FloorVote vote;
        vote.layerId = floor.layerId;
        vote.floorId = floor.floorId;
        vote.sourceIndex = index;
        if (floor.ownArt.size() == positions.size()) {
            const auto support = Match(query, target, center, scale, &target.own);
            vote.matches = support.total;
            vote.ownMatches = support.own;
            vote.aligned = support.aligned;
            vote.alignedOwn = support.alignedOwn;
            decodedRows += static_cast<int>(target.rows.size());
        }
        votes.push_back(std::move(vote));
    }

    Classification Finish(const ImageFeatureData& query, const RuntimeFeatureResources& resources, int scene) {
        Candidate surface{resources.map};
        std::unordered_set<std::uint64_t> visited;
        for (size_t index = 0; index < resources.visualIndex.tiles.size(); ++index) {
            const auto& tile = resources.visualIndex.tiles[index];
            if ((index < resources.baseVisualTileCount ? 1 : tile.sceneId) != scene ||
                tile.maxX < center.x - radius || tile.minX > center.x + radius ||
                tile.maxY < center.y - radius || tile.minY > center.y + radius) continue;
            resources.VisitTileRows(index, [&](std::uint32_t row) {
                if (!resources.FeatureRowEnabled(row) ||
                    (linkedRows && row < linkedRows->size() && (*linkedRows)[row])) return;
                const auto pt = resources.map.imgKeypoints.at(row).pt;
                if (!Nearby(pt)) return;
                const auto key = PointKey(pt);
                if (!composites.contains(key) && visited.insert(key).second) surface.Add(static_cast<int>(row), pt);
            });
        }
        auto result = RankVotes(std::move(votes), 4, 2.0, .20);
        result.local = true;
        result.localRows = decodedRows;
        result.surfaceRows = static_cast<int>(surface.rows.size());
        result.surfaceMatches = Match(query,surface,center,scale).total;
        return result;
    }
};

} // namespace LayeredFloors::Local
