#pragma once

#include <opencv2/flann.hpp>
#include "ViewportWorkerPool.h"
#include <algorithm>
#include <cstddef>
#include <functional>
#include <optional>
#include <thread>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace ViewportFlann {
#if defined(_M_X64) || defined(__SSE2__)
// A separate distance type confines the optimization to viewport indices.
// OpenCV's L2<float> adds four squares from left to right, then adds the
// group to the total. Compute four groups in parallel, never reassociate.
struct Distance : cvflann::L2<float> {
    // FLANN copies the distance into the index. Only candidate builds install
    // a checkpoint. The vocabulary and query traversals never call it.
    const std::function<void()>* buildCheckpoint = nullptr;
    unsigned splits = 0;

    float operator()(const float* a, const float* b, std::size_t length, float cutoff = -1) const {
        if (length != 128 || cutoff > 0)
            return cvflann::L2<float>::operator()(a, b, length, cutoff);
        const auto squares = [a, b](int offset) {
            const auto diff = _mm_sub_ps(_mm_loadu_ps(a + offset), _mm_loadu_ps(b + offset));
            return _mm_mul_ps(diff, diff);
        };
        auto total = _mm_setzero_ps();
        for (int i = 0; i < 128; i += 16) {
            auto x = squares(i), y = squares(i + 4), z = squares(i + 8), w = squares(i + 12);
            _MM_TRANSPOSE4_PS(x, y, z, w);
            const auto groups = _mm_add_ps(_mm_add_ps(_mm_add_ps(x, y), z), w);
            total = _mm_add_ss(total, groups);
            total = _mm_add_ss(total, _mm_shuffle_ps(groups, groups, _MM_SHUFFLE(1,1,1,1)));
            total = _mm_add_ss(total, _mm_movehl_ps(groups, groups));
            total = _mm_add_ss(total, _mm_shuffle_ps(groups, groups, _MM_SHUFFLE(3,3,3,3)));
        }
        return _mm_cvtss_f32(total);
    }
};

// One lane per dimension. The order of the input rows matters even when
// the variances are nearly equal, since it determines the random split.
inline void Moments(const cvflann::Matrix<float>& data, const int* rows, int count,
                    float* mean, float* variance) {
    const auto divisor = _mm_set1_ps(static_cast<float>(count));
    std::size_t d = 0;
    for (; d + 16 <= data.cols; d += 16) {
        __m128 sums[4]{};
        for (int i = 0; i < count; ++i) {
            const auto* row = data[rows[i]] + d;
            for (int j = 0; j < 4; ++j)
                sums[j] = _mm_add_ps(sums[j], _mm_loadu_ps(row + 4*j));
        }
        for (int j = 0; j < 4; ++j) {
            sums[j] = _mm_div_ps(sums[j], divisor);
            _mm_storeu_ps(mean + d + 4*j, sums[j]);
        }
        __m128 squares[4]{};
        for (int i = 0; i < count; ++i) {
            const auto* row = data[rows[i]] + d;
            for (int j = 0; j < 4; ++j) {
                const auto diff = _mm_sub_ps(_mm_loadu_ps(row + 4*j), sums[j]);
                squares[j] = _mm_add_ps(squares[j], _mm_mul_ps(diff, diff));
            }
        }
        for (int j = 0; j < 4; ++j)
            _mm_storeu_ps(variance + d + 4*j, squares[j]);
    }
    for (; d < data.cols; ++d) {
        float sum = 0, squares = 0;
        for (int i = 0; i < count; ++i) sum += data[rows[i]][d];
        mean[d] = sum / count;
        for (int i = 0; i < count; ++i) {
            const float diff = data[rows[i]][d] - mean[d];
            squares += diff * diff;
        }
        variance[d] = squares;
    }
}
#else
using Distance = cvflann::L2<float>;
#endif
} // namespace ViewportFlann

#if defined(_M_X64) || defined(__SSE2__)
namespace cvflann {
// Specialize only this instantiation's split statistics. Leave sampling,
// tied dimensions, RNG, partitioning, traversal and allocation with FLANN.
template<>
inline void KDTreeIndex<ViewportFlann::Distance>::meanSplit(
    int* rows, int count, int& split, int& dimension, float& pivot) {
    if (distance_.buildCheckpoint && ((distance_.splits++ & 511u) == 0 || count >= 4096))
        (*distance_.buildCheckpoint)();
    ViewportFlann::Moments(dataset_, rows, (std::min)(int(SAMPLE_MEAN) + 1, count), mean_, var_);
    dimension = selectDivision(var_);
    pivot = mean_[dimension];
    int below, through;
    planeSplit(rows, count, dimension, pivot, below, through);
    split = below == count || through == 0 ? count / 2 : std::clamp(count / 2, below, through);
}
} // namespace cvflann
#endif

namespace ViewportFlann {
using Index = cvflann::KDTreeIndex<Distance>;
} // namespace ViewportFlann
