#pragma once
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

    void Pack(const std::uint8_t* source, size_t pitch, cv::Mat& packed) const {
        size_t pixels = 0;
        for (const auto& box : slots) pixels += static_cast<size_t>(box.width) * box.height;
        packed.create(1, static_cast<int>(pixels), CV_8UC4);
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

// Owned by one capture loop. Call Read under the producer's frame mutex.
// Consumers take read-only views, including crops and asynchronous recordings.
class WgcFrameDelivery {
public:
    void DiscardPixels() {
        pixels_.release();
        canvases_ = {};
        layout_ = {};
    }

    cv::Mat Read(const cv::Mat& latest, std::uint64_t sequence, const WgcRoiLayout& layout = {}) {
        if (sequence != 0 && sequence == sequence_ && !pixels_.empty()) {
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
        if (!layout.slots.empty()) {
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
        sequence_ = sequence;
        return pixels_;
    }

    std::uint64_t copiesAvoided = 0;
    std::uint64_t bytesAvoided = 0;

private:
    WgcRoiLayout layout_;
    std::array<cv::Mat, 2> canvases_;
    cv::Mat pixels_;
    std::uint64_t sequence_ = 0;
};
