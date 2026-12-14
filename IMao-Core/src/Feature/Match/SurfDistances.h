#pragma once

#include <opencv2/core.hpp>
#include <opencv2/core/hal/hal.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace SurfDistances {
#if defined(_MSC_VER) && defined(_M_X64)
// Only called after a hardware check. The caller rounds columns down
// to a multiple of four and evaluates the tail with the reference kernel.
void FourAtATime(const float* row, const float* query, size_t stride, int columns, float* values);

inline bool Compatible() {
    if (!cv::checkHardwareSupport(CV_CPU_AVX2)) return false;
    // Different OpenCV builds can select a different accumulation order.
    // Refuse this path if the installed kernel does not agree bit for bit.
    float row[128], queries[8 * 128], values[8];
    uint32_t state = 41;
    auto sample = [&] {
        state = state * 1664525u + 1013904223u;
        return float(int(state >> 8) - 8388608) * 1.e-8f;
    };
    for (auto& x : row) x = sample();
    for (auto& x : queries) x = sample();
    FourAtATime(row, queries, 128, 8, values);
    for (int i = 0; i < 8; ++i)
        if (values[i] != std::sqrt(cv::hal::normL2Sqr_(row, queries + i * 128, 128))) return false;
    return true;
}
#endif
inline bool Enabled() {
#if defined(_MSC_VER) && defined(_M_X64)
    static const bool enabled = [] {
        char value[8]{};
        size_t size = 0;
        if (getenv_s(&size, value, sizeof(value), "IMAO_REFERENCE_MINIMAP_MATCH") == 0 && value[0] == '1')
            return false;
        return Compatible();
    }();
    return enabled;
#else
    return false;
#endif
}
} // namespace SurfDistances
