#pragma once
#include "Coordinate/VisualLocalization/MinimapTerrainRefinement.h"
#include "App/RegionRecovery.h"

inline void TestMinimapTerrainRefinement(void (*check)(bool, const std::string&)) {
    using namespace MinimapTerrainRefinement;
    const cv::Point2d center(92, 92), position(813, 470);
    const cv::Size size(184, 184);
    const std::array<cv::Point2f, 8> points{{
        {32, 72}, {46, 115}, {85, 25}, {114, 38},
        {151, 60}, {148, 122}, {84, 145}, {65, 146}
    }};
    ImageFeatureData map, query;
    query.imgDescriptors = cv::Mat::eye(8, 128, CV_32F);
    map.imgDescriptors = query.imgDescriptors.clone();
    std::vector<Pair> forward;
    std::vector<int> reverse;
    for (int i = 0; i < 8; ++i) {
        query.imgKeypoints.emplace_back(points[i], 18.f);
        map.imgKeypoints.emplace_back(points[i] + cv::Point2f(position - center), 18.f);
        forward.push_back({cv::DMatch(i, i, .15f), cv::DMatch(i, (i + 1) % 8, .55f)});
        reverse.push_back(i);
    }
    auto seed = Seed(map, query, forward, reverse, center, 1.);
    check(seed && cv::norm(*seed - position) < .01, "separated reciprocal votes propose a terrain measurement");
    auto good = Verify(map, query, size, 7, 1., position);
    check(good && good->affineEstimated && good->inlierCount == 8 && good->coveredQuadrants == 4 &&
        good->quality == VisualLocalizationQuality::Marginal && std::abs(good->mapCenter.x - position.x) < .01,
        "independent geometry across terrain sectors returns a candidate for revalidation");
    check(!Verify(map, query, size, 7, 1., position + cv::Point2d(7, 0)),
        "a pose inconsistent with its seed cannot replace the existing match");
    auto incomplete = query;
    incomplete.imgKeypoints.pop_back();
    check(!Verify(map, incomplete, size, 7, 1., position) &&
        !Seed(map, incomplete, forward, reverse, center, 1.), "incomplete feature rows cannot seed or verify");
    auto encoded = map;
    map.imgDescriptors.convertTo(encoded.imgDescriptors, CV_8U, 100.);
    encoded.descriptorEncoding = {{8, 0.01f, 0}};
    const auto encodedGood = Verify(encoded, query, size, 7, 1., position);
    check(encodedGood && encodedGood->inlierCount == 8 && std::abs(encodedGood->mapCenter.x - position.x) < .01,
        "encoded cached rows retain the same terrain support");
    auto broken = query;
    broken.imgDescriptors = query.imgDescriptors.clone();
    broken.imgDescriptors.row(0).setTo(1);
    check(!Verify(map, broken, size, 7, 1., position),
        "seven valid landmarks and an unrelated descriptor do not qualify");
    auto repeated = map;
    repeated.imgKeypoints[1].pt = repeated.imgKeypoints[0].pt;
    auto duplicate = query;
    duplicate.imgKeypoints[1].pt = duplicate.imgKeypoints[0].pt;
    check(!Verify(repeated, duplicate, size, 7, 1., position), "one landmark seen in two octaves counts once");
    auto clustered = query;
    for (int i = 0; i < 8; ++i) {
        clustered.imgKeypoints[i].pt = {120.f + 10.f * (i % 3), 124.f + 10.f * (i / 3)};
        repeated.imgKeypoints[i].pt = clustered.imgKeypoints[i].pt + cv::Point2f(position - center);
    }
    check(!Verify(repeated, clustered, size, 7, 1., position), "one HUD corner cannot pass even a perfect fit");
    // A coastline can cover just the left half of the minimap. Its spread
    // and its fit to north-up geometry distinguish it from a single icon.
    auto coastalMap = map, coast = query;
    const std::array<cv::Point2f, 8> coastline{{
        {54, 26}, {70, 43}, {42, 59}, {22, 80},
        {47, 105}, {32, 125}, {61, 141}, {78, 164}
    }};
    for (int i = 0; i < 8; ++i) {
        coast.imgKeypoints[i].pt = coastline[i];
        coastalMap.imgKeypoints[i].pt = coastline[i] + cv::Point2f(position - center);
    }
    const auto coastal = Verify(coastalMap, coast, size, 7, 1., position);
    check(coastal && coastal->coveredQuadrants == 2 && coastal->inlierCount == 8 &&
        RegionRecovery::Supported(*coastal, {7,{813,470}}),
        "eight independent terrain points along a curved coast support a region check");
    for (int i = 0; i < 8; ++i) {
        coast.imgKeypoints[i].pt = {42.f, 25.f + 18.f * i};
        coastalMap.imgKeypoints[i].pt = coast.imgKeypoints[i].pt + cv::Point2f(position - center);
    }
    check(!Verify(coastalMap, coast, size, 7, 1., position),
        "a single straight edge cannot establish shoreline relief");
    bool cancelled = false;
    try { (void)Verify(map, query, size, 7, 1., position, [] { return true; }); }
    catch (const SearchInterrupted&) { cancelled = true; }
    check(cancelled, "cancellation aborts refinement without returning a partial fix");
    auto conflict = map;
    for (int i = 0; i < 4; ++i) conflict.imgKeypoints[i].pt.x += 100;
    check(!Seed(conflict, query, forward, reverse, center, 1.), "different translations in one tile are ambiguous");
    std::fill(reverse.begin(), reverse.end(), -1);
    check(!Seed(map, query, forward, reverse, center, 1.), "forward-only coincidences cannot seed refinement");
}
