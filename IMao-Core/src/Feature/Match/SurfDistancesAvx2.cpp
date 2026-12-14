#if defined(_MSC_VER) && defined(_M_X64)
#include <immintrin.h>
#include <cstddef>

namespace SurfDistances {
// The bundled OpenCV x64 normL2Sqr_ accumulates sixteen partial sums.
// Preserve its addition order, including the last (x+z)+(y+w) reduction.
// Process four queries together, loading each training component once.
// Keep AVX instructions inside this function behind the CPU/OS check.
__declspec(noinline) void FourAtATime(const float* row, const float* base,
    size_t stride, int columns, float* values) {
    for (int i = 0; i < columns; i += 4) {
        const auto* query = base + i * stride;
        __m256 a0{}, b0{}, a1{}, b1{}, a2{}, b2{}, a3{}, b3{};
        for (int j = 0; j < 128; j += 16) {
            const auto x = _mm256_loadu_ps(row + j);
            const auto y = _mm256_loadu_ps(row + j + 8);
            const auto accumulate = [&](const float* q, __m256& a, __m256& b) {
                const auto u = _mm256_sub_ps(x, _mm256_loadu_ps(q));
                const auto v = _mm256_sub_ps(y, _mm256_loadu_ps(q + 8));
                a = _mm256_add_ps(a, _mm256_mul_ps(u, u));
                b = _mm256_add_ps(b, _mm256_mul_ps(v, v));
            };
            accumulate(query + j, a0, b0);
            accumulate(query + j + stride, a1, b1);
            accumulate(query + j + stride * 2, a2, b2);
            accumulate(query + j + stride * 3, a3, b3);
        }
        const auto pair = [](__m256 a, __m256 b, __m256 c, __m256 d) {
            auto sum = _mm256_add_ps(_mm256_permute2f128_ps(a, c, 0x20), _mm256_permute2f128_ps(a, c, 0x31));
            sum = _mm256_add_ps(sum, _mm256_permute2f128_ps(b, d, 0x20));
            return _mm256_add_ps(sum, _mm256_permute2f128_ps(b, d, 0x31));
        };
        const auto first = pair(a0, b0, a1, b1);
        const auto second = pair(a2, b2, a3, b3);
        const auto lanes = _mm256_add_ps(_mm256_shuffle_ps(first, second, 0x44),
                                         _mm256_shuffle_ps(first, second, 0xee));
        const auto lo = _mm256_castps256_ps128(lanes), hi = _mm256_extractf128_ps(lanes, 1);
        const auto left = _mm_unpacklo_ps(lo, hi), right = _mm_unpackhi_ps(lo, hi);
        const auto sum = _mm_add_ps(_mm_movelh_ps(left, right), _mm_movehl_ps(right, left));
        _mm_storeu_ps(values + i, _mm_sqrt_ps(sum));
    }
}
} // namespace SurfDistances
#endif
