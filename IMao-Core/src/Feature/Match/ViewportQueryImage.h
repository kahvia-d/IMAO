#pragma once

#include "ViewportWorkerPool.h"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <vector>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace ViewportQueryImage {
#if defined(_M_X64) || defined(__SSE2__)
// OpenCV 4.11 uses 11-bit cubic weights for byte images. At 1.5x the
// fractional part can round differently after row 768. Always compute it
// from the coordinate in the complete destination, never the strip.
struct Cubic {
    int first;
    short w[4];
};

inline std::vector<Cubic> Axis(int length, double factor) {
    std::vector<Cubic> axis(length);
    const double step = 1.0 / factor;
    for (int i = 0; i < length; ++i) {
        const float pos = float((i + 0.5) * step - 0.5);
        const int base = cvFloor(pos);
        const float x = pos - base, y = 1.f - x, z = 1.f + x;
        constexpr float a = -0.75f;
        const float p = ((a*z - 5*a)*z + 8*a)*z - 4*a;
        const float q = ((a + 2)*x - (a + 3))*x*x + 1;
        const float r = ((a + 2)*y - (a + 3))*y*y + 1;
        const auto fixed = [](float weight) { return cv::saturate_cast<short>(weight * 2048); };
        axis[i] = {base - 1, {fixed(p), fixed(q), fixed(r), fixed(1.f - p - q - r)}};
    }
    return axis;
}

template<int Channels>
inline void Horizontal(const uchar* source, int width, const std::vector<Cubic>& axis, int* dst) {
    for (const auto& tap : axis) {
        const int x = tap.first;
        if (x >= 0 && x + 3 < width) {
            const auto* p = source + x*Channels;
            for (int c = 0; c < Channels; ++c)
                dst[c] = p[c]*tap.w[0] + p[c+Channels]*tap.w[1] +
                         p[c+2*Channels]*tap.w[2] + p[c+3*Channels]*tap.w[3];
        } else {
            for (int c = 0; c < Channels; ++c) {
                int sum = 0;
                for (int k = 0; k < 4; ++k)
                    sum += source[std::clamp(x+k, 0, width-1)*Channels+c]*tap.w[k];
                dst[c] = sum;
            }
        }
        dst += Channels;
    }
}

// Match both the vector and scalar tail rounding in OpenCV's byte path.
inline void Vertical(const int* const rows[4], const short* w, uchar* out, int count) {
    __m128 weight[4];
    for (int i = 0; i < 4; ++i) weight[i] = _mm_set1_ps(w[i] * (1.f / (1 << 22)));
    const auto four = [&](int offset) {
        const auto product = [&](int k) {
            const auto samples = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rows[k] + offset));
            return _mm_mul_ps(_mm_cvtepi32_ps(samples), weight[k]);
        };
        return _mm_cvtps_epi32(_mm_add_ps(product(0),
            _mm_add_ps(product(1), _mm_add_ps(product(2), product(3)))));
    };
    int x = 0;
    for (; x + 8 <= count; x += 8) {
        const auto values = _mm_packs_epi32(four(x), four(x + 4));
        _mm_storel_epi64(reinterpret_cast<__m128i*>(out + x), _mm_packus_epi16(values, values));
    }
    for (; x < count; ++x) {
        const int value = rows[0][x]*w[0] + rows[1][x]*w[1] + rows[2][x]*w[2] + rows[3][x]*w[3];
        out[x] = cv::saturate_cast<uchar>((value + (1 << 21)) >> 22);
    }
}

struct Scratch {
    cv::Mat horizontal, color;
};

// A worker needs only four filtered source rows plus a few color rows.
// Convert after rounding each channel, exactly as for a full resized Mat.
inline void Enlarge(const cv::Mat& source, cv::Mat& gray, int begin, int end, Scratch& temp,
                    const std::vector<Cubic>& xs, const std::vector<Cubic>& ys, int code) {
    int cached[4] = {-1, -1, -1, -1};
    for (int first = begin; first < end; first += temp.color.rows) {
        const int last = (std::min)(end, first + temp.color.rows);
        for (int y = first; y < last; ++y) {
            const int* rows[4];
            for (int k = 0; k < 4; ++k) {
                const int sy = std::clamp(ys[y].first + k, 0, source.rows - 1);
                const int slot = sy % 4;
                auto* line = temp.horizontal.ptr<int>(slot);
                if (cached[slot] != sy) {
                    if (source.channels() == 4) Horizontal<4>(source.ptr(sy), source.cols, xs, line);
                    else Horizontal<3>(source.ptr(sy), source.cols, xs, line);
                    cached[slot] = sy;
                }
                rows[k] = line;
            }
            Vertical(rows, ys[y].w, temp.color.ptr(y - first), temp.horizontal.cols);
        }
        cv::cvtColor(temp.color.rowRange(0, last - first), gray.rowRange(first, last), code);
    }
}
#endif

// Keep the general OpenCV path for unusual effective scales, including
// high-resolution normalization. Batches have exclusive destination rows.
inline bool TryGray(const cv::Mat& source, double factor, ViewportWorkerPool& workers, cv::Mat& gray) {
#if defined(_M_X64) || defined(__SSE2__)
    if ((source.type() != CV_8UC3 && source.type() != CV_8UC4) ||
        (factor != 1.0 && factor != 0.75 && factor != 1.5 && factor != 2.0) ||
        source.cols < 8 || source.rows < 8) return false;
    const int width = cvRound(source.cols * factor), height = cvRound(source.rows * factor);
    const int code = source.channels() == 3 ? cv::COLOR_BGR2GRAY : cv::COLOR_BGRA2GRAY;
    const bool enlarge = factor > 1;
    const auto xs = enlarge ? Axis(width, factor) : std::vector<Cubic>{};
    const auto ys = enlarge ? Axis(height, factor) : std::vector<Cubic>{};
    gray.create(height, width, CV_8UC1);
    const int step = enlarge ? 96 : (width > 2000 ? 16 : 32);
    const int limit = enlarge ? height : source.rows;
    const auto participants = (std::min)({4u, (std::max)(1u, std::thread::hardware_concurrency()),
                                           unsigned((limit + step - 1) / step)});
    std::array<Scratch, 4> buffers;
    for (unsigned i = 0; i < participants; ++i) {
        if (enlarge) {
            buffers[i].horizontal.create(4, width * source.channels(), CV_32S);
            buffers[i].color.create(8, width, source.type());
        } else if (factor < 1) {
            buffers[i].color.create(step * 3 / 4, width, source.type());
        }
    }
    std::atomic<int> next{0};
    workers.Run(participants, [&](unsigned id) {
        for (;;) {
            const int first = next.fetch_add(step, std::memory_order_relaxed);
            if (first >= limit) return;
            const int last = (std::min)(first + step, limit);
            if (enlarge) {
                Enlarge(source, gray, first, last, buffers[id], xs, ys, code);
            } else if (factor == 1) {
                cv::cvtColor(source.rowRange(first, last), gray.rowRange(first, last), code);
            } else {
                // Multiples of eight preserve both 3/4 pixel phase and
                // round-to-even output height, including the last strip.
                const int top = first * 3 / 4, bottom = cvRound(last * factor);
                auto color = buffers[id].color.rowRange(0, bottom - top);
                cv::resize(source.rowRange(first, last), color, {}, factor, factor, cv::INTER_AREA);
                cv::cvtColor(color, gray.rowRange(top, bottom), code);
            }
        }
    });
    return true;
#else
    return false;
#endif
}
} // namespace ViewportQueryImage
