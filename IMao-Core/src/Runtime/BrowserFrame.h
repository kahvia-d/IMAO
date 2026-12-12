#pragma once
#include "BrowserContentArea.h"
#include "GameCaptureTarget.h"
#include "../WindowsCapture/BitBltCapture/BitBltCapture.h"
#include <opencv2/core.hpp>
#include <thread>

namespace BrowserFrame {
inline cv::Mat View(const cv::Mat& image, const RECT& area) {
    return image(cv::Rect(area.left, area.top, area.right-area.left, area.bottom-area.top));
}

// Input is always the complete browser client. PrintWindow already returns
// this origin, whereas WGC includes the non-client frame. Inspect only the
// video surface so the browser's toolbar cannot make a black stream pass.
inline bool Inspect(const cv::Mat& client, const GameCaptureTarget::Selection& target,
                    std::optional<RECT>& content) {
    content.reset();
    if (client.cols != target.width || client.rows != target.height ||
        (client.type() != CV_8UC3 && client.type() != CV_8UC4) ||
        !GameCaptureTarget::ValidArea(target.surface, client.cols, client.rows)) return false;
    const auto surface = View(client, target.surface);
    const auto pixel = [&](int x, int y) {
        return surface.ptr<unsigned char>(y) + x * surface.channels();
    };
    // Compare within the same frame. A stationary map is still valid.
    const auto* first = pixel(surface.cols/2, surface.rows/2);
    bool varied = false;
    for (int y = surface.rows/5; !varied && y < surface.rows*4/5; y += surface.rows/36) {
        for (int x = surface.cols/5; x < surface.cols*4/5; x += surface.cols/64) {
            const auto* p = pixel(x,y);
            if (std::abs(p[0]-first[0]) > 3 || std::abs(p[1]-first[1]) > 3 || std::abs(p[2]-first[2]) > 3) {
                varied = true;
                break;
            }
        }
    }
    if (!varied) return false;
    content = BrowserContentArea::Detect(surface.cols, surface.rows, [&](int x, int y) {
        const auto* p = pixel(x,y);
        return (std::max)({p[0],p[1],p[2]});
    });
    return true;
}

inline bool ReadPrintWindow(BitBltCapture& capture, const GameCaptureTarget::Selection& target,
                            bool startup, cv::Mat& client, std::optional<RECT>& content) {
    // The first successful PrintWindow can precede the first composed frame.
    // Only startup gets a short retry, the capture loop already paces itself.
    for (int i = 0; i < (startup ? 3 : 1); ++i) {
        if (i) std::this_thread::sleep_for(std::chrono::milliseconds(35));
        if (!GameCaptureTarget::Matches(target) || GetDpiForWindow(target.window) != target.dpi ||
            !capture.GetSnapshot_PrintWindow(client,BitBltCapture::Mode::PrintWindowOnly)) break;
        if (Inspect(client,target,content)) return true;
        if (client.cols != target.width || client.rows != target.height) break;
    }
    client.release();
    content.reset();
    return false;
}
}
