#pragma once
#include "../../Runtime/CapturePixels.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>
#include <opencv2/core.hpp>

// Row offsets are in the pitched GPU staging texture. CPU storage concatenates
// just the valid pixels, without pitch padding or the gaps between HUD boxes.
struct WgcRoiLayout {
    struct Slot {
        unsigned x, y, width, height, rowOffset;
        bool operator==(const Slot&) const = default;
    };
    cv::Size size;
    std::vector<Slot> slots;
    bool operator==(const WgcRoiLayout&) const = default;

    CapturePixels ClientView(const cv::Mat& pixels, const cv::Rect& client) const {
        if (slots.empty()) return CapturePixels(pixels)(client);
        if (client.empty() || (client & cv::Rect({}, size)) != client) return {};
        std::vector<cv::Rect> boxes;
        boxes.reserve(slots.size());
        for (const auto& slot : slots) {
            boxes.emplace_back(static_cast<int>(slot.x) - client.x, static_cast<int>(slot.y) - client.y,
                static_cast<int>(slot.width), static_cast<int>(slot.height));
        }
        return CapturePixels::Packed(pixels, client.size(), std::move(boxes));
    }

    cv::Size PackedSize() const {
        size_t pixels = 0;
        for (const auto& box : slots) pixels += static_cast<size_t>(box.width) * box.height;
        return {static_cast<int>(pixels), 1};
    }

    void Pack(const std::uint8_t* source, size_t pitch, cv::Mat& packed) const {
        packed.create(PackedSize(), CV_8UC4);
        auto* dst = packed.data;
        for (const auto& box : slots) {
            const size_t bytes = static_cast<size_t>(box.width) * 4;
            for (unsigned row = 0; row < box.height; ++row) {
                std::memcpy(dst, source + (box.rowOffset + row) * pitch, bytes);
                dst += bytes;
            }
        }
    }

    // Absolute-coordinate OpenCV consumers still receive a client-sized view.
    // Reuse is safe only for a blank canvas belonging to this exact layout.
    void Expand(const cv::Mat& packed, cv::Mat& canvas) const {
        if (slots.empty()) { packed.copyTo(canvas); return; }
        if (canvas.empty()) canvas = cv::Mat::zeros(size, CV_8UC4);
        const auto* src = packed.data;
        for (const auto& box : slots) {
            const size_t bytes = static_cast<size_t>(box.width) * 4;
            for (unsigned row = 0; row < box.height; ++row) {
                std::memcpy(canvas.ptr(box.y + row) + box.x * 4, src, bytes);
                src += bytes;
            }
        }
    }
};

// Only the serialized WGC producer accesses the pool. A published header,
// crop or queued recording keeps its own reference. Once the pool is the sole
// owner, no consumer can acquire another reference to those pixels.
class WgcReadbackPool {
public:
    cv::Mat Acquire(cv::Size size) {
        if (size != size_) {
            slots_ = {};
            size_ = size;
        }
        // Large readbacks can consume 14 MiB per slot. Retire surplus slots
        // after a short run of unused captures, never while a reader holds
        // one. Keep the longer history for inexpensive packed HUD buffers.
        constexpr unsigned longGrace = 60;
        const unsigned idleLimit = size.area() >= 1024 * 1024 ? 8 : longGrace;
        Slot* empty = nullptr;
        Slot* writable = nullptr;
        for (auto& slot : slots_) {
            auto& mat = slot.pixels;
            if (mat.empty()) {
                if (slot.recentlyRetired) --slot.recentlyRetired;
                if (!empty) empty = &slot;
                continue;
            }
            if (!mat.u || CV_XADD(&mat.u->refcount, 0) != 1) {
                slot.idle = 0;
                continue;
            }
            if (!writable) writable = &slot;
            else if (++slot.idle >= (slot.recurring ? longGrace : idleLimit)) {
                mat.release();
                slot.recentlyRetired = longGrace;
            }
        }
        // Reuse an existing allocation even if an earlier slot was retired.
        if (!writable) writable = empty;
        if (!writable) {
            ++spills;
            return cv::Mat(size, CV_8UC4);
        }
        // A quick refill means readers periodically need this slot. Give
        // that slot a longer grace period until the overlap subsides.
        if (writable->pixels.empty()) writable->recurring = writable->recentlyRetired != 0;
        writable->idle = 0;
        writable->pixels.create(size, CV_8UC4);
        return writable->pixels;
    }

    size_t RetainedBytes(const cv::Mat& latest = {}) const {
        size_t bytes = 0;
        bool pooled = false;
        for (const auto& slot : slots_) {
            bytes += slot.pixels.total() * slot.pixels.elemSize();
            pooled |= slot.pixels.data == latest.data;
        }
        return bytes + (pooled ? 0 : latest.total() * latest.elemSize());
    }
    std::uint64_t spills = 0;

private:
    struct Slot {
        cv::Mat pixels;
        unsigned idle = 0, recentlyRetired = 0;
        bool recurring = false;
    };
    std::array<Slot, 5> slots_;
    cv::Size size_;
};

// Owned by one capture loop. Call Read under the producer's frame mutex.
// Consumers take read-only views, including crops and asynchronous recordings.
class WgcFrameDelivery {
public:
    const WgcRoiLayout& Layout() const { return layout_; }

    void DiscardPixels() {
        pixels_.release();
        canvases_ = {};
        layout_ = {};
    }

    cv::Mat Read(const cv::Mat& latest, std::uint64_t sequence, const WgcRoiLayout& layout = {}) {
        return ReadImpl(latest, sequence, layout, false);
    }

    // Only for immutable, ref-counted readbacks from WgcReadbackPool.
    cv::Mat ReadPublished(const cv::Mat& latest, std::uint64_t sequence, const WgcRoiLayout& layout) {
        return ReadImpl(latest, sequence, layout, true);
    }

    std::uint64_t copiesAvoided = 0;
    std::uint64_t bytesAvoided = 0;

private:
    cv::Mat ReadImpl(const cv::Mat& latest, std::uint64_t sequence, const WgcRoiLayout& layout, bool published) {
        if (sequence != 0 && sequence == sequence_ && published == published_ && !pixels_.empty()) {
            ++copiesAvoided;
            bytesAvoided += latest.total() * latest.elemSize();
            return pixels_;
        }
        // Older consumers may still own this allocation. Never copy into it.
        pixels_.release();
        if (!(layout_ == layout)) {
            canvases_ = {};
            layout_ = layout;
        }
        if (published) pixels_ = latest;
        else if (!layout.slots.empty()) {
            // The pool owns one Mat reference. OpenCV crops, published frames
            // and asynchronous recorders all retain the same UMatData. No new
            // reader can acquire a canvas once this is its sole remaining ref.
            for (auto& canvas : canvases_) {
                if (canvas.empty() || (canvas.u && CV_XADD(&canvas.u->refcount, 0) == 1)) {
                    layout.Expand(latest, canvas);
                    pixels_ = canvas;
                    break;
                }
            }
        }
        // All pooled canvases busy, or a full frame: return an independent copy.
        if (pixels_.empty()) layout.Expand(latest, pixels_);
        published_ = published;
        sequence_ = sequence;
        return pixels_;
    }

    bool published_ = false;
    WgcRoiLayout layout_;
    std::array<cv::Mat, 2> canvases_;
    cv::Mat pixels_;
    std::uint64_t sequence_ = 0;
};
