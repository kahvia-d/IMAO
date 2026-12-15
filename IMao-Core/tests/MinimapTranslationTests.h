#pragma once
#include "Coordinate/VisualLocalization/MinimapTranslation.h"

inline void TestMinimapTranslation(void (*check)(bool, const std::string&)) {
    using namespace MinimapTranslation;
    std::vector<TranslationVote> votes;
    // A repeated texture on another plane matches one source corner nine times.
    for (int i = 0; i < 9; ++i)
        votes.push_back({{21149. + .05 * i, 6516.}, {72.f, 29.f}, .24f});
    votes.push_back({{21149., 6516.}, {96.f, 32.f}, .31f});
    check(Support(votes, 8.).size() == 2, "two landmarks cannot produce ten translation votes");
    for (auto p : {cv::Point2f(88,47), {132,63}, {72,29}, {63,109}})
        votes.push_back({{1560., 3490.}, p, .27f});
    votes.push_back({{1560.1,3490.}, {88.5f,47.2f}, .29f});
    auto best = Support(votes, 8.);
    check(best.size() == 4 && votes[best.front()].mapCenter.x < 1600,
        "four separate landmarks beat a tight cluster of repeated descriptors");
    std::reverse(votes.begin(), votes.end());
    check(Support(votes, 8.).size() == 4, "independent support survives reversed tile order");
}
