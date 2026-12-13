#pragma once
#include "FeatureMatch.h"
#include "ExactDescriptorMatcher.h"

inline cv::Mat DescriptorBatch(const ImageFeatureData& map, int begin, int end, cv::Mat& decoded,
    const std::function<bool()>& interrupted) {
    if (map.imgDescriptors.type() == CV_32FC1) return map.imgDescriptors.rowRange(begin, end);
    // For 128-column SURF this expands at most 4096 rows (2 MiB).
    if (decoded.rows < end - begin || decoded.cols != map.imgDescriptors.cols)
        decoded.create(end - begin, map.imgDescriptors.cols, CV_32FC1);
    for (int row = begin; row < end; ++row) {
        if (((row - begin) % 512) == 0 && interrupted && interrupted()) throw SearchInterrupted{};
        map.CopyDescriptorRowTo(row, decoded.ptr<float>(row - begin));
    }
    return decoded.rowRange(0, end - begin);
}

template<class Visit>
inline void VisitExactNeighbors(const ImageFeatureData& map, const cv::Mat& query,
    ExactMatchScratch& scratch, Visit visit, const std::function<bool()>& interrupted = {}) {
    VisitDescriptorBatchesExactly(map.imgDescriptors.rows, query, [&](int begin, int end) {
        return DescriptorBatch(map, begin, end, scratch.decoded, interrupted);
    }, scratch, visit, interrupted);
}

inline void MatchDescriptorsExactly(const ImageFeatureData& map, const cv::Mat& query,
    std::vector<std::vector<cv::DMatch>>& forward, std::vector<std::vector<cv::DMatch>>& reverse,
    const std::function<bool()>& interrupted = {}) {
    cv::Mat decoded;
    MatchDescriptorBatchesExactly(map.imgDescriptors.rows, query, [&](int begin, int end) {
        return DescriptorBatch(map, begin, end, decoded, interrupted);
    }, forward, reverse, interrupted);
}
