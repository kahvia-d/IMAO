#pragma once
#include <string>
#include <chrono>
#include <thread>
#include "WindowsCapture/WindowsGraphicsCapture/WgcFrameDelivery.h"
#include "WindowsCapture/WindowsGraphicsCapture/WgcReadoutWait.h"

inline void TestWgcReadoutWait(void (*check)(bool, const std::string&)) {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic_bool closed = false;
    std::uint64_t sequence = 31;
    auto wait = [&](std::uint64_t previous, Clock::time_point deadline) {
        return WaitForWgcAdvance(mutex, changed, closed, sequence, previous, deadline);
    };
    check(wait(30, Clock::now()), "a frame arriving before the wait is immediately available");
    check(!wait(31, Clock::now()), "a timeout cannot republish a duplicate frame");
    std::jthread producer([&] {
        std::this_thread::sleep_for(5ms);
        { std::lock_guard lock(mutex); ++sequence; }
        changed.notify_all();
    });
    const auto deadline = Clock::now() + 1s;
    check(wait(31, deadline) && Clock::now() < deadline, "new WGC pixels wake the reader before the timer");
    closed = true;
    check(!wait(31, Clock::now()), "a closed session never offers an outstanding frame");
}

inline void TestWgcCompactRoi(void (*check)(bool, const std::string&)) {
    WgcFrameDelivery delivery;
    // Two stacked crops in a padded staging texture. The lower crop is narrower.
    WgcRoiLayout layout{{8, 5}, {{1, 0, 3, 2, 0}, {6, 3, 2, 1, 2}}};
    cv::Mat gpu(3, 6, CV_8UC4, cv::Scalar::all(77));
    gpu.row(1).setTo(cv::Scalar::all(98));
    gpu.row(2).setTo(cv::Scalar::all(42));
    cv::Mat packed;
    layout.Pack(gpu.data, gpu.step, packed);
    check(packed.total() * packed.elemSize() == 32, "retain only the eight sampled BGRA pixels");
    const auto first = delivery.Read(packed, 11, layout);
    cv::Mat expected = cv::Mat::zeros(5, 8, CV_8UC4);
    expected(cv::Rect(1, 0, 3, 1)).setTo(cv::Scalar::all(77));
    expected(cv::Rect(1, 1, 3, 1)).setTo(cv::Scalar::all(98));
    expected(cv::Rect(6, 3, 2, 1)).setTo(cv::Scalar::all(42));
    check(cv::norm(expected, first, cv::NORM_INF) == 0, "pitched crops return to their client coordinates and leave gaps blank");
    check(delivery.Read(packed, 11, layout).data == first.data, "ROI duplicates share one immutable canvas");
    check(delivery.bytesAvoided == 32, "a duplicate skips the packed payload, not a full canvas copy");
    gpu.setTo(cv::Scalar::all(19));
    layout.Pack(gpu.data, gpu.step, packed);
    const auto second = delivery.Read(packed, 12, layout);
    check(first.ptr()[4] == 77 && second.ptr()[4] == 19, "a still-displayed frame cannot be recycled");
    auto third = delivery.Read(packed, 13, layout);
    check(third.data != second.data && third.data != first.data, "readers may outlive both reusable frames");
    layout.slots[0].x = 4;
    const auto moved = delivery.Read(packed, 14, layout);
    check(moved.ptr()[4] == 0 && moved.ptr()[16] == 19, "a new client origin never retains old pixels");
    cv::Mat full(5, 8, CV_8UC4, cv::Scalar::all(63));
    check(delivery.Read(full, 15).ptr()[0] == 63 && delivery.Read(packed, 16, layout).ptr()[0] == 0,
        "full and partial frames alternate without leaking pixels");
    auto crop = delivery.Read(packed, 16, layout)(cv::Rect(4, 0, 1, 1));
    gpu.setTo(cv::Scalar::all(56));
    layout.Pack(gpu.data, gpu.step, packed);
    const auto* reusable = delivery.Read(packed, 17, layout).data;
    check(delivery.Read(packed, 18, layout).data == reusable && crop.ptr()[0] == 19,
        "the idle canvas is reused while a crop holds the other one");
}

inline void TestWgcFrameDelivery(void (*check)(bool, const std::string&)) {
    TestWgcReadoutWait(check);
    TestWgcCompactRoi(check);
    WgcFrameDelivery delivery;
    cv::Mat staging(4, 8, CV_8UC4, cv::Scalar::all(12));
    const auto first = delivery.Read(staging, 17);
    const auto duplicate = delivery.Read(staging, 17);
    check(duplicate.data == first.data && first.data != staging.data,
        "a repeated WGC sequence shares one owned pixel copy");
    staging.setTo(cv::Scalar::all(35));
    delivery.DiscardPixels();
    const auto reread = delivery.Read(staging, 17);
    check(reread.data != first.data && reread.ptr()[0] == 35,
        "invalidated geometry forces a new copy even for the same sequence");
    const auto next = delivery.Read(staging, 18);
    check(next.data != first.data && next.ptr()[0] == 35 && first.ptr()[0] == 12,
        "a new sequence cannot overwrite an outstanding capture");
    cv::Mat resized(8, 4, CV_8UC4, cv::Scalar::all(48));
    check(delivery.Read(resized, 19).size() == resized.size(), "resize delivers new dimensions");
    const auto unnumbered = delivery.Read(staging, 0);
    check(delivery.Read(staging, 0).data != unnumbered.data,
        "unnumbered frames never reuse the previous capture");
    check(delivery.copiesAvoided == 1 && delivery.bytesAvoided == first.total() * first.elemSize(),
        "only the repeated numbered frame counts as avoided copy traffic");
}
