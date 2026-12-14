#pragma once
#include "SurfDistances.h"
#include <opencv2/features2d.hpp>
#include <opencv2/core/hal/hal.hpp>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <stdexcept>

struct SearchInterrupted : std::exception {
    const char* what() const noexcept override { return "visual search interrupted"; }
};

// One search may verify many tiles against the same query. Scratch is owned
// by that invocation, never by the engine shared with the tracking thread.
struct ExactMatchScratch {
    bool streamSmallQueries = false;
    bool allowGrouped = true;
    cv::Mat decoded, distances;
    std::vector<float> reverseDistances;
    std::vector<int> reverseRows;
};

// Visit each row after updating the reverse minimum with ALL its distances.
// Discarding a weak forward pair must not change the mutual-neighbour test.
template<class RowProvider, class Visit>
inline void VisitDescriptorBatchesExactly(int mapRows, const cv::Mat& query, RowProvider provideRows,
    ExactMatchScratch& scratch, Visit visit,
    const std::function<bool()>& interrupted = {}) {
    auto& reverseDistances = scratch.reverseDistances;
    auto& reverseRows = scratch.reverseRows;
    reverseDistances.assign(query.rows, std::numeric_limits<float>::max());
    reverseRows.assign(query.rows, -1);
    if (mapRows == 0 || query.empty()) return;
    // A compact SURF query (up to 64 KiB) can use the same float L2 kernel
    // as OpenCV batchDistance directly, without scheduling workers per tile.
    const bool stream = scratch.streamSmallQueries && query.type() == CV_32FC1 &&
        query.cols == 128 && query.rows <= 128;
    const int grouped = stream && scratch.allowGrouped && SurfDistances::Enabled() ? query.rows / 4 * 4 : 0;
    constexpr size_t distanceBufferBytes = 2 * 1024 * 1024;
    // A streamed match only needs one distance row. Keep decoded data
    // close to the kernel, with the same 512-row cancellation interval.
    const int batchRows = grouped ? 512 : static_cast<int>(std::max<size_t>(1, std::min<size_t>(4096,
        distanceBufferBytes / (static_cast<size_t>(query.rows) * sizeof(float)))));
    for (int begin = 0; begin < mapRows; begin += batchRows) {
        if (interrupted && interrupted()) throw SearchInterrupted{};
        const int end = std::min(begin + batchRows, mapRows);
        const cv::Mat rows = provideRows(begin, end);
        const bool serial = stream && rows.type() == CV_32FC1 && rows.cols == query.cols;
        const int height = serial ? 1 : end - begin;
        if (scratch.distances.rows < height || scratch.distances.cols != query.rows)
            scratch.distances.create(height, query.rows, CV_32F);
        auto distances = scratch.distances.rowRange(0, height);
        if (!serial) cv::batchDistance(rows, query, distances, CV_32F, cv::noArray(), cv::NORM_L2);
        for (int row = begin; row < end; ++row) {
            float* values = distances.ptr<float>(serial ? 0 : row - begin);
            if (serial) {
                if (row != begin && (row - begin) % 512 == 0 && interrupted && interrupted())
                    throw SearchInterrupted{};
                const auto* descriptor = rows.ptr<float>(row - begin);
#if defined(_MSC_VER) && defined(_M_X64)
                if (grouped)
                    SurfDistances::FourAtATime(descriptor, query.ptr<float>(), query.step1(), grouped, values);
#endif
                for (int column = grouped; column < query.rows; ++column)
                    values[column] = std::sqrt(cv::hal::normL2Sqr_(descriptor, query.ptr<float>(column), query.cols));
            }
            int first = -1, second = -1;
            for (int column = 0; column < query.rows; ++column) {
                if (first < 0 || values[column] < values[first]) { second = first; first = column; }
                else if (second < 0 || values[column] < values[second]) second = column;
                if (values[column] < reverseDistances[column]) {
                    reverseDistances[column] = values[column]; reverseRows[column] = row;
                }
            }
            visit(row, first, second, values);
        }
    }
}

template<class RowProvider>
inline void MatchDescriptorBatchesExactly(int mapRows, const cv::Mat& query, RowProvider provideRows,
    std::vector<std::vector<cv::DMatch>>& forward,
    std::vector<std::vector<cv::DMatch>>& reverse,
    const std::function<bool()>& interrupted = {}) {
    forward.assign(mapRows, {});
    reverse.assign(query.rows, {});
    ExactMatchScratch scratch;
    VisitDescriptorBatchesExactly(mapRows, query, provideRows, scratch,
        [&](int row, int first, int second, const float* values) {
            if (first >= 0) forward[row].emplace_back(row, first, values[first]);
            if (second >= 0) forward[row].emplace_back(row, second, values[second]);
        }, interrupted);
    for (int row = 0; row < query.rows; ++row)
        if (scratch.reverseRows[row] >= 0)
            reverse[row].emplace_back(row, scratch.reverseRows[row], scratch.reverseDistances[row]);
}

inline void MatchDescriptorsExactly(const cv::Mat& map, const cv::Mat& query,
    std::vector<std::vector<cv::DMatch>>& forward,
    std::vector<std::vector<cv::DMatch>>& reverse,
    const std::function<bool()>& interrupted = {}) {
    MatchDescriptorBatchesExactly(map.rows, query, [&](int begin, int end) { return map.rowRange(begin, end); },
        forward, reverse, interrupted);
}
