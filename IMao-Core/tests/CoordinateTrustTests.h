#pragma once
// 区域 T 与正确坐标记录的判据。用日志里出现过的真实数字做用例：
//   02:43:54 世界坐标 -446,1288（正确）  02:44:10 读成 446,1288（丢负号，偏 892 单位）
#include "Coordinate/IdentifyWorldCoordinates/CoordinateTrust.h"
#include "Coordinate/IdentifyWorldCoordinates/CoordinateHandoff.h"
#include "Coordinate/IdentifyWorldCoordinates/OcrCoordinateGate.h"
#include "App/MinimapResumePolicy.h"

#include <string>

inline void TestCoordinateTrust(void (*check)(bool, const std::string&)) {
    using namespace CoordinateTrust;
    auto toMap = [](double worldX, double worldY) {
        return Coordinate(worldX * 1.205 + 2474.0, worldY * 1.205 + 1957.0);
    };
    auto candidate = [&](double worldX, double worldY, float score, bool repaired = false) {
        Candidate item;
        item.mapCoordinate = toMap(worldX, worldY);
        item.score = score;
        item.repaired = repaired;
        return item;
    };

    Trust trust;
    check(!trust.HasScene(), "no scene is claimed before any certain state happens");

    // 20:10:45, requests 349/350 and 124/125. The old plane remains
    // reachable after loading. Both reads really do agree on (-56,-45).
    {
        using namespace std::chrono_literals;
        Trust previous;
        previous.NoteVisualMatch(2, {8206.093141, 2380.576487}, 10);
        OcrCoordinateGate::Gate gate{OcrCoordinateGate::Config{.minimumScore = .25f}};
        CoordinateHandoff handoff(750ms);
        MinimapVisualConfirmation visual;
        const auto start = CoordinateHandoff::Clock::time_point{} + 32s;
        const auto read = [&](std::uint64_t frame, std::chrono::milliseconds at, float score) {
            const auto mapped = previous.Choose(previous.Scene(),
                {Candidate{{8525.494220, 1354.371280}, score}}, 32. + at.count() / 1000.);
            if (!mapped) return false;
            const auto decision = gate.Feed({true, previous.Scene(), mapped->mapCoordinate, score}, {});
            const bool confirmed = handoff.ConfirmReadout(frame, start + at, previous.Scene(), -56, -45);
            return decision.Publishable() && confirmed;
        };
        check(!read(6180, 0ms, .839963f), "first Tethys projection is pending");
        const auto t = start + 274ms;
        const MinimapPosition first{9, -70.5455, -57.1726};
        const MinimapPosition second{9, -70.8165, -57.3042};
        check(!visual.Observe(47, 6185, first, t, true), "a strong cross-scene result cannot publish alone");
        check(read(6185, 274ms, .841555f), "without the scene check both OCR gates would publish scene 2");
        check(visual.ConflictingScene(47, previous.Scene(), false, t + 69ms) == 9 &&
            !handoff.ReadoutActive() && previous.Scene() == 2,
            "defer the unanchored read without trusting the new plane or switching source");
        check(!visual.ConflictingScene(47, 9, false, t) && !visual.ConflictingScene(47, 2, true, t) &&
            !visual.ConflictingScene(48, 2, false, t) && !visual.ConflictingScene(47, 2, false, t - 1ms),
            "same plane, usable lock, different HUD or reversed time do not block OCR");
        check(!visual.Observe(47, 6185, second, t + 70ms) &&
            visual.Observe(47, 6186, second, t + 100ms) &&
            !visual.ConflictingScene(47, 2, false, t + 100ms),
            "a duplicate cannot confirm but a second consistent independent frame can");
        visual.Reset();
        visual.Observe(47, 6190, first, t);
        check(!visual.ConflictingScene(47, 2, false, t), "marginal evidence does not delay the readout");
        visual.Observe(47, 6191, {7, 1752., 926.}, t + 100ms, true);
        visual.Observe(47, 6192, first, t + 700ms, true);
        check(visual.ConflictingScene(47, 2, false, t + 849ms) == 9 &&
            !visual.ConflictingScene(47, 2, false, t + 850ms),
            "disagreeing strong observations cannot extend the 750 ms hold");
        visual.Reset();
        visual.Observe(47, 6193, first, t + 900ms, true);
        visual.Reset();
        check(!visual.ConflictingScene(47, 2, false, t + 901ms), "failed revalidation releases the readout immediately");
    }

    // 2026-12-13, Tethys -> Jinzhou. Two agreeing reads can still name
    // the wrong coordinate plane if the old display lock survives the map.
    {
        Trust switched;
        switched.NoteVisualMatch(2, {8456.12, 2268.04}, 10);
        check(switched.CanUseReadoutLock(true, 2, 17, 17), "a current same-scene lock remains usable");
        check(!switched.CanUseReadoutLock(true, 2, 17, 20), "a previous UI generation cannot authorize OCR");
        switched.NoteBigMapSolve(1, {5711.148, 5631.870}, 70);
        check(!switched.CanUseReadoutLock(true, 2, 20, 20), "an old region cannot override the big-map arrow");
        switched.NoteReadoutAccepted(2, {11833.51, 5080.72}, 71);
        check(switched.Newest() && switched.Newest()->sceneId == 1 && switched.Record().size() == 2,
            "a stale readout cannot pollute the new region history");
        const auto recovered = switched.Choose(1, {Candidate{{5712.08, 5626.62}, .9999f}}, 72);
        check(recovered && recovered->mapCoordinate.x == 5712.08, "the current Jinzhou reading is reachable");
        const auto repaired = switched.Choose(1, {Candidate{{11833.51, 5080.72}, .999f, false, 0},
            Candidate{{5712.08, 5626.62}, .96f, true, 1}}, 72);
        check(repaired && repaired->sourceIndex == 1 && repaired->repaired && repaired->score == .96f,
            "a reachable repaired reading keeps its own evidence for confirmation");

        // First two independent reads after closing the map at 20:52:51.
        using namespace std::chrono_literals;
        OcrCoordinateGate::Gate gate;
        CoordinateHandoff handoff(750ms);
        const auto read = [&](std::uint64_t frame, std::chrono::milliseconds at, int y, float score) {
            const auto mapped = switched.Choose(switched.Scene(), {candidate(2688, y, score)}, at.count() / 1000.);
            if (!mapped) return false;
            const auto decision = gate.Feed({true, switched.Scene(), mapped->mapCoordinate, mapped->score}, {});
            const bool confirmed = handoff.ConfirmReadout(frame, CoordinateHandoff::Clock::time_point{} + at,
                switched.Scene(), 2688, y);
            check(!handoff.UsedReadoutPrior() &&
                std::hypot(mapped->mapCoordinate.x - 5712.08, mapped->mapCoordinate.y - 5626.62) < 3.,
                "fresh OCR agrees with the Jinzhou visual fix without using the old lock");
            return decision.Publishable() && confirmed;
        };
        check(!read(3114, 71731ms, 3047, .999944f), "the arrow cannot replace a second fresh OCR observation");
        check(read(3119, 72004ms, 3046, .999900f), "two current reads agree with the Jinzhou visual position");
    }

    {
        using namespace std::chrono_literals;
        using Source = CoordinateHandoff::VisualSource;
        const auto t = CoordinateHandoff::Clock::time_point{} + 10s;
        CoordinateHandoff handoff(750ms);
        handoff.ObserveReadout(t);
        check(!handoff.GlobalSearchDue(t+450ms,t), "idle OCR keeps the normal global search throttle");
        // Fresh visual probes arrive every third 150 ms capture. A global
        // search returned on one probe is rechecked on the following one.
        // Capture times relative to frame 3120. Assume that a new search
        // can be revalidated on the next probe, including previously skipped ones.
        const int offsets[] = {509, 964, 1418, 1872, 2327};
        auto last = t;
        bool ready = true, committed = false;
        int i = 0;
        for (const int offset : offsets) {
            ++i;
            const auto capture = t + std::chrono::milliseconds(offset);
            if (ready) committed = handoff.ObserveVisual(3121+i*3, capture, 5710+i, 5629, 1, Source::Global);
            check(!committed || i >= 3, "an isolated or short global streak cannot take over");
            if (committed) break;
            handoff.ObserveFailure(Source::Local, capture);
            ready = handoff.GlobalSearchDue(capture, last);
            if (ready) last = capture;
        }
        check(committed && !handoff.ReadoutActive(), "balanced probes can confirm Jinzhou before the recovery gap expires");
        check(!handoff.GlobalSearchDue(last+454ms,last), "successful recovery restores the normal throttle");
        handoff.Reset();
        handoff.ObserveReadout(t);
        handoff.ObserveVisual(1,t+10ms,5711,5629,1,Source::Global);
        check(!handoff.GlobalSearchDue(t+200ms,t) && handoff.GlobalSearchDue(t+450ms,t),
            "confirmation uses the next paced probe without an immediate second request");
        handoff.ObserveFailure(Source::Global,t+460ms);
        check(!handoff.GlobalSearchDue(t+470ms,t), "a failed global search cancels the confirmation priority");
    }

    // 小地图特征匹配成功 → 更新 T 并记入记录
    trust.NoteVisualMatch(8, toMap(0.0, 0.0), 100.0);
    check(trust.HasScene() && trust.Scene() == 8, "a successful minimap match names the region");
    check(trust.Record().size() == 1, "a successful match is recorded as a correct coordinate");

    // 大地图刚打开的那次解算也算确定状态
    trust.NoteBigMapSolve(9, toMap(500.0, 500.0), 101.0);
    check(trust.Scene() == 9, "the first big-map solve after opening names the region");

    // 找不到玩家箭头时只命名区域、**不写坐标记录**：视口中心是玩家拖到的地方，不是玩家位置
    // （2026-09-21 11:03 实测两者相差约 700 imgMap 单位，写进去就污染了记录）
    Trust regionOnly;
    regionOnly.NoteBigMapRegion(2);
    check(regionOnly.HasScene() && regionOnly.Scene() == 2,
        "a big-map solve without a player arrow still names the region");
    check(regionOnly.Record().empty(),
        "a panned viewport centre is never recorded as a correct coordinate");
    check(!regionOnly.Choose(2, { candidate(0.0, 0.0, 0.99f) }, 10.0).has_value(),
        "with the region named but no record nothing is published from the readout");

    // 小地图失败后：OCR 候选必须落在记录的可达范围内
    Trust moving;
    moving.NoteVisualMatch(8, toMap(0.0, 0.0), 200.0);
    const Coordinate from = toMap(0.0, 0.0);
    // 10 秒后走到 (500,0)：允许 4000 单位，可达 ✔
    auto reachable = moving.Choose(8, { candidate(500.0, 0.0, 0.95f) }, 210.0);
    check(reachable.has_value(), "a coordinate reachable from the record is accepted");
    // 10 秒后读成丢负号的 (-892,0)：也可达（这是残留风险，记录法按可达性判）
    auto flipped = moving.Choose(8, { candidate(-892.0, 0.0, 0.95f) }, 210.0);
    check(flipped.has_value(), "reachability alone does not catch a far sign loss (documented)");

    // 场景不是 T → 丢弃（OCR 不能改 T）
    auto otherScene = moving.Choose(9, { candidate(500.0, 0.0, 0.99f) }, 210.0);
    check(!otherScene.has_value(), "a candidate for another scene is discarded, never applied");

    // 不可达（一秒跳 5000 单位）→ 丢弃
    auto tooFar = moving.Choose(8, { candidate(5000.0, 0.0, 0.99f) }, 200.5);
    check(!tooFar.has_value(), "a coordinate that cannot be reached in the elapsed time is dropped");

    // 候选里挑选：原始读数优先于修复候选，其次比分数
    auto picked = moving.Choose(8,
        { candidate(500.0, 0.0, 0.90f, true), candidate(600.0, 0.0, 0.80f, false) }, 210.0);
    check(picked.has_value() && !picked->repaired, "an unrepaired reading wins over a repair");
    auto byScore = moving.Choose(8,
        { candidate(500.0, 0.0, 0.80f, false), candidate(600.0, 0.0, 0.95f, false) }, 210.0);
    check(byScore.has_value() && byScore->score > 0.9f, "among equals the higher score wins");

    // 记录为空（冷启动）→ 不采用任何 OCR 坐标
    Trust cold;
    check(!cold.Choose(8, { candidate(0.0, 0.0, 0.99f) }, 1.0).has_value() &&
        !cold.HasScene(),
        "with no record and no certain region an OCR coordinate is never published");

    // 记录有上限
    Trust ring;
    for (int index = 0; index < 200; ++index) ring.NoteVisualMatch(8, toMap(index * 1.0, 0.0), index * 1.0);
    check(ring.Record().size() == kRecordLimit, "the record keeps a bounded history");
    ring.Reset();
    check(!ring.HasScene() && ring.Record().empty(), "reset clears the region and the record");

    // 轨迹拟合（用户 2026-09-21 的设计，v2）：2026-09-21 12:41 的真实数据。玩家在泰缇斯沿 x 缓慢西移
    // （map x 从 8090 走到 8075），读数把负号丢了读成 +423（map x≈9103 = 关于原点的镜像）。
    {
        Trust track;
        double x = 8090.0, t = 1000.0;
        for (int index = 0; index < 6; ++index) {          // 6 条"小地图匹配成功"的坐标，2 秒间隔
            track.NoteVisualMatch(2, { x, 2960.0 }, t);
            x -= 3.0; t += 2.0;
        }
        const double nowSeconds = t;
        Candidate good; good.mapCoordinate = { 8075.0, 2960.0 }; good.score = 0.95f;
        // 丢负号：世界 x 从 -423 变 +423，map 空间就是关于原点的镜像
        Candidate flipped; flipped.mapCoordinate = { 2.0 * 8593.0 - 8075.0, 2960.0 }; flipped.score = 0.98f;
        const auto accepted = track.Choose(2, { flipped, good }, nowSeconds);
        check(accepted.has_value() && std::abs(accepted->mapCoordinate.x - 8075.0) < 1.0,
            "a read that fits the recorded trajectory is taken and its mirror image is dropped");
        const auto onlyFlipped = track.Choose(2, { flipped }, nowSeconds);
        check(!onlyFlipped.has_value(),
            "a mirrored read (lost minus sign, score 0.98) is dropped although the jump budget would allow it");
        // 瓦片错位（+1030）落在同一个镜像点上 —— 一个判据覆盖两种错法
        Candidate tiled; tiled.mapCoordinate = { 8075.0 + 1030.0, 2960.0 }; tiled.score = 0.95f;
        check(!track.Choose(2, { tiled }, nowSeconds).has_value(),
            "a one-tile offset lands on the same mirror and is dropped too");
        // 符合趋势的读数写回数组，数组继续延伸
        track.NoteReadoutAccepted(2, accepted->mapCoordinate, nowSeconds);
        check(track.Record().size() == 7 && track.Record().back().mapCoordinate.x == 8075.0,
            "an accepted read joins the record so the trajectory keeps growing in a featureless area");

        // 站着不动十秒（末尾一堆重复点）之后突然以 80 单位/秒起飞：**不得**把真实移动锁死
        Trust parked;
        double px = 8075.0, pt = 2000.0;
        for (int index = 0; index < 12; ++index) {         // 12 条几乎相同的点，1 秒一条
            parked.NoteVisualMatch(2, { px + (index % 2), 2960.0 }, pt);
            pt += 1.0;
        }
        const double startFlight = pt;
        for (int index = 1; index <= 6; ++index) {
            Candidate flying;
            flying.mapCoordinate = { px + index * 80.0, 2960.0 };   // 80 单位/秒，远离镜像
            flying.score = 0.95f;
            const auto taken = parked.Choose(2, { flying }, startFlight + index);
            check(taken.has_value(), "a real take-off after standing still is never locked out by the trend");
        }
        // 没有可用轨迹（条目不足）时一律放行
        Trust sparse;
        sparse.NoteVisualMatch(2, { 8000.0, 2960.0 }, 5.0);
        sparse.NoteVisualMatch(2, { 8001.0, 2960.0 }, 6.0);
        check(sparse.Choose(2, { good }, 6.5).has_value(),
            "without a usable trajectory the read is judged by the budget, never refused for lack of a fit");
    }
}
