#pragma once
#include "CtcGlyphTemplates.h"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <iterator>
#include <string_view>

namespace CoordinateCtc {

template<int Width, size_t N>
inline cv::Mat Glyph(const std::int16_t (&pixels)[N]) {
    static_assert(N % Width == 0);
    cv::Mat glyph(static_cast<int>(N) / Width, Width, CV_32F);
    std::transform(std::begin(pixels), std::end(pixels), glyph.ptr<float>(),
                   [](auto value) { return value * .0001f; });
    return glyph;
}

inline const std::array<cv::Mat, 10>& DigitTemplates() {
    static const auto digits = [] {
        std::array<cv::Mat, 10> result;
        for (size_t i = 0; i < result.size(); ++i) result[i] = Glyph<16>(kDigitPrototypes[i]);
        return result;
    }();
    return digits;
}

struct PrefixEvidence {
    double minus = -1, comma = -1;
    double nextDigit = -1, dateDigit = -1;
    bool signConflict = false, heightTrusted = false;
};

// Only invoked after both normal passes failed. Use the original HUD
// pixels, even for a prefix found on the enhanced pass.
class PrefixCheck {
    cv::Mat gray, scaled, signal, background, scores;

    double Match(const cv::Mat& search, const cv::Mat& glyph) {
        cv::matchTemplate(search, glyph, scores, cv::TM_CCOEFF_NORMED);
        double score;
        cv::minMaxLoc(scores, nullptr, &score);
        return score;
    }

    double DigitScore(double center) {
        // Allow +/-3 px horizontally and +/-2 px vertically around the
        // calibrated glyph center. Never accept a partially visible slot.
        const int left = cvRound(center) - 11;
        if (left < 0 || left + 22 > signal.cols) return -1;
        const auto search = signal(cv::Rect(left, 1, 22, 27));
        double best = -1;
        for (const auto& digit : DigitTemplates()) best = std::max(best, Match(search, digit));
        return best;
    }

public:
    size_t ImageBytes() const {
        size_t bytes = 0;
        for (const auto* mat : {&gray, &scaled, &signal, &background, &scores})
            if (mat->u) bytes += mat->u->size;
        return bytes;
    }

    PrefixEvidence Verify(const cv::Mat& strip, std::string_view prefix, double minProb) {
        if (prefix.empty() || strip.cols < 10 * strip.rows) return {};
        cv::cvtColor(strip, gray, cv::COLOR_BGR2GRAY);
        cv::resize(gray, scaled, cv::Size(330, 33), 0, 0, cv::INTER_LINEAR);
        scaled.convertTo(signal, CV_32F);
        cv::GaussianBlur(signal, background, cv::Size(), 2.3);
        cv::subtract(signal, background, signal);
        // Font metrics in a 330 x 33 strip. Measure the first separator
        // before advancing over it, so a legitimate minus on Y stays clear.
        constexpr double digitWidth = 16.870;
        double last = 30.883, separator = 0;
        for (char c : prefix.substr(0, prefix.size() - 1)) {
            if (c == ',' && separator == 0) separator = last;
            last += c == ',' ? 8.714 : c == '-' ? 11.791 : digitWidth;
        }
        PrefixEvidence evidence;
        // An ambiguous comma alone is not a veto. Require a clear minus
        // in its place and a substantial margin over the comma score.
        if (separator > 12 && separator < 320) {
            static const auto minus = Glyph<12>(kMinusPrototype);
            static const auto comma = Glyph<8>(kCommaPrototype);
            evidence.minus = Match(signal(cv::Rect(cvRound(separator - 3.) - 8, 7, 16, 16)), minus);
            if (evidence.minus >= .60) {
                evidence.comma = Match(signal(cv::Rect(cvRound(separator - 4.1) - 7, 14, 14, 18)), comma);
                evidence.signConflict = evidence.minus - evidence.comma >= .20;
            }
        }
        // A missing run inside Z can look like the gap before a date.
        // Require an empty continuation and a digit at the date start,
        // independent of the year or which date labels survived OCR.
        const double date = last + 37.08;
        if (evidence.signConflict || minProb < .90 || date + 11 >= 330) return evidence;
        evidence.nextDigit = DigitScore(last + digitWidth);
        evidence.dateDigit = DigitScore(date);
        evidence.heightTrusted = evidence.nextDigit >= 0 && evidence.nextDigit < .55 && evidence.dateDigit >= .45;
        return evidence;
    }
};
} // namespace CoordinateCtc
