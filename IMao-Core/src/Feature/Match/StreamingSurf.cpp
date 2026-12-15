/* Original code has been submitted by Liu Liu. Here is the copyright.
----------------------------------------------------------------------------------
 * An OpenCV Implementation of SURF
 * Further Information Refer to "SURF: Speed-Up Robust Feature"
 * Author: Liu Liu
 * liuliu.1987+opencv@gmail.com
 *
 * There are still serveral lacks for this experimental implementation:
 * 1.The interpolation of sub-pixel mentioned in article was not implemented yet;
 * 2.A comparison with original libSurf.so shows that the hessian detector is not a 100% match to their implementation;
 * 3.Due to above reasons, I recommanded the original one for study and reuse;
 *
 * However, the speed of this implementation is something comparable to original one.
 *
 * Copyright© 2008, Liu Liu All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or
 * without modification, are permitted provided that the following
 * conditions are met:
 *  Redistributions of source code must retain the above
 *  copyright notice, this list of conditions and the following
 *  disclaimer.
 *  Redistributions in binary form must reproduce the above
 *  copyright notice, this list of conditions and the following
 *  disclaimer in the documentation and/or other materials
 *  provided with the distribution.
 *  The name of Contributor may not be used to endorse or
 *  promote products derived from this software without
 *  specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND
 * CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
 * INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE CONTRIBUTORS BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA,
 * OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR
 * TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT
 * OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
 * OF SUCH DAMAGE.
 */

// Derived from OpenCV-contrib 4.11.0 surf.cpp (Hessian detection and descriptors).
// Preserve all filters, maxima/interpolation arithmetic and sort order. Keep
// row bands of three adjacent layers; parallelize independent bands.
#include "StreamingSurf.h"
#include "ExactDescriptorMatcher.h"
#include "ViewportWorkerPool.h"
#include <chrono>
#include <opencv2/imgproc.hpp>
#include <opencv2/xfeatures2d.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif
namespace {
using namespace cv;
static const int SURF_HAAR_SIZE0 = 9;

// Wavelet size increment between layers. This should be an even number,
// such that the wavelet sizes in an octave are either all even or all odd.
// This ensures that when looking for the neighbours of a sample, the layers
// above and below are aligned correctly.
static const int SURF_HAAR_SIZE_INC = 6;


struct SurfHF
{
    int p0, p1, p2, p3;
    float w;

    SurfHF(): p0(0), p1(0), p2(0), p3(0), w(0) {}
};

inline float calcHaarPattern( const int* origin, const SurfHF* f, int n )
{
    double d = 0;
    for( int k = 0; k < n; k++ )
        d += (origin[f[k].p0] + origin[f[k].p3] - origin[f[k].p1] - origin[f[k].p2])*f[k].w;
    return (float)d;
}

#if defined(_M_X64) || defined(__SSE2__)
// Four adjacent samples share the same rectangle offsets.
// Keep the scalar contract: integer rectangle, float weight, double sum,
// then exactly one conversion back to float for each Hessian component.
template<int Step, int N>
inline __m128 calcHaarPattern4(const int* origin, const SurfHF (&pattern)[N])
{
    __m128d low = _mm_setzero_pd(), high = _mm_setzero_pd();
    const auto load = [origin](int offset) {
        const auto* p = reinterpret_cast<const __m128i*>(origin + offset);
        const auto lo = _mm_loadu_si128(p);
        if constexpr (Step == 1) return lo;
        // Octave two uses columns 0, 2, 4, 6 of each eight-column block.
        const auto hi = _mm_loadu_si128(p + 1);
        return _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(lo), _mm_castsi128_ps(hi),
            _MM_SHUFFLE(2, 0, 2, 0)));
    };
    for (const auto& f : pattern) {
        const auto ends = _mm_add_epi32(load(f.p0), load(f.p3));
        const auto rect = _mm_sub_epi32(_mm_sub_epi32(ends, load(f.p1)), load(f.p2));
        const auto term = _mm_mul_ps(_mm_cvtepi32_ps(rect), _mm_set1_ps(f.w));
        low = _mm_add_pd(low, _mm_cvtps_pd(term));
        high = _mm_add_pd(high, _mm_cvtps_pd(_mm_movehl_ps(term, term)));
    }
    return _mm_movelh_ps(_mm_cvtpd_ps(low), _mm_cvtpd_ps(high));
}
#endif

static void
resizeHaarPattern( const int src[][5], SurfHF* dst, int n, int oldSize, int newSize, int widthStep )
{
    float ratio = (float)newSize/oldSize;
    for( int k = 0; k < n; k++ )
    {
        int dx1 = cvRound( ratio*src[k][0] );
        int dy1 = cvRound( ratio*src[k][1] );
        int dx2 = cvRound( ratio*src[k][2] );
        int dy2 = cvRound( ratio*src[k][3] );
        dst[k].p0 = dy1*widthStep + dx1;
        dst[k].p1 = dy2*widthStep + dx1;
        dst[k].p2 = dy1*widthStep + dx2;
        dst[k].p3 = dy2*widthStep + dx2;
        dst[k].w = src[k][4]/((float)(dx2-dx1)*(dy2-dy1));
    }
}

/*
 * Calculate the determinant and trace sign of the Hessian for a layer of the
 * scale-space pyramid
 */
static void calcLayerDetAndTraceSign( const Mat& sum, int size, int sampleStep,
                                  Mat& det, Mat& trace, int firstRow )
{
    const int NX=3, NY=3, NXY=4;
    const int dx_s[NX][5] = { {0, 2, 3, 7, 1}, {3, 2, 6, 7, -2}, {6, 2, 9, 7, 1} };
    const int dy_s[NY][5] = { {2, 0, 7, 3, 1}, {2, 3, 7, 6, -2}, {2, 6, 7, 9, 1} };
    const int dxy_s[NXY][5] = { {1, 1, 4, 4, 1}, {5, 1, 8, 4, -1}, {1, 5, 4, 8, -1}, {5, 5, 8, 8, 1} };

    SurfHF Dx[NX], Dy[NY], Dxy[NXY];

    if( size > sum.rows-1 || size > sum.cols-1 )
       return;

    resizeHaarPattern( dx_s , Dx , NX , 9, size, sum.cols );
    resizeHaarPattern( dy_s , Dy , NY , 9, size, sum.cols );
    resizeHaarPattern( dxy_s, Dxy, NXY, 9, size, sum.cols );

    /* The integral image 'sum' is one pixel bigger than the source image */
    int samples_i = 1+(sum.rows-1-size)/sampleStep;
    int samples_j = 1+(sum.cols-1-size)/sampleStep;

    /* Ignore pixels where some of the kernel is outside the image */
    int margin = (size/2)/sampleStep;

    const int begin = std::max(0, firstRow - margin);
    const int end = std::min(samples_i, firstRow + det.rows - margin);
    if (begin >= end) return;
    for (int i = begin; i < end; ++i)
    {
        const int* sum_ptr = sum.ptr<int>(i*sampleStep);
        float* det_ptr = &det.at<float>(i+margin-firstRow, margin);
        schar* trace_ptr = &trace.at<schar>(i+margin-firstRow, margin);
        int j = 0;
#if defined(_M_X64) || defined(__SSE2__)
        const auto processFour = [&]<int Step>() {
            // With stride two, the last load also reads column 7. Require a
            // fifth valid sample so even the rightmost Haar corner is safe.
            const int limit = samples_j - (Step - 1);
            for (; j + 4 <= limit; j += 4, sum_ptr += 4 * Step) {
                const auto dx = calcHaarPattern4<Step>(sum_ptr, Dx);
                const auto dy = calcHaarPattern4<Step>(sum_ptr, Dy);
                const auto dxy = calcHaarPattern4<Step>(sum_ptr, Dxy);
                const auto penalty = _mm_mul_ps(_mm_mul_ps(_mm_set1_ps(0.81f), dxy), dxy);
                _mm_storeu_ps(det_ptr + j, _mm_sub_ps(_mm_mul_ps(dx, dy), penalty));
                const auto value = _mm_add_ps(dx, dy);
                const auto zero = _mm_setzero_ps();
                // True comparisons are -1. Negative mask minus positive mask
                // yields the same signed class_id as the scalar path.
                const auto signs = _mm_sub_epi32(_mm_castps_si128(_mm_cmplt_ps(value, zero)),
                                                _mm_castps_si128(_mm_cmpgt_ps(value, zero)));
                const auto words = _mm_packs_epi32(signs, signs);
                const int bytes = _mm_cvtsi128_si32(_mm_packs_epi16(words, words));
                std::memcpy(trace_ptr + j, &bytes, sizeof(bytes));
            }
        };
        if (sampleStep == 1) processFour.operator()<1>();
        if (sampleStep == 2) processFour.operator()<2>();
#endif
        for( ; j < samples_j; j++ )
        {
            float dx  = calcHaarPattern( sum_ptr, Dx , 3 );
            float dy  = calcHaarPattern( sum_ptr, Dy , 3 );
            float dxy = calcHaarPattern( sum_ptr, Dxy, 4 );
            sum_ptr += sampleStep;
            det_ptr[j] = dx*dy - 0.81f*dxy*dxy;
            // Only the Laplacian sign is used by maxima/class_id. Evaluate the
            // same float sum before encoding; +/-0 and NaN still map to zero.
            const float traceValue = dx + dy;
            trace_ptr[j] = static_cast<schar>((traceValue > 0) - (traceValue < 0));
        }
    }
}


/*
 * Maxima location interpolation as described in "Invariant Features from
 * Interest Point Groups" by Matthew Brown and David Lowe. This is performed by
 * fitting a 3D quadratic to a set of neighbouring samples.
 *
 * The gradient vector and Hessian matrix at the initial keypoint location are
 * approximated using central differences. The linear system Ax = b is then
 * solved, where A is the Hessian, b is the negative gradient, and x is the
 * offset of the interpolated maxima coordinates from the initial estimate.
 * This is equivalent to an iteration of Netwon's optimisation algorithm.
 *
 * N9 contains the samples in the 3x3x3 neighbourhood of the maxima
 * dx is the sampling step in x
 * dy is the sampling step in y
 * ds is the sampling step in size
 * point contains the keypoint coordinates and scale to be modified
 *
 * Return value is 1 if interpolation was successful, 0 on failure.
 */
static int
interpolateKeypoint( float N9[3][9], int dx, int dy, int ds, KeyPoint& kpt )
{
    Vec3f b(-(N9[1][5]-N9[1][3])/2,  // Negative 1st deriv with respect to x
            -(N9[1][7]-N9[1][1])/2,  // Negative 1st deriv with respect to y
            -(N9[2][4]-N9[0][4])/2); // Negative 1st deriv with respect to s

    Matx33f A(
        N9[1][3]-2*N9[1][4]+N9[1][5],            // 2nd deriv x, x
        (N9[1][8]-N9[1][6]-N9[1][2]+N9[1][0])/4, // 2nd deriv x, y
        (N9[2][5]-N9[2][3]-N9[0][5]+N9[0][3])/4, // 2nd deriv x, s
        (N9[1][8]-N9[1][6]-N9[1][2]+N9[1][0])/4, // 2nd deriv x, y
        N9[1][1]-2*N9[1][4]+N9[1][7],            // 2nd deriv y, y
        (N9[2][7]-N9[2][1]-N9[0][7]+N9[0][1])/4, // 2nd deriv y, s
        (N9[2][5]-N9[2][3]-N9[0][5]+N9[0][3])/4, // 2nd deriv x, s
        (N9[2][7]-N9[2][1]-N9[0][7]+N9[0][1])/4, // 2nd deriv y, s
        N9[0][4]-2*N9[1][4]+N9[2][4]);           // 2nd deriv s, s

    Vec3f x = A.solve(b, DECOMP_LU);

    bool ok = (x[0] != 0 || x[1] != 0 || x[2] != 0) &&
        std::abs(x[0]) <= 1 && std::abs(x[1]) <= 1 && std::abs(x[2]) <= 1;

    if( ok )
    {
        kpt.pt.x += x[0]*dx;
        kpt.pt.y += x[1]*dy;
        kpt.size = (float)cvRound( kpt.size + x[2]*ds );
    }
    return ok;
}

// Only the layer-local maxima routine is retained from the original invoker.
struct SURFFindInvoker {
    static void findMaximaInLayer(Size image, const Mat& mask_sum,
        const std::vector<Mat>& dets, const std::vector<Mat>& traces,
        const std::vector<int>& sizes, std::vector<KeyPoint>& keypoints,
        int octave, int layer, float hessianThreshold, int sampleStep, Range band, int firstRow);
};


/*
 * Find the maxima in the determinant of the Hessian in a layer of the
 * scale-space pyramid
 */
void SURFFindInvoker::findMaximaInLayer( Size image, const Mat& mask_sum,
                   const std::vector<Mat>& dets, const std::vector<Mat>& traces,
                   const std::vector<int>& sizes, std::vector<KeyPoint>& keypoints,
                   int octave, int layer, float hessianThreshold, int sampleStep, Range band, int firstRow )
{
    // Wavelet Data
    const int NM=1;
    const int dm[NM][5] = { {0, 0, 9, 9, 1} };
    SurfHF Dm;

    int size = sizes[layer];

    // Neighbourhood margins and keypoints are in full-image coordinates.
    int layer_rows = image.height/sampleStep;
    int layer_cols = image.width/sampleStep;

    // Ignore pixels without a 3x3x3 neighbourhood in the layer above
    int margin = (sizes[layer+1]/2)/sampleStep+1;

    if( !mask_sum.empty() )
       resizeHaarPattern( dm, &Dm, NM, 9, size, mask_sum.cols );

    int step = (int)(dets[layer].step/dets[layer].elemSize());

    if (layer_rows <= 2*margin || layer_cols <= 2*margin) return;
    const Range interior(std::max(band.start, margin), std::min(band.end, layer_rows-margin));
    if (interior.start >= interior.end) return;
    for (int i = interior.start; i < interior.end; ++i)
    {
        const float* det_ptr = dets[layer].ptr<float>(i-firstRow);
        const schar* trace_ptr = traces[layer].ptr<schar>(i-firstRow);
        for( int j = margin; j < layer_cols-margin; j++ )
        {
            float val0 = det_ptr[j];
            // Reject horizontal non-maxima before materializing 27 samples.
            if (val0 > hessianThreshold && val0 > det_ptr[j-1] && val0 > det_ptr[j+1])
            {
                /* Coordinates for the start of the wavelet in the sum image. There
                   is some integer division involved, so don't try to simplify this
                   (cancel out sampleStep) without checking the result is the same */
                int sum_i = sampleStep*(i-(size/2)/sampleStep);
                int sum_j = sampleStep*(j-(size/2)/sampleStep);

                /* The 3x3x3 neighbouring samples around the maxima.
                   The maxima is included at N9[1][4] */

                const float *det1 = &dets[layer-1].at<float>(i-firstRow, j);
                const float *det2 = &dets[layer].at<float>(i-firstRow, j);
                const float *det3 = &dets[layer+1].at<float>(i-firstRow, j);
                float N9[3][9] = { { det1[-step-1], det1[-step], det1[-step+1],
                                     det1[-1]  , det1[0] , det1[1],
                                     det1[step-1] , det1[step] , det1[step+1]  },
                                   { det2[-step-1], det2[-step], det2[-step+1],
                                     det2[-1]  , det2[0] , det2[1],
                                     det2[step-1] , det2[step] , det2[step+1]  },
                                   { det3[-step-1], det3[-step], det3[-step+1],
                                     det3[-1]  , det3[0] , det3[1],
                                     det3[step-1] , det3[step] , det3[step+1]  } };

                /* Check the mask - why not just check the mask at the center of the wavelet? */
                if( !mask_sum.empty() )
                {
                    const int* mask_ptr = &mask_sum.at<int>(sum_i, sum_j);
                    float mval = calcHaarPattern( mask_ptr, &Dm, 1 );
                    if( mval < 0.5 )
                        continue;
                }

                /* Non-maxima suppression. val0 is at N9[1][4]*/
                if( val0 > N9[0][0] && val0 > N9[0][1] && val0 > N9[0][2] &&
                    val0 > N9[0][3] && val0 > N9[0][4] && val0 > N9[0][5] &&
                    val0 > N9[0][6] && val0 > N9[0][7] && val0 > N9[0][8] &&
                    val0 > N9[1][0] && val0 > N9[1][1] && val0 > N9[1][2] &&
                    val0 > N9[1][6] && val0 > N9[1][7] && val0 > N9[1][8] &&
                    val0 > N9[2][0] && val0 > N9[2][1] && val0 > N9[2][2] &&
                    val0 > N9[2][3] && val0 > N9[2][4] && val0 > N9[2][5] &&
                    val0 > N9[2][6] && val0 > N9[2][7] && val0 > N9[2][8] )
                {
                    /* Calculate the wavelet center coordinates for the maxima */
                    float center_i = sum_i + (size-1)*0.5f;
                    float center_j = sum_j + (size-1)*0.5f;

                    KeyPoint kpt( center_j, center_i, (float)sizes[layer],
                                  -1, val0, octave, trace_ptr[j] );

                    /* Interpolate maxima location within the 3x3x3 neighbourhood  */
                    int ds = size - sizes[layer-1];
                    int interp_ok = interpolateKeypoint( N9, sampleStep, sampleStep, ds, kpt );

                    /* Sometimes the interpolation step gives a negative size etc. */
                    if( interp_ok  )
                    {
                        /*printf( "KeyPoint %f %f %d\n", point.pt.x, point.pt.y, point.size );*/
                        keypoints.push_back(kpt);
                    }
                }
            }
        }
    }
}

struct KeypointGreater
{
    inline bool operator()(const KeyPoint& kp1, const KeyPoint& kp2) const
    {
        if(kp1.response > kp2.response) return true;
        if(kp1.response < kp2.response) return false;
        if(kp1.size > kp2.size) return true;
        if(kp1.size < kp2.size) return false;
        if(kp1.octave > kp2.octave) return true;
        if(kp1.octave < kp2.octave) return false;
        if(kp1.pt.y < kp2.pt.y) return false;
        if(kp1.pt.y > kp2.pt.y) return true;
        return kp1.pt.x < kp2.pt.x;
    }
};

static const float SURF_DESC_SIGMA = 3.3f;

#if defined(_M_X64) || defined(__SSE2__)
// Upright SURF rotates a square 90 degrees clockwise before INTER_AREA.
// Reduce bottom-to-top first, then left-to-right, preserving the order of
// both floating-point sums. Eight independent columns share each row load.
// The integer-ratio and border paths stay with OpenCV.
struct UprightArea {
    static constexpr int side = 21, maxWindow = 512;
    struct Span { int first, offset, count; };
    Span span[side];
    std::vector<float> weights;

    explicit UprightArea(int width) {
        // Same cell boundaries, reciprocal and edge tolerance as OpenCV 4.11
        // computeResizeAreaTab. A square uses the same weights on both axes.
        const double scale = 1.0 / (double(side) / width);
        weights.reserve(width + side);
        for (int dst = 0; dst < side; ++dst) {
            const double left = dst * scale, right = left + scale;
            const double cell = std::min(scale, width - left);
            const int end = std::min(cvFloor(right), width - 1);
            const int begin = std::min(cvCeil(left), end);
            const bool partial = begin - left > 1e-3;
            const int offset = static_cast<int>(weights.size());
            if (partial) weights.push_back(float((begin - left) / cell));
            for (int i = begin; i < end; ++i) weights.push_back(float(1.0 / cell));
            if (right - end > 1e-3)
                weights.push_back(float(std::min({right - end, 1.0, cell}) / cell));
            span[dst] = {begin - int(partial), offset, static_cast<int>(weights.size()) - offset};
        }
    }

    void sample(const Mat& image, int x, int bottom, int width, uchar (&patch)[side][side]) const {
        float line[maxWindow];
        const auto zero = _mm_setzero_si128();
        for (int col = 0; col < side; ++col) {
            const Span vertical = span[col];
            const auto* first = image.ptr<uchar>(bottom - vertical.first) + x;
            const auto* alpha = weights.data() + vertical.offset;
            for (int pos = 0; pos < width; pos += 8) {
                // Overlap the last vector to keep all reads within this ROI.
                const int at = std::min(pos, width - 8);
                __m128 lo = _mm_setzero_ps(), hi = _mm_setzero_ps();
                for (int k = 0; k < vertical.count; ++k) {
                    const auto* p = first + at - k * image.step[0];
                    const auto bytes = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(p));
                    const auto words = _mm_unpacklo_epi8(bytes, zero);
                    const auto weight = _mm_set1_ps(alpha[k]);
                    const auto a = _mm_cvtepi32_ps(_mm_unpacklo_epi16(words, zero));
                    const auto b = _mm_cvtepi32_ps(_mm_unpackhi_epi16(words, zero));
                    lo = _mm_add_ps(lo, _mm_mul_ps(a, weight));
                    hi = _mm_add_ps(hi, _mm_mul_ps(b, weight));
                }
                _mm_storeu_ps(line + at, lo);
                _mm_storeu_ps(line + at + 4, hi);
            }
            for (int row = 0; row < side; ++row) {
                const Span horizontal = span[row];
                float sum = 0;
                for (int k = 0; k < horizontal.count; ++k)
                    sum += line[horizontal.first + k] * weights[horizontal.offset + k];
                patch[row][col] = saturate_cast<uchar>(sum);
            }
        }
    }
};
#endif

// This viewport extractor always uses upright SURF. The descriptor reads
// grayscale pixels only, so the detector can release the integral first.
struct SURFInvoker : ParallelLoopBody
{
    enum { PATCH_SZ = 20 };

    SURFInvoker(const Mat& image, std::vector<KeyPoint>& points, Mat& output)
        : img(&image), keypoints(&points), descriptors(&output), DW(PATCH_SZ*PATCH_SZ)
    {
        /* Gaussian used to weight descriptor samples */
        Mat G_desc = getGaussianKernel( PATCH_SZ, SURF_DESC_SIGMA, CV_32F );
        for( int i = 0; i < PATCH_SZ; i++ )
        {
            for( int j = 0; j < PATCH_SZ; j++ )
                DW[i*PATCH_SZ+j] = G_desc.at<float>(i,0) * G_desc.at<float>(j,0);
        }
#if defined(_M_X64) || defined(__SSE2__)
        // Build once per distinct window in this image, before workers start.
        for (const auto& point : points) {
            const int n = int((PATCH_SZ + 1) * (point.size * 1.2f / 9.0f));
            if (n > UprightArea::side && n <= UprightArea::maxWindow && n % UprightArea::side && !areas[n])
                areas[n] = std::make_unique<UprightArea>(n);
        }
#endif
    }

    void operator()(const Range& range) const CV_OVERRIDE
    {
        uchar PATCH[PATCH_SZ+1][PATCH_SZ+1];
        float DX[PATCH_SZ][PATCH_SZ], DY[PATCH_SZ][PATCH_SZ];
        Mat _patch(PATCH_SZ+1, PATCH_SZ+1, CV_8U, PATCH);

        int dsize = extended ? 128 : 64;

        int k, k1 = range.start, k2 = range.end;
        cv::AutoBuffer<uchar> winbuf;

        for( k = k1; k < k2; k++ )
        {
            int i, j, kk;
            float* vec;
            KeyPoint& kp = (*keypoints)[k];
            float size = kp.size;
            Point2f center = kp.pt;
            /* The sampling intervals and wavelet sized for selecting an orientation
             and building the keypoint descriptor are defined relative to 's' */
            float s = size*1.2f/9.0f;
            /* To find the dominant orientation, the gradients in x and y are
             sampled in a circle of radius 6s using wavelets of size 4s.
             We ensure the gradient wavelet size is even to ensure the
             wavelet pattern is balanced and symmetric around its center */
            int grad_wav_size = 2*cvRound( 2*s );
            if( img->rows + 1 < grad_wav_size || img->cols + 1 < grad_wav_size )
            {
                /* when grad_wav_size is too big,
                 * the sampling of gradient will be meaningless
                 * mark keypoint for deletion. */
                kp.size = -1;
                continue;
            }

            kp.angle = 270.f;
            if( !descriptors || !descriptors->data )
                continue;

            /* Extract a window of pixels around the keypoint of size 20s */
            int win_size = (int)((PATCH_SZ+1)*s);
            const float win_offset = -(float)(win_size-1)/2;
            const int start_x = cvRound(center.x + win_offset);
            const int start_y = cvRound(center.y - win_offset);
            const int top = start_y - win_size + 1;
            const bool inside = start_x >= 0 && start_x <= img->cols - win_size && top >= 0 && start_y < img->rows;
#if defined(_M_X64) || defined(__SSE2__)
            if (inside && win_size <= UprightArea::maxWindow && areas[win_size])
                areas[win_size]->sample(*img, start_x, start_y, win_size, PATCH);
            else
#endif
            {
                const auto needed = size_t(win_size) * win_size;
                if (needed > winbuf.size()) winbuf.allocate(needed);
                Mat win(win_size, win_size, CV_8U, winbuf.data());
                if (inside)
                {
                    rotate((*img)(Rect(start_x, top, win_size, win_size)), win, ROTATE_90_CLOCKWISE);
                }
                else
                {
                    for (j = 0; j < win_size; ++j) {
                        const auto* row = img->ptr<uchar>(std::clamp(start_y - j, 0, img->rows - 1));
                        for (i = 0; i < win_size; ++i)
                            win.data[i * win_size + j] = row[std::clamp(start_x + i, 0, img->cols - 1)];
                    }
                }
                resize(win, _patch, _patch.size(), 0, 0, INTER_AREA);
            }

            // Calculate gradients in x and y with wavelets of size 2s
            for( i = 0; i < PATCH_SZ; i++ )
                for( j = 0; j < PATCH_SZ; j++ )
                {
                    float dw = DW[i*PATCH_SZ + j];
                    float vx = (PATCH[i][j+1] - PATCH[i][j] + PATCH[i+1][j+1] - PATCH[i+1][j])*dw;
                    float vy = (PATCH[i+1][j] - PATCH[i][j] + PATCH[i+1][j+1] - PATCH[i][j+1])*dw;
                    DX[i][j] = vx;
                    DY[i][j] = vy;
                }

            // Construct the descriptor
            vec = descriptors->ptr<float>(k);
            for( kk = 0; kk < dsize; kk++ )
                vec[kk] = 0;
            double square_mag = 0;
            if( extended )
            {
                // 128-bin descriptor
                for( i = 0; i < 4; i++ )
                    for( j = 0; j < 4; j++ )
                    {
#if defined(_M_X64) || defined(__SSE2__)
                        // Each lane follows the original 25 samples in order.
                        // The other gradient's sign selects the pair of bins.
                        __m128 positive = _mm_setzero_ps(), negative = _mm_setzero_ps();
                        const auto signs = _mm_setr_ps(0.f, -0.f, 0.f, -0.f);
#endif
                        for(int y = i*5; y < i*5+5; y++ )
                        {
                            for(int x = j*5; x < j*5+5; x++ )
                            {
                                float tx = DX[y][x], ty = DY[y][x];
#if defined(_M_X64) || defined(__SSE2__)
                                const auto xy = _mm_setr_ps(tx, tx, ty, ty);
                                const auto bins = _mm_andnot_ps(signs, xy);
                                const auto yx = _mm_shuffle_ps(xy, xy, _MM_SHUFFLE(1, 0, 3, 2));
                                const auto mask = _mm_cmpge_ps(yx, _mm_setzero_ps());
                                positive = _mm_add_ps(positive, _mm_and_ps(mask, bins));
                                negative = _mm_add_ps(negative, _mm_andnot_ps(mask, bins));
#else
                                if( ty >= 0 )
                                {
                                    vec[0] += tx;
                                    vec[1] += (float)fabs(tx);
                                } else {
                                    vec[2] += tx;
                                    vec[3] += (float)fabs(tx);
                                }
                                if ( tx >= 0 )
                                {
                                    vec[4] += ty;
                                    vec[5] += (float)fabs(ty);
                                } else {
                                    vec[6] += ty;
                                    vec[7] += (float)fabs(ty);
                                }
#endif
                            }
                        }
#if defined(_M_X64) || defined(__SSE2__)
                        _mm_storeu_ps(vec, _mm_movelh_ps(positive, negative));
                        _mm_storeu_ps(vec + 4, _mm_movehl_ps(negative, positive));
#endif
                        for( kk = 0; kk < 8; kk++ )
                            square_mag += vec[kk]*vec[kk];
                        vec += 8;
                    }
            }
            else
            {
                // 64-bin descriptor
                for( i = 0; i < 4; i++ )
                    for( j = 0; j < 4; j++ )
                    {
                        for(int y = i*5; y < i*5+5; y++ )
                        {
                            for(int x = j*5; x < j*5+5; x++ )
                            {
                                float tx = DX[y][x], ty = DY[y][x];
                                vec[0] += tx; vec[1] += ty;
                                vec[2] += (float)fabs(tx); vec[3] += (float)fabs(ty);
                            }
                        }
                        for( kk = 0; kk < 4; kk++ )
                            square_mag += vec[kk]*vec[kk];
                        vec+=4;
                    }
            }

            // unit vector is essential for contrast invariance
            vec = descriptors->ptr<float>(k);
            float scale = (float)(1./(std::sqrt(square_mag) + FLT_EPSILON));
            for( kk = 0; kk < dsize; kk++ )
                vec[kk] *= scale;
        }
    }

    // Parameters
    const Mat* img;
    std::vector<KeyPoint>* keypoints;
    Mat* descriptors;
    static constexpr bool extended = true;
    std::vector<float> DW;
#if defined(_M_X64) || defined(__SSE2__)
    std::array<std::unique_ptr<UprightArea>, UprightArea::maxWindow + 1> areas;
#endif
};


// Avoid launching another OpenCV parallel region for every layer in every
// band. A strip uses the caller and at most three helpers.
static unsigned ViewportWorkers(unsigned chunks) {
    return std::min({4u, std::max(1u, std::thread::hardware_concurrency()), chunks});
}

template<class Process>
static void RunViewportChunks(ViewportWorkerPool& workers, int chunks, unsigned workerCount,
    const std::function<bool()>& interrupted, Process process) {
    std::atomic<int> next{0};
    std::atomic<bool> stopped{false};
    std::mutex callbackMutex;
    std::exception_ptr failure;
    const auto work = [&](unsigned worker) {
        try {
            while (!stopped.load(std::memory_order_relaxed)) {
                const int chunk = next.fetch_add(1, std::memory_order_relaxed);
                if (chunk >= chunks) break;
#ifdef IMAO_TEST_SURF_CHUNK_CLAIM
                // A second participant must be able to reach this point while
                // the first is waiting, before either takes the callback mutex.
                if (workerCount > 1 && chunks > 1 && workers.onChunkClaim)
                    workers.onChunkClaim(chunk);
#endif
                {
                    // Callbacks remain serialized; pixel work holds no mutex.
                    std::scoped_lock lock(callbackMutex);
                    if (stopped.load(std::memory_order_relaxed)) break;
                    if (interrupted && interrupted()) throw SearchInterrupted{};
                }
                process(worker, chunk);
            }
        } catch (...) {
            stopped.store(true, std::memory_order_relaxed);
            std::scoped_lock lock(callbackMutex);
            if (!failure) failure = std::current_exception();
        }
    };
    workers.Run(workerCount, work);
    if (failure) std::rethrow_exception(failure);
}

static void DetectViewportSurf(ViewportWorkerPool& workers, const Mat& gray, std::vector<KeyPoint>& points,
    const std::function<bool()>& interrupted, ViewportSurfStatistics* statistics) {
    // Each band needs one neighbouring row on either side to find 3x3x3
    // maxima. Emit only interior rows. All Haar offsets stay image-relative.
    constexpr int bandHeight = 32;
    const int height = gray.rows, width = gray.cols;
    const int bufferRows = std::min(height, bandHeight + 2);
    const unsigned workerCount = ViewportWorkers(height / bufferRows);
    // One rolling integral. Finish all octaves in a strip before recycling
    // rows. A 33*8 kernel, one adjacent sample and rounding to a multiple
    // of 8 require 144 pixels on either side of the strip.
    constexpr int stripHeight = 512, halo = 144;
    static_assert(stripHeight % (bandHeight * 8) == 0 && halo % 8 == 0);
    static_assert(halo >= (SURF_HAAR_SIZE0 + 4 * SURF_HAAR_SIZE_INC) * 4 + 8);
    const int capacity = std::min(height, stripHeight + 2 * halo);
    Mat integralRows(capacity + 1, width + 1, CV_32S);
    Mat carry;
    if (capacity < height) carry.create(1, width + 1, CV_32S);

    struct Layers {
        std::vector<Mat> dets = std::vector<Mat>(3);
        std::vector<Mat> traces = std::vector<Mat>(3);
        std::vector<int> sizes = std::vector<int>(3);
        std::vector<KeyPoint> found;
    };
    std::vector<Layers> buffers(workerCount);
    std::mutex merge;
    size_t held = (integralRows.total() + carry.total()) * sizeof(int);
    for (auto& layers : buffers) {
        for (auto& m : layers.dets) { m.create(bufferRows, width, CV_32F); held += m.total() * m.elemSize(); }
        for (auto& m : layers.traces) { m.create(bufferRows, width, CV_8S); held += m.total() * m.elemSize(); }
    }
    if (statistics) {
        statistics->detectorWorkers = workerCount;
        statistics->detectorScratchBytes = held;
    }

    struct Band { int octave; Range rows; };
    std::vector<Band> bands;
    int previousTop = 0, filled = 0;
    const int stride = capacity == height ? height : stripHeight;
    for (int y = 0; y < height; y += stride) {
        const int top = std::max(0, y - halo);
        const int bottom = std::min(height, y + stride + halo);
        Mat sum = integralRows.rowRange(0, bottom - top + 1);
        if (y == 0) {
            integral(gray.rowRange(0, bottom), sum, CV_32S);
        } else {
            // Keep the shared prefix rows. OpenCV starts each extension at
            // zero, so add back its original first row, modulo 2^32.
            const int overlap = filled - top;
            std::memmove(sum.data, integralRows.ptr(top - previousTop),
                (overlap + 1) * sum.step[0]);
            if (bottom > filled) {
                sum.row(overlap).copyTo(carry);
                Mat suffix = sum.rowRange(overlap, sum.rows);
                integral(gray.rowRange(filled, bottom), suffix, CV_32S);
                const auto* offset = carry.ptr<unsigned>();
                for (int r = 0; r < suffix.rows; ++r) {
                    auto* row = suffix.ptr<unsigned>(r);
                    for (int x = 0; x <= width; ++x) row[x] += offset[x];
                }
            }
        }
        previousTop = top;
        filled = bottom;
        bands.clear();
        for (int octave = 0; octave < 4; ++octave) {
            const int end = std::min(height, y + stride) >> octave;
            for (int row = y >> octave; row < end; row += bandHeight)
                bands.push_back({octave, Range(row, std::min(end, row + bandHeight))});
        }
        RunViewportChunks(workers, static_cast<int>(bands.size()), workerCount, interrupted, [&](unsigned worker, int chunk) {
            const auto& [octave, band] = bands[chunk];
            auto& [dets, traces, sizes, found] = buffers[worker];
            found.clear();
            const int step = 1 << octave;
            const int firstRow = std::max(0, band.start - 1);
            for (int layer = 0; layer < 5; ++layer) {
                const int slot = std::min(2, layer);
                if (layer >= 3) {
                    std::rotate(dets.begin(), dets.begin()+1, dets.end());
                    std::rotate(traces.begin(), traces.begin()+1, traces.end());
                    std::rotate(sizes.begin(), sizes.begin()+1, sizes.end());
                }
                sizes[slot] = (SURF_HAAR_SIZE0 + SURF_HAAR_SIZE_INC * layer) << octave;
                calcLayerDetAndTraceSign(sum, sizes[slot], step, dets[slot], traces[slot], firstRow - top / step);
                if (layer >= 2) {
                    SURFFindInvoker::findMaximaInLayer(gray.size(), Mat{}, dets, traces, sizes, found,
                        octave, 1, 100.f, step, band, firstRow);
                }
            }
            // One merge per non-empty band rather than a process-wide
            // lock per point. The full result is sorted after detection.
            if (!found.empty()) {
                std::scoped_lock lock(merge);
                points.insert(points.end(), found.begin(), found.end());
            }
        });
    }
}

static void DescribeViewportSurf(ViewportWorkerPool& workers, const Mat& gray, std::vector<KeyPoint>& points,
    Mat& descriptors, const std::function<bool()>& interrupted,
    ViewportSurfStatistics* statistics) {
    if (points.empty()) return;
    descriptors.create(static_cast<int>(points.size()), 128, CV_32F);
    const SURFInvoker describe(gray, points, descriptors);
    constexpr int chunkSize = 32;
    const int chunks = static_cast<int>((points.size() + chunkSize - 1) / chunkSize);
    const unsigned workerCount = ViewportWorkers(chunks);
    if (statistics) {
        statistics->descriptorWorkers = workerCount;
        for (const auto& point : points) {
            const int window = static_cast<int>(21 * (point.size*1.2f/9.0f));
            statistics->descriptorWindowPixels += static_cast<uint64_t>(window)*window;
            statistics->descriptorMaxWindow = std::max(statistics->descriptorMaxWindow, window);
        }
    }
    RunViewportChunks(workers, chunks, workerCount, interrupted, [&](unsigned, int chunk) {
        const int start = chunk * chunkSize;
        describe(Range(start, std::min(start+chunkSize, static_cast<int>(points.size()))));
    });
    // Same upstream deletion of unrepresentable scales, retaining row order.
    int retained=0;
    const int count=static_cast<int>(points.size());
    for (int i=0; i<count; ++i) if (points[i].size>0) {
        if (i>retained) {
            points[retained]=points[i];
            std::memcpy(descriptors.ptr(retained),descriptors.ptr(i),128*sizeof(float));
        }
        ++retained;
    }
    if (retained<count) {
        points.resize(retained);
        Mat kept=descriptors.rowRange(0,retained);
        kept.copyTo(descriptors);
    }
}

}
void PruneKeypointsGrid(std::vector<cv::KeyPoint>& points, cv::Size imageSize,
    int cols, int rows, int maxTotal) {
    if (maxTotal <= 0 || points.size() <= static_cast<std::size_t>(maxTotal) ||
        imageSize.width <= 0 || imageSize.height <= 0 || cols <= 0 || rows <= 0) return;
    const int cellCount = cols * rows;
    // 第一轮保底配额（每格取一半均额），保证全图四角均匀覆盖且高亮 UI 无法挤掉稀疏地形；
    // 第二轮把海面/空白网格未用完的名额按响应强度自动回填给有陆地的区域（如黑海岸孤岛），直至凑满 maxTotal。
    const int reservePerCell = (std::max)(1, maxTotal / (cellCount * 2));
    std::vector<int> counts(static_cast<std::size_t>(cellCount), 0);
    std::vector<std::uint8_t> selected(points.size(), 0);
    std::vector<cv::KeyPoint> kept;
    kept.reserve(static_cast<std::size_t>(maxTotal));

    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto& pt = points[i];
        const int cx = std::clamp(static_cast<int>(pt.pt.x * cols / imageSize.width), 0, cols - 1);
        const int cy = std::clamp(static_cast<int>(pt.pt.y * rows / imageSize.height), 0, rows - 1);
        const auto cell = static_cast<std::size_t>(cy * cols + cx);
        if (counts[cell] >= reservePerCell) continue;
        ++counts[cell];
        selected[i] = 1;
        kept.push_back(pt);
        if (kept.size() >= static_cast<std::size_t>(maxTotal)) break;
    }
    if (kept.size() < static_cast<std::size_t>(maxTotal)) {
        for (std::size_t i = 0; i < points.size() && kept.size() < static_cast<std::size_t>(maxTotal); ++i) {
            if (selected[i]) continue;
            kept.push_back(points[i]);
        }
    }
    points = std::move(kept);
}

void ExtractViewportSurf(const cv::Mat& gray, std::vector<cv::KeyPoint>& points,
    cv::Mat& descriptors, const std::function<bool()>& interrupted,
    ViewportSurfStatistics* statistics, int maxKeypoints, ViewportWorkerPool* workers) {
    std::optional<ViewportWorkerPool> local;
    auto& pool = workers ? *workers : local.emplace();
    const auto checkpoint = [&] { if (interrupted && interrupted()) throw SearchInterrupted{}; };
    CV_Assert(!gray.empty() && gray.type() == CV_8UC1);
    points.clear(); descriptors.release();
    if (statistics) *statistics = {};
    const auto started = std::chrono::steady_clock::now();
    std::vector<cv::KeyPoint> found;
    checkpoint();
    DetectViewportSurf(pool, gray, found, interrupted, statistics);
    checkpoint();
    std::sort(found.begin(),found.end(),KeypointGreater());
    // 贴合大地图 2:1 宽屏比例的 8×4 网格分桶 Top-K：稀疏图（点数 <= maxKeypoints）不触发裁剪。
    if (maxKeypoints > 0) PruneKeypointsGrid(found, gray.size(), 8, 4, maxKeypoints);
    const auto detected = std::chrono::steady_clock::now();
    cv::Mat computed;
    DescribeViewportSurf(pool,gray,found,computed,interrupted,statistics);
    checkpoint();
    if (statistics) {
        statistics->detectMilliseconds = std::chrono::duration<double,std::milli>(detected-started).count();
        statistics->describeMilliseconds = std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-detected).count();
    }
    points=std::move(found); descriptors=std::move(computed);
}
