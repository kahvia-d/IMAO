#pragma once
#include "FeatureMatch.h"
#include <bit>
#include <cstdint>
#include <cstring>
#include <vector>

// A search can borrow the original keypoints and use a shorter-lived mapping
// of the same descriptor rows. Neither vector of keypoints is copied.
struct FeatureRows {
    const std::vector<cv::KeyPoint>& points;
    const ImageFeatureData& descriptors;
    FeatureRows(const ImageFeatureData& source) : points(source.imgKeypoints), descriptors(source) {}
    FeatureRows(const ImageFeatureData& source, const ImageFeatureData& view)
        : points(source.imgKeypoints), descriptors(view) {}
};

// For one immutable source only. Each slot names the original row, so probing
// never holds a second copy of a descriptor or depends on its encoded bytes.
class FeatureRowIndex {
public:
    static size_t StorageBytes(size_t rows) {
        // At most 2/3 full. All callers select rows from an int-sized Mat.
        return rows ? std::bit_ceil(rows + (rows + 1) / 2) * sizeof(uint32_t) : 0;
    }

    FeatureRowIndex(FeatureRows source, size_t rows)
        : source_(source), slots_(StorageBytes(rows) / sizeof(uint32_t), UINT32_MAX) {}

    bool Insert(uint32_t row) {
        const auto& data = source_.descriptors;
        if (row >= source_.points.size() || row >= static_cast<size_t>(data.imgDescriptors.rows))
            throw std::out_of_range("Map feature row outside storage");
        if (data.imgDescriptors.type() != CV_32FC1 &&
            (data.imgDescriptors.type() != CV_8UC1 || data.descriptorEncoding.empty() ||
            data.descriptorEncoding.back().endRow <= static_cast<int>(row)))
            throw std::runtime_error("Invalid descriptor encoding range");

        const auto coord = Coordinate(row);
        auto bits = coord;
        bits = (bits ^ (bits >> 30)) * 0xbf58476d1ce4e5b9ULL;
        bits = (bits ^ (bits >> 27)) * 0x94d049bb133111ebULL;
        const auto mask = slots_.size() - 1;
        size_t i = (bits ^ (bits >> 31)) & mask;
        for (size_t step = 0; step < slots_.size(); ++step, i = (i + 1) & mask) {
            auto& previous = slots_[i];
            if (previous == UINT32_MAX) {
                previous = row;
                return true;
            }
            if (previous == row || (Coordinate(previous) == coord && SameDescriptor(previous, row))) return false;
        }
        throw std::length_error("Feature row index capacity exceeded");
    }

private:
    uint64_t Coordinate(uint32_t row) const {
        const auto& pt = source_.points[row].pt;
        return (uint64_t(std::bit_cast<uint32_t>(pt.x)) << 32) | std::bit_cast<uint32_t>(pt.y);
    }

    bool SameDescriptor(uint32_t a, uint32_t b) {
        const auto& data = source_.descriptors.imgDescriptors;
        const size_t bytes = data.cols * sizeof(float);
        if (data.type() == CV_32FC1) return std::memcmp(data.ptr(a), data.ptr(b), bytes) == 0;
        // Different shards may encode the same floats using different scales.
        decoded_.resize(2 * static_cast<size_t>(data.cols));
        source_.descriptors.CopyDescriptorRowTo(a, decoded_.data());
        source_.descriptors.CopyDescriptorRowTo(b, decoded_.data() + data.cols);
        return std::memcmp(decoded_.data(), decoded_.data() + data.cols, bytes) == 0;
    }

    FeatureRows source_;
    std::vector<uint32_t> slots_;
    std::vector<float> decoded_;
};
