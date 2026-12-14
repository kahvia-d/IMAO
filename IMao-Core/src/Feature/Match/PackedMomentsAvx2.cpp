#if defined(_MSC_VER) && defined(_M_X64)
#include <immintrin.h>
namespace ViewportFlann {
// Preserve the original order of additions in every descriptor component.
// Process 32 independent components together, with separate multiply and add.
__declspec(noinline) void PackedMomentsAvx2(const float* sample, const int* rows, int n,
    float* mean, float* variance) {
    const auto divisor = _mm256_set1_ps(static_cast<float>(n));
    for (int d = 0; d < 128; d += 32) {
        __m256 sums[4]{}, squares[4]{};
        for (int i = 0; i < n; ++i) {
            const auto* row = sample + rows[i] * 128 + d;
            for (int j = 0; j < 4; ++j)
                sums[j] = _mm256_add_ps(sums[j], _mm256_loadu_ps(row + j * 8));
        }
        for (int j = 0; j < 4; ++j) {
            sums[j] = _mm256_div_ps(sums[j], divisor);
            _mm256_storeu_ps(mean + d + 8*j, sums[j]);
        }
        for (int i = 0; i < n; ++i) {
            const auto* row = sample + rows[i] * 128 + d;
            for (int j = 0; j < 4; ++j) {
                const auto delta = _mm256_sub_ps(_mm256_loadu_ps(row + 8*j), sums[j]);
                squares[j] = _mm256_add_ps(squares[j], _mm256_mul_ps(delta, delta));
            }
        }
        for (int j = 0; j < 4; ++j) _mm256_storeu_ps(variance + d + 8*j, squares[j]);
    }
}
}
#endif
