#pragma once
#include "App/MinimapRecoverySchedule.h"
#include "Runtime/OverlayPacing.h"
#include <string>

inline void TestMinimapRecoverySchedule(void (*check)(bool, const std::string&)) {
    using namespace std::chrono_literals;
    using Schedule = MinimapRecoverySchedule;
    const auto t = Schedule::Clock::time_point{} + 20s;
    const int tracking = OverlayPacing::ResolveEffectivePacing({}).minMapUpdateCycleMs;
    const cv::Mat still(8, 8, CV_8U, cv::Scalar(10));
    auto changed = still.clone();
    changed.at<unsigned char>(2, 2) = 50;
    Schedule s;
    s.SetContext(1, 7, true, t);
    check(s.CycleMs(tracking, t, false) <= 100 && s.CycleMs(40, t, false) <= 40,
        "after returning to gameplay, service the next capture before the tracking tick");
    check(s.OcrPeriod(250ms, t) < 200ms && s.OcrPeriod(250ms, t+3s) == 250ms,
        "get a second read promptly without hot polling a long unreadable transition");
    check(s.CycleMs(tracking, t+3s, false) == tracking && s.CycleMs(tracking, t+3s, true) <= 100,
        "old searches cool down, but a pending visual confirmation gets a fresh image promptly");
    Schedule loading;
    loading.SetContext(1, 7, true, t);
    for (int i = 0; i < 3; ++i) loading.Readout(false, t + i * 150ms);
    check(loading.CycleMs(tracking, t+350ms, false) == tracking &&
        loading.OcrPeriod(250ms, t+350ms) == 250ms &&
        loading.CycleMs(tracking, t+350ms, true) <= 100,
        "consecutive blank reads end the initial burst early without delaying visual confirmation");
    loading.Readout(true, t+400ms);
    check(loading.CycleMs(tracking, t+410ms, false) <= 125,
        "readable frames immediately restart local work after an early backoff");
    s.Readout(true, t+3s);
    check(s.CycleMs(tracking, t+3100ms, false) <= 125 && s.OcrPeriod(250ms, t+3100ms) < 200ms,
        "a newly readable coordinate reactivates local checks after loading");
    check(s.Due(t+3100ms, t+3s, true, false, still) && !s.Due(t+3100ms, t+3s, false, false, still),
        "a strict window retry is possible while a new full page is still too expensive");
    check(!s.Due(t+3020ms, t+3s, true, true, still) && !s.Due(t+3170ms, t+3s, false, false, still),
        "neither a result wake nor a short service cycle may flood the worker");
    s.Submitted(false, still);
    s.Completed(350ms, true);
    check(!s.Due(t+3400ms, t+3s, false, false, still) && s.Due(t+3600ms, t+3s, false, false, still),
        "a costly failed page gets breathing room with a finite next opportunity");
    s.SetContext(1, 8, true, t+4s);
    check(s.Due(t+4250ms, t+4s, false, false, still), "old cost does not follow a UI change");
    for (int i = 0; i != 4; ++i) {
        const auto now = t + 6s + 250ms*i;
        s.SetContext(1, 8, true, now);
        s.Readout(false, now);
        s.Submitted(false, still);
        s.Completed(75ms, true);
    }
    const auto previous = t+6750ms;
    check(!s.Due(previous+260ms, previous, false, false, still) &&
        s.Due(previous+550ms, previous, false, false, still),
        "repeated empty text and unchanged failed minimap pages back off without starving image recovery");
    check(s.Due(previous+260ms, previous, false, false, changed) &&
        s.Due(previous+260ms, previous, false, true, still),
        "a pixel change or a pending fix removes the idle penalty");
    s.Readout(true, previous+240ms);
    check(s.Due(previous+260ms, previous, false, false, still),
        "readable text removes the idle penalty even during protected global search");
    s.SetContext(2, 8, true, t+8s);
    for (int i = 0; i != 5; ++i) {
        s.Submitted(false, still);
        s.Completed(75ms, true);
    }
    check(s.Due(t+10260ms, t+10s, false, false, still),
        "image-only operation must not confuse disabled OCR with repeated blank reads");
    s.SetContext(2, 8, false, t+11s);
    check(s.CycleMs(tracking, t+11s, true) == tracking && s.OcrPeriod(250ms, t+11s) == 250ms &&
        !s.Due(t+11100ms, t+11s, true, false, still) && s.Due(t+11160ms, t+11s, false, false, still),
        "stable tracking and local loss with a retained lock keep the original pacing");
}
