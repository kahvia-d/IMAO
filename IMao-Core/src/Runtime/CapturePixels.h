#pragma once
#include <opencv2/core.hpp>
#include <utility>
#include <vector>

// Immutable client coordinates over either a normal Mat or packed BGRA boxes.
// A crop owns a reference to the underlying readback, even after the capture
// and its producer have gone away. There is no implicit full-frame conversion.
class CapturePixels {
public:
    CapturePixels() = default;
    CapturePixels(cv::Mat image) : cols(image.cols), rows(image.rows), storage_(std::move(image)) {}
    CapturePixels(const cv::MatExpr& expr) : CapturePixels(cv::Mat(expr)) {}

    static CapturePixels Packed(const cv::Mat& pixels, cv::Size client, std::vector<cv::Rect> boxes) {
        if (client.empty() || boxes.empty() || pixels.rows != 1 || pixels.type() != CV_8UC4 || !pixels.u) return {};
        size_t remaining = pixels.total();
        for (auto box : boxes) {
            const auto count = static_cast<size_t>(box.width) * box.height;
            if (box.empty() || count > remaining) return {};
            remaining -= count;
        }
        if (remaining) return {};
        CapturePixels result(pixels);
        result.cols = client.width;
        result.rows = client.height;
        result.boxes_ = std::move(boxes);
        return result;
    }

    int cols = 0, rows = 0;
    bool empty() const { return storage_.empty(); }
    int channels() const { return storage_.channels(); }
    int depth() const { return storage_.depth(); }
    cv::Size size() const { return {cols, rows}; }
    const cv::Mat& Storage() const { return storage_; }
    cv::Mat Full() const { return (*this)(cv::Rect(0, 0, cols, rows)); }

    // A crop spanning multiple boxes is already an independent allocation.
    // Detach direct views so queued work cannot pin the entire capture.
    cv::Mat OwnedCrop(cv::Rect region) const {
        auto crop = (*this)(region);
        if (crop.u == storage_.u) return crop.clone();
        return crop;
    }

    // During an ROI change a frame may still contain just the previous HUD
    // tiles. A camera tracker needs real pixels throughout the requested view.
    cv::Mat DirectView(cv::Rect region) const {
        if (empty() || region.empty() || (region & cv::Rect(0, 0, cols, rows)) != region) return {};
        if (boxes_.empty()) return storage_(region);
        int offset = 0;
        for (auto box : boxes_) {
            if ((region & box) == region) return Tile(offset, box)(region - box.tl());
            offset += box.area();
        }
        return {};
    }

    cv::Mat operator()(cv::Rect region) const {
        auto direct = DirectView(region);
        if (!direct.empty() || boxes_.empty()) return direct;
        if (region.empty() || (region & cv::Rect(0, 0, cols, rows)) != region) return {};
        // A transition or diagnostic may span multiple boxes. Preserve the
        // legacy black gaps, allocating only the rectangle requested.
        cv::Mat result = cv::Mat::zeros(region.size(), storage_.type());
        int offset = 0;
        for (auto box : boxes_) {
            const auto overlap = region & box;
            if (!overlap.empty()) Tile(offset, box)(overlap - box.tl()).copyTo(result(overlap - region.tl()));
            offset += box.area();
        }
        return result;
    }

private:
    cv::Mat Tile(int offset, cv::Rect box) const {
        cv::Mat tile = storage_.colRange(offset, offset + box.area()).reshape(4, box.height);
        // Constrain locateROI (used for filter borders) to this tile. Keep
        // the allocator and refcount of the packed allocation intact.
        tile.datastart = tile.data;
        tile.dataend = tile.datalimit = tile.data + tile.total() * tile.elemSize();
        tile.flags &= ~cv::Mat::SUBMATRIX_FLAG;
        return tile;
    }
    cv::Mat storage_;
    std::vector<cv::Rect> boxes_;
};
