#pragma once
#include "WindowsCapture/WindowsGraphicsCapture/WgcFrameDelivery.h"
#include <iostream>
#include <thread>
#include <vector>

template<class Check>
void TestWgcPublishedStorage(Check check) {
    WgcReadbackPool pool;
    WgcFrameDelivery reader;
    cv::Mat latest;
    const cv::Size size{37, 19};
    cv::Mat pitched(size.height, size.width + 5, CV_8UC4);
    const auto publish = [&](int value, uint64_t sequence) {
        auto writable = pool.Acquire(size);
        pitched.setTo(cv::Scalar::all(value));
        pitched.colRange(0, size.width).copyTo(writable);
        latest = std::move(writable);
        return reader.ReadPublished(latest, sequence, {});
    };
    auto first = publish(11, 1);
    check(first.data == latest.data && first.isContinuous() && first.data != pitched.data,
        "only the mapped-to-owned copy is needed for a published full frame");
    auto held = first(cv::Rect(3, 4, 10, 10));
    first.release();
    std::vector<cv::Mat> outstanding;
    for (int n = 2; n <= 10; ++n) outstanding.push_back(publish(10 + n, n));
    check(pool.RetainedBytes() <= 5 * size.area() * 4 && pool.spills > 0,
        "a slow recorder cannot grow the retained pool or block capture");
    for (int n = 2; n <= 10; ++n)
        check(cv::countNonZero(outstanding[n - 2].reshape(1) != 10 + n) == 0,
            "even overflow frames retain their source pixels");
    auto duplicate = reader.ReadPublished(latest, 10, {});
    check(duplicate.data == outstanding.back().data && reader.copiesAvoided == 1,
        "duplicate identity survives shared handoff");
    duplicate.release();
    outstanding.clear();
    std::jthread observer([oldCrop = std::move(held), &check] {
        for (int i = 0; i < 128; ++i)
            if (cv::countNonZero(oldCrop.reshape(1) != 11) != 0) {
                check(false, "retired crop changed while the producer advanced"); return;
            }
    });
    for (int n = 11; n <= 160; ++n) publish(n, n);
    observer.join();
    check(pool.RetainedBytes() <= 3 * size.area() * 4, "unused high-water slots age out");
    auto captured = publish(191, 161);
    auto resized = pool.Acquire({17, 1});
    resized.setTo(cv::Scalar::all(3));
    check(pool.RetainedBytes() == 17 * 4 && captured.data[0] == 191,
        "switching to packed storage promptly retires full-size slots without invalidating readers");
    reader.DiscardPixels();
    check(reader.ReadPublished(resized, 161, {}).data == resized.data, "invalidated geometry cannot reuse a stale frame");
}

template<class Check>
void BenchmarkWgcPublishedStorage(Check check, FrameStorage::Allocator& allocator) {
    constexpr int count = 109;
    const cv::Size size{2560, 1440};
    cv::Mat mapped(size, CV_8UC4, cv::Scalar::all(127));
    const auto activity = [&] {
        return allocator.Read().activity[static_cast<size_t>(FrameStorage::Origin::CaptureBuffer)];
    };
    auto run = [&](bool shared) {
        FrameStorage::Scope scope(FrameStorage::Origin::CaptureBuffer);
        WgcReadbackPool pool;
        WgcFrameDelivery delivery;
        std::array<cv::Mat, 3> consumers;
        cv::Mat scratch, latest;
        const auto before = activity();
        const auto start = std::chrono::steady_clock::now();
        for (int n = 1; n <= count; ++n) {
            mapped.ptr()[0] = static_cast<uint8_t>(n);
            if (shared) scratch = pool.Acquire(size);
            mapped.copyTo(scratch);
            std::swap(latest, scratch);
            if (shared) scratch.release();
            consumers[n % consumers.size()] = shared
                ? delivery.ReadPublished(latest, n, {}) : delivery.Read(latest, n);
            if (n >= 3) check(consumers[(n - 2) % consumers.size()].data[0] == n - 2,
                "delayed 1440p consumer sees the original frame");
        }
        const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        const auto after = activity();
        std::cout << "WGC full 1440p frames=" << count << " shared=" << shared
            << " allocations=" << after.created - before.created << " bytes=" << after.allocatedBytes - before.allocatedBytes
            << " ms=" << elapsed << '\n';
        return after.created - before.created;
    };
    auto baseline = run(false);
    const auto shared = run(true);
    check(baseline >= count && shared <= 5, "steady-state published readback allocation count is bounded by reader overlap");
}
