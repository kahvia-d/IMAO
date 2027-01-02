#pragma once
#include "CoordinateFields.h"
#include <onnxruntime_c_api.h>
#include <opencv2/imgproc.hpp>
#include <stdexcept>

namespace CoordinateFields {

extern const unsigned char kModel[];
extern const std::size_t kModelSize;

// One detector per serialized reader. The host owns the ORT library, env
// and memory info. Release this session before releasing any of those.
class Session {
    const OrtApi* api = nullptr;
    OrtSession* session = nullptr;
    OrtValue *input = nullptr, *output = nullptr;
    static constexpr int kPlane = kHeight * kWidth;
    std::array<float, 3 * kPlane> tensor;
    Output logits;
    Line line;
    cv::Mat alternate, lowFrequency, verification, aligned, bgr, resized, smooth;
    cv::Mat gray, spread, grayMean, spreadMean;

    void MeasureContrast() {
        // Use a window that fits inside one digit advance. Dashes and
        // commas occupy different vertical bands. Never collect pixels
        // from the next character just because it has a stronger edge.
        for (int i = 0; i < line.count; ++i) {
            auto& g = line.glyphs[i];
            if (g.x < 6 || g.x > kWidth - 6) continue;
            const int cx = static_cast<int>(std::lround(g.x));
            const int top = g.symbol == '-' ? 9 : g.symbol == ',' ? 14 : 3;
            const int bottom = g.symbol == '-' ? 24 : g.symbol == ',' ? 31 : 29;
            int low = 255, high = 0, sum = 0, squares = 0;
            for (int y = top; y < bottom; ++y) {
                const auto* row = gray.ptr<unsigned char>(y);
                for (int x = cx - 6; x < cx + 6; ++x) {
                    const int v = row[x];
                    sum += v;
                    squares += v * v;
                    low = std::min(low, v);
                    high = std::max(high, v);
                }
            }
            const double n = 12. * (bottom - top);
            const double mean = sum / n;
            g.ObserveContrast(high - low, squares / n - mean * mean);
        }
    }

    bool Prepare(const cv::Mat& crop) {
        const cv::Mat strip = crop.colRange(0, StripWidth(crop.rows));
        cv::Mat color = strip;
        if (strip.channels() != 3) {
            cv::cvtColor(strip, bgr, strip.channels() == 4 ? cv::COLOR_BGRA2BGR : cv::COLOR_GRAY2BGR);
            color = bgr;
        }
        cv::resize(color, resized, {kWidth, kHeight}, 0, 0, cv::INTER_LINEAR);
        // When reducing the strip, damp single-pixel edges before the
        // local contrast subtraction. Preserve thin strokes on small HUDs.
        if (color.rows > kHeight) {
            cv::blur(resized, smooth, {3, 3}, {-1, -1}, cv::BORDER_REPLICATE);
            cv::addWeighted(resized, .88, smooth, .12, 0., resized);
        }
        cv::cvtColor(resized, gray, cv::COLOR_BGR2GRAY);
        spread.create(kHeight, kWidth, CV_8U);
        for (int y = 0; y < kHeight; ++y) {
            const auto* rgb = resized.ptr<cv::Vec3b>(y);
            auto* chroma = spread.ptr<unsigned char>(y);
            for (int x = 0; x < kWidth; ++x) {
                const auto& c = rgb[x];
                const auto extremes = std::minmax({c[0], c[1], c[2]});
                chroma[x] = static_cast<unsigned char>(extremes.second - extremes.first);
            }
        }
        cv::blur(gray, grayMean, {7, 7}, {-1, -1}, cv::BORDER_REPLICATE);
        cv::blur(spread, spreadMean, {7, 7}, {-1, -1}, cv::BORDER_REPLICATE);
        // The three input planes are local lightness detail, local chroma
        // detail and coarse lightness. Match the training quantization.
        int energy = 0, chroma = 0;
        const auto detail = [](int d) { return std::clamp(d, -63, 63) / 18.f; };
        for (int y = 0; y < kHeight; ++y) {
            const auto* light = gray.ptr<unsigned char>(y);
            const auto* bg = grayMean.ptr<unsigned char>(y);
            const auto* sat = spread.ptr<unsigned char>(y);
            const auto* avg = spreadMean.ptr<unsigned char>(y);
            for (int x = 0; x < kWidth; ++x) {
                const int i = y * kWidth + x;
                const int diff = light[x] - bg[x];
                tensor[i] = detail(diff);
                tensor[kPlane + i] = detail(sat[x] - avg[x]);
                tensor[2 * kPlane + i] = detail(light[x] / 4 - 28);
                if (x < 10 * kHeight) {
                    energy += diff * diff;
                    chroma += sat[x];
                }
            }
        }
        // Strong glyphs on a flat background are fine. When color evidence is
        // absent and edges are strong even outside the text, require a second
        // reading. The first 12 columns are inside the HUD's left padding.
        constexpr int area = 10 * kHeight * kHeight;
        if (energy <= 22 * 22 * area || chroma >= 3 * area) return false;
        cv::Scalar mean, deviation;
        cv::meanStdDev(gray.colRange(0, 12), mean, deviation);
        if (deviation[0] <= 12) return false;
        // In an already contrast-boosted monochrome strip, clipping can
        // turn textured padding into a vertical stroke. Scale the *unclipped*
        // lightness residual to 12 gray levels RMS before quantization.
        const float gain = 12.f * std::sqrt(static_cast<float>(area) / energy);
        for (int y = 0; y < kHeight; ++y) {
            const auto* light = gray.ptr<unsigned char>(y);
            const auto* bg = grayMean.ptr<unsigned char>(y);
            for (int x = 0; x < kWidth; ++x) {
                const float adjusted = gain * (light[x] - bg[x]);
                tensor[y * kWidth + x] = std::clamp(adjusted, -63.f, 63.f) / 18.f;
            }
        }
        return true;
    }

public:
    Session() = default;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() { Reset(); }

    void Reset() noexcept {
        if (!api) return;
        if (output) api->ReleaseValue(output);
        if (input) api->ReleaseValue(input);
        if (session) api->ReleaseSession(session);
        output = input = nullptr;
        session = nullptr;
        api = nullptr;
    }

    template<class Host>
    void Open(Host& host) {
        api = host.api;
        OrtSessionOptions* options = nullptr;
        host.Check(api->CreateSessionOptions(&options));
        try {
            host.Check(api->SetIntraOpNumThreads(options, 2));
            host.Check(api->SetInterOpNumThreads(options, 1));
            host.Check(api->SetSessionGraphOptimizationLevel(options, ORT_ENABLE_ALL));
            host.Check(api->AddSessionConfigEntry(options, "session.intra_op.allow_spinning", "0"));
            host.Check(api->CreateSessionFromArray(host.env, kModel, kModelSize, options, &session));
        } catch (...) {
            api->ReleaseSessionOptions(options);
            throw;
        }
        api->ReleaseSessionOptions(options);
        // Preallocated tensors also enforce the exported graph's type and shape.
        const int64_t src[] = {1, 3, kHeight, kWidth};
        const int64_t dst[] = {1, kChannels, kSteps};
        host.Check(api->CreateTensorWithDataAsOrtValue(host.memory, tensor.data(), sizeof(tensor), src, 4,
            ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input));
        host.Check(api->CreateTensorWithDataAsOrtValue(host.memory, logits.data(), sizeof(logits), dst, 3,
            ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &output));
    }

    template<class Host>
    Reading Read(Host& host, const cv::Mat& crop) {
        if (crop.rows < kMinHeight || crop.cols / kAspect < crop.rows) return {};
        const bool requireCheck = Prepare(crop);
        const char* inputName = "detail";
        const char* outputName = "glyphs";
        host.Check(api->Run(session, nullptr, &inputName, &input, 1, &outputName, 1, &output));
        if (!line.Detect(logits)) throw std::runtime_error("coordinate fields: non-finite model output");
        MeasureContrast();
        auto reading = Decode(line.Glyphs());
        if (reading.valid && requireCheck) reading.processed = reading.needsCheck = true;
        return reading;
    }

    // Retry only an existing, well located XY for which the independent
    // verifier abstained. Preserve a conflicting read as a veto. No
    // history or mirror-sign state changes until the final selection.
    template<class Host, class Verify>
    void VerifyReading(Host& host, const cv::Mat& crop, Reading& reading, Verify verify) {
        if (!reading.NeedsCheck()) return;
        const auto initial = reading;
        const bool disagreement = verify(crop, reading);
        if (reading.valid || disagreement || !initial.CanRetry()) return;
        for (int attempt = 1; attempt <= 2; ++attempt) {
            if (attempt == 1) {
                cv::copyMakeBorder(crop.rowRange(1, crop.rows), alternate, 0, 1, 0, 0,
                                   cv::BORDER_REPLICATE | cv::BORDER_ISOLATED);
            } else {
                cv::blur(crop, lowFrequency, {7, 7}, {-1, -1}, cv::BORDER_REPLICATE | cv::BORDER_ISOLATED);
                cv::addWeighted(crop, 1.63, lowFrequency, -.63, 0, alternate);
            }
            reading.attempts = attempt;
            auto candidate = Read(host, alternate);
            if (!initial.SamePrefix(candidate)) continue;
            if (initial.RequireIndependent()) candidate.needsCheck = true;
            if (candidate.NeedsCheck() && verify(alternate, candidate)) return;
            auto result = initial;
            if (!result.ConfirmView(candidate)) continue;
            result.confirmedView = attempt == 1 ? "shift" : "sharpen";
            result.attempts = attempt;
            result.maskedColumns = candidate.NeedsCheck() ? candidate.maskedColumns : reading.maskedColumns;
            reading = result;
            return;
        }
    }

    // The CTC verifier operates on its historical, narrower BGR strip.
    // Preserve its scale and inset. A different year or missing calendar
    // must not change the check of an already located coordinate prefix.
    cv::Mat VerifierInput(const cv::Mat& input, int height, int inset, Reading& r, bool cloud) {
        cv::Mat strip = input;
        if (cloud) {
            // v2 checks compressed HUDs. Blend adjacent rows for a static
            // read. At a moving digit use whole pixels to avoid blending
            // the edges of two frames. Never move the detector's crop.
            const bool moving = r.xyConflict >= .80;
            const cv::Matx23d sample(1., 0., moving ? -1. : 0., 0., 1., moving ? 1. : .5);
            cv::warpAffine(input, aligned, sample, input.size(), cv::WARP_INVERSE_MAP | cv::INTER_LINEAR,
                           cv::BORDER_REPLICATE);
            strip = aligned;
        }
        const int end = r.VerificationWidth(height, inset, strip.cols);
        if (end == strip.cols) return strip;
        verification.create(strip.size(), strip.type());
        const auto prefix = strip.colRange(0, end);
        prefix.copyTo(verification.colRange(0, end));
        verification.colRange(end, strip.cols).setTo(cv::mean(prefix));
        r.maskedColumns = strip.cols - end;
        return verification;
    }

    OrtSession* Handle() const { return session; }

    std::size_t WorkspaceBytes() const {
        std::size_t total = sizeof(tensor) + sizeof(logits) + sizeof(line);
        for (const auto* mat : {&alternate, &lowFrequency, &verification, &aligned, &bgr, &resized, &smooth,
                                &gray, &spread, &grayMean, &spreadMean})
            if (mat->u) total += mat->u->size;
        return total;
    }
};
} // namespace CoordinateFields
