#pragma once
#include "App/VisualRecoveryHints.h"
#include "App/RegionRecovery.h"
#include "Coordinate/VisualLocalization/GlobalVisualLocalizer.h"
#include "Coordinate/VisualLocalization/CoarseSearchCoverage.h"
#include <array>

inline void TestVisualRecoveryHints(void (*check)(bool, const std::string&)) {
    using namespace std::chrono_literals;
    const auto start = VisualRecoveryHints::Clock::now();
    // On the live transition the big map named Darkplain without a player arrow.
    // Neither the OCR text nor a single valid fit may establish this first fix.
    RegionRecovery region;
    const VisualMapHint location{7, {1750.63, 912.53}};
    VisualLocalizationCandidate fit;
    fit.sceneId = 7; fit.mapCenter = location.mapCoordinate;
    fit.affineEstimated = fit.scaleWithinExpectedRange = true;
    fit.quality = VisualLocalizationQuality::Marginal;
    fit.inlierCount = 8; fit.inlierRatio = .7; fit.coveredQuadrants = 3;
    fit.medianReprojectionError = 1.1;
    check(!region.Offer({1, 1, start, location}, start), "text does not name a new plane");
    region.Name(7, start);
    check(region.Offer({1, 1, start, location}, start) && region.Take(1, 2, start, start) &&
        !region.Verify(fit, start) && !region.Verify(fit, start), "one visual capture cannot publish twice");
    check(!region.Offer({1, 1, start, location}, start+200ms) &&
        !region.Take(1, 3, start+200ms, start+200ms), "do not reuse a readout on another image");
    const auto follow = [&](RegionRecovery& r, int epoch, int frame, auto at, auto c, auto prior) {
        return r.Offer({static_cast<uint64_t>(epoch), static_cast<uint64_t>(frame), at, prior}, at) &&
            r.Take(epoch, frame, at, at) && r.Verify(c, at);
    };
    auto second = region;
    check(follow(second, 1, 3, start+200ms, fit, location), "paired fresh OCR and independent terrain can acquire");
    for (int i = 0; i < 7; ++i) {
        auto weak = fit;
        if (i == 0) weak.inlierCount = 7;
        if (i == 1) weak.coveredQuadrants = 2;
        if (i == 2) weak.affineEstimated = false;
        if (i == 3) weak.medianReprojectionError = 1.6;
        if (i == 4) weak.mapCenter.x += 9;
        if (i == 5) weak.sceneId = 1;
        if (i == 6) weak.inlierRatio = .49;
        auto test = region;
        check(!follow(test, 1, 3, start+200ms, weak, location) &&
            test.Offer({1, 4, start+400ms, location}, start+400ms) &&
            !test.Take(1, 4, start+400ms, start+400ms) &&
            !follow(test, 1, 5, start+550ms, fit, location),
            "insufficient support breaks the streak and backs off for global search");
    }
    auto moved = location; moved.mapCoordinate.y += 9;
    for (int i = 0; i < 6; ++i) {
        auto test = region;
        if (i == 0) test.BreakSequence();
        if (i == 1) test.Name(1, start);
        check(!follow(test, i == 2 ? 2 : 1, 3, start + (i == 3 ? 800ms : i == 4 ? 61s : 200ms),
            fit, i == 5 ? moved : location), "discontinuous evidence cannot establish a position");
    }

    VisualRecoveryHints policy;
    policy.SetEpoch(1, 4);
    policy.Submitted(1, "1/cave/A", true);
    policy.Complete(1, false, true, false, start);
    check(!policy.AllowScope("1/cave/A", start + 10s), "complete scope failure stays revoked in this generation");
    check(!policy.AllowScope("1/cave/B", start + 1s), "fallback gets continuous global opportunity");
    check(policy.AllowScope("1/cave/B", start + 3s), "different scope remains available after global opportunity");
    policy.SetEpoch(1, 5);
    check(policy.AllowScope("1/cave/A", start), "new generation can retry failed scope");
    policy.Submitted(2, "1/cave/A", true);
    policy.Complete(1, false, true, false, start);
    check(policy.AllowScope("1/cave/A", start), "late old request cannot reject active scope");
    policy.Complete(2, true, true, false, start);
    check(!policy.AllowScope("1/cave/A", start + 1s) && policy.AllowScope("1/cave/A", start + 2s),
        "timeout gives global work time without permanently rejecting cave");
    policy.Submitted(4, "1/cave/A", true);
    policy.Complete(4, true, true, false, start + 2s);
    check(!policy.AllowScope("1/cave/A", start + 5s) && policy.AllowScope("1/cave/A", start + 6s),
        "repeated timeout expands global search opportunity instead of resetting every two seconds");
    policy.Submitted(3, {}, false);
    policy.Complete(3, false, false, true, start + 2s);
    check(policy.PreserveGlobal(start + 3s) && !policy.PreserveGlobal(start + 4s),
        "global candidate protects the existing two-second confirmation window");

    const std::vector<VisualMapHint> anchor{{1, {200, 450}}, {7, {1753, 926}}};
    check(VisualRecoveryHints::SameSearchArea(anchor, anchor) &&
        VisualRecoveryHints::SameSearchArea(anchor, {{1, {202, 454}}, {7, {1753, 930}}}),
        "repeated and jittering OCR reads share one search revision");
    check(!VisualRecoveryHints::SameSearchArea(anchor, {{1, {200, 450}}, {7, {1753, 936}}}) &&
        !VisualRecoveryHints::SameSearchArea(anchor, {{1, {200, 450}}, {5, {1753, 926}}}) &&
        !VisualRecoveryHints::SameSearchArea(anchor, {}),
        "motion from the original anchor, scene change and empty OCR invalidate the revision");
    policy.SetEpoch(1, 6);
    policy.Submitted(10, {}, true);
    policy.Complete(10, true, true, false, start);
    check(policy.PreserveGlobal(start + 1200ms) && !policy.PreserveGlobal(start + 2s),
        "a timed-out OCR search gives new global pages a finite uninterrupted window");
    policy.Submitted(11, {}, false);
    policy.Complete(11, true, true, false, start + 400ms);
    check(policy.PreserveGlobal(start + 1200ms) && !policy.PreserveGlobal(start + 1600ms),
        "incomplete global pages neither shorten nor renew the OCR cooldown");
    policy.Submitted(12, {}, true);
    policy.Complete(12, false, true, false, start + 2s);
    check(policy.PreserveGlobal(start + 3s), "a rejected OCR geometry cannot immediately starve global search");
    policy.SetEpoch(1, 7);
    check(!policy.PreserveGlobal(start + 3s), "a HUD change resets OCR cooldown");

    // Darkplain 20:04:14. Request 2 had a unique 10-inlier window hit
    // on frame 63. Frame 68 failed the nearby and dense rechecks.
    VisualRecoveryHints retry;
    retry.SetEpoch(1, 8);
    retry.Submitted(2, {}, true);
    retry.Complete(2, false, true, false, start, 8);
    check(retry.AllowReadoutRetry(8, start + 150ms) && retry.PreserveGlobal(start + 150ms),
        "one more capture can check the same readout area before the global fallback");
    check(!retry.AllowReadoutRetry(9, start + 150ms) && !retry.AllowReadoutRetry(0, start + 150ms) &&
        !retry.AllowReadoutRetry(8, start + 1500ms) && !retry.AllowScope("7/cave/A", start + 150ms),
        "changed or absent hints and floor scopes cannot use the one-shot retry");
    auto success = retry;
    success.Submitted(3, {}, true, success.AllowReadoutRetry(8, start + 150ms));
    success.Complete(3, false, false, true, start + 200ms);
    check(!success.PreserveGlobal(start + 250ms) && !success.AllowReadoutRetry(8, start + 250ms),
        "successful retry permits normal independent-frame confirmation");
    success.Submitted(4, {}, true);
    success.Complete(4, false, true, false, start + 350ms, 8);
    check(success.PreserveGlobal(start + 400ms) && !success.AllowReadoutRetry(8, start + 400ms),
        "alternating support and rejection cannot launch an endless bounded retry loop");
    success.Submitted(5, {}, false);
    success.Complete(5, false, true, false, start + 650ms);
    success.Submitted(6, {}, true);
    success.Complete(6, false, true, false, start + 2s, 9);
    check(success.AllowReadoutRetry(9, start + 2s), "a global pass restores eligibility for a later failure");
    retry.Submitted(3, {}, true, retry.AllowReadoutRetry(8, start + 150ms));
    retry.Complete(2, false, true, false, start + 160ms, 8);
    retry.Complete(3, false, true, false, start + 200ms, 8);
    check(!retry.AllowReadoutRetry(8, start + 350ms) && retry.PreserveGlobal(start + 1699ms) &&
        !retry.PreserveGlobal(start + 1700ms), "failed retry guarantees the full uninterrupted global window");
    retry.Submitted(4, {}, true);
    retry.Complete(4, true, true, false, start + 2s, 8);
    check(!retry.AllowReadoutRetry(8, start + 2s), "incomplete work cannot authorize a retry");
    retry.Submitted(5, "7/cave/A", true);
    retry.Complete(5, false, true, false, start + 4s, 8);
    check(!retry.AllowReadoutRetry(8, start + 4s), "scoped floor searches cannot authorize OCR retries");
    retry.Submitted(6, {}, true);
    retry.Complete(6, false, true, false, start + 7s, 8);
    retry.SetEpoch(2, 8);
    check(!retry.AllowReadoutRetry(8, start + 7s), "restarting exploration clears unused retries");

    // Reproduce the observed empty-hint requests 2,4,7: each interrupted
    // request must retain the coverage the actual worker keeps by version.
    CoarseSearchCoverage coverage;
    const std::array<std::uint32_t, 4> ranks{0, 1, 2, 3};
    std::uint64_t previousVersion = 0;
    for (const auto version : {2u, 4u, 7u}) {
        VisualLocalizationRequest request;
        request.hintVersion = version;
        request.NormalizeHints();
        if (previousVersion != request.hintVersion) coverage.Reset();
        const auto page = coverage.BeginPage(4, ranks, 1);
        check(page.ranks.front() == (version == 2 ? 0 : version == 4 ? 1 : 2),
            "empty hint request sequence preserves search progress");
        coverage.RecordVerified(ranks[page.ranks.front()], false);
        coverage.InterruptPage();
        previousVersion = request.hintVersion;
    }
    VisualLocalizationRequest bounded;
    bounded.hintVersion = 8;
    bounded.ocrHints.push_back({1, {100, 200}});
    bounded.requireOcrHint = true;
    bounded.NormalizeHints();
    check(bounded.requireOcrHint && bounded.hintVersion == 8, "real bounded hint keeps its revision");
    bounded.ocrHints.clear();
    bounded.NormalizeHints();
    check(!bounded.requireOcrHint && bounded.hintVersion == 0, "cleared hint changes back to global identity");

    CoarseSearchCoverage interrupted;
    interrupted.PrepareRequest(true, false, start);
    interrupted.BeginPage(4, ranks, 2);
    interrupted.RecordVerified(0, false);
    interrupted.RecordVerified(1, true);
    interrupted.InterruptPage();
    interrupted.PrepareRequest(false, true, start + 400ms);
    interrupted.PrepareRequest(false, true, start + 800ms);
    interrupted.PrepareRequest(false, false, start + 1300ms);
    check(interrupted.NextRank(ranks) == 1,
        "a brief failed OCR retry retains global progress but retries discarded candidates");
    interrupted.PrepareRequest(false, true, start + 1600ms);
    interrupted.PrepareRequest(false, false, start + 4s);
    check(interrupted.NextRank(ranks) == 0, "a long detour discards stale global coverage");
    interrupted.BeginPage(4, ranks, 1);
    interrupted.RecordVerified(0, false);
    interrupted.CompletePage();
    interrupted.PrepareRequest(false, true, start + 4200ms);
    interrupted.PrepareRequest(true, false, start + 4300ms);
    check(interrupted.NextRank(ranks) == 0, "cancellation or a HUD change clears paused global coverage");
}
