#pragma once
#include "App/ViewportRanking.h"
#include <limits>
#include <set>
#include <random>

template<class Check>
void CheckViewportRanking(Check check) {
    using namespace ViewportRanking;
    std::mt19937 random(452);
    ViewportRowSet scratch(2077);
    for (int trial = 0; trial < 24; ++trial) {
        std::vector<double> scores(1350);
        for (auto& score : scores) score = static_cast<int>(random() % 17) - 4;
        scores[9] = std::numeric_limits<double>::quiet_NaN();
        int visits = 0, checkpoints = 0;
        const auto byScene = Group(scores, [&](unsigned i) {
            ++visits; return static_cast<int>(i % 10);
        }, [&] {++checkpoints;});
        check(visits == std::count_if(scores.begin(), scores.end(), [](auto s){return s > 0;}) &&
            byScene.size() == 9 && checkpoints > 1, "one approved scene lookup per positive tile");
        for (int scene = 1; scene < 10; ++scene) {
            std::vector<unsigned> legacy;
            for (unsigned i = 0; i < scores.size(); ++i)
                if (scores[i] > 0 && i % 10 == scene) legacy.push_back(i);
            std::stable_sort(legacy.begin(), legacy.end(), [&](auto x, auto y) {return scores[x] > scores[y];});
            check(byScene.at(scene) == legacy, "positive tiles preserve score and tile-id ties");
            auto rows = [](unsigned tile, auto add) {
                for (unsigned i = 0; i < 97; ++i) add((tile * 83 + i) % 2103);
            };
            int tilesRead = 0;
            auto prefix = CountPrefixes(legacy, scratch, 541, 720000, 256,
                [&](unsigned tile, auto add){ ++tilesRead; rows(tile, add); }, []{});
            for (const auto [budget, cap] : {std::pair{30000, 64}, {175000, 64}, {720000, 256}, {480000, 5}}) {
                std::set<unsigned> distinct;
                std::vector<unsigned> expected;
                for (auto tile : legacy) {
                    if (expected.size() >= cap) break;
                    rows(tile, [&](unsigned row) { if (row < 2077) distinct.insert(row); });
                    expected.push_back(tile);
                    if (distinct.size() * 541 >= budget) break;
                }
                check(prefix.Slice(legacy, budget, cap) == expected, "all budgets match independent distinct-row walks");
            }
            check(tilesRead == prefix.Slice(legacy, 720000, 256).size(), "only the widest prefix visits rows");
            int previewTiles = 0;
            auto preview = CountPrefixes(legacy, scratch, 541, 175000, 64,
                [&](unsigned tile, auto add){ ++previewTiles; rows(tile, add); }, []{});
            check(preview.Slice(legacy, 175000, 64) == prefix.Slice(legacy, 175000, 64) &&
                previewTiles <= tilesRead, "a narrow-only preview selects the exact same rows as the full plan");
        }
    }
    struct Stop {};
    bool cancelled = false;
    int probes = 0;
    try {
        CountPrefixes(std::vector<unsigned>{1,2}, scratch, 1, 10000, 2,
            [](auto, auto add) { for (unsigned i = 0; i < 5000; ++i) add(i); },
            [&] {if (++probes == 2) throw Stop{};});
    } catch (Stop&) {cancelled=true;}
    check(cancelled, "large overlapping tiles have bounded cancellation checkpoints");
}
