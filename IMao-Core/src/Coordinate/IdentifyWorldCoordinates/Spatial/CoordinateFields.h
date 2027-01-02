#pragma once
#include "ReadoutGeometry.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace CoordinateFields {

inline constexpr std::string_view kAlphabet = "_0123456789-,:+";
inline constexpr int kSteps = kWidth / 2;
inline constexpr int kClasses = static_cast<int>(kAlphabet.size());
// Full line scores, two offsets, the mixed-frame score and one set of
// scores from a short horizontal window centered on the same pixel.
inline constexpr int kChannels = 2 * kClasses + 3;
using Output = std::array<float, kChannels * kSteps>;

struct Glyph {
    char symbol;
    double x, pitch, score;
    int support;
    double conflict = 0;
    double local = 1, blank = 0;

    bool obscured = false, highContrast = false;

    // Opaque icons and button text can turn a gap into a stroke.
    // Range and variance are measured in 8-bit lightness around just
    // this glyph. High contrast alone never supplies character identity.
    void ObserveContrast(int range, double variance) {
        const bool narrow = symbol == '-' || symbol == ',';
        highContrast = variance > 64. * 64.;
        obscured = (score < .99 && range >= 162) || (score < .96 && range >= 128) ||
                   (narrow && variance > 54. * 54. && (score < .9999 || local < .97));
    }

    // The local head has no access to the values of the surrounding
    // fields. Strong evidence for empty space vetoes even an exact CTC
    // match. Thin signs and punctuation need more direct support.
    bool Erased() const {
        if (blank >= .90) return true;
        if (symbol != '-' && symbol != ',') return false;
        return (score < .995 && (blank >= .10 || (symbol == ',' && local < .80))) ||
               (highContrast && score < .999 && local < .97);
    }
    bool Uncertain() const {
        if (obscured) return true;
        if ((symbol == '-' || symbol == ',') && score < .995) return true;
        if (symbol == '-' || symbol == ',') {
            if (blank >= .24 || local < .40) return true;
            return score < .999 && (blank >= .12 || local < .70);
        }
        // Compression often closes the loop in e.g. 6/8/0. A doubtful
        // full-line vote needs a clear local stroke or a separate read.
        return blank >= .43 || local < .10 || (score < .99 && (local < .95 || symbol == '1'));
    }
};

// The network reports class logits and two local regressions per two-pixel
// column. Merge a run by its subpixel center, preserving repeated digits
// that have separate centers. A background column always ends a run.
struct Line {
    std::array<Glyph, kSteps> glyphs{};
    int count = 0;

    void Add(const Glyph& g) {
        // A strong digit near the left edge is evidence of clipping. Keep
        // it so the fit can reject the line before a shorter X is parsed.
        if (g.score < .43 || (g.support == 1 && g.score < .74)) return;
        if (count && g.x - glyphs[count - 1].x < 6.25) {
            auto& prev = glyphs[count - 1];
            if (g.score * std::min(3, g.support) > prev.score * std::min(3, prev.support)) prev = g;
        } else if (count < kSteps) {
            glyphs[count++] = g;
        }
    }

    std::span<const Glyph> Glyphs() const {
        return {glyphs.data(), static_cast<size_t>(count)};
    }

    bool Detect(const Output& data) {
        count = 0;
        for (float v : data) if (!std::isfinite(v)) return false;
        int active = 0;
        Glyph run{};
        std::array<double, kClasses> local{};
        double weight = 0;
        const auto flush = [&]() {
            if (!active) return;
            run.x /= weight;
            run.pitch /= weight;
            run.conflict = 1. / (1. + std::exp(-std::clamp(run.conflict / weight, -40., 40.)));
            // Use the same weights for the two classifiers. A single
            // strong column must not erase evidence from its neighbors.
            const double maxLogit = *std::max_element(local.begin(), local.end());
            double sum = 0;
            for (auto& v : local) {
                v = std::exp((v - maxLogit) / weight);
                sum += v;
            }
            run.local = local[active] / sum;
            run.blank = local[0] / sum;
            Add(run);
        };
        for (int t = 0; t < kSteps; ++t) {
            const auto value = [&](int c) { return data[c * kSteps + t]; };
            int top = 0;
            for (int c = 1; c < kClasses; ++c) if (value(c) > value(top)) top = c;
            if (top != active) {
                flush();
                active = top;
                run = {kAlphabet[top]};
                local.fill(0.);
                weight = 0;
            }
            if (!top) continue;
            double denominator = 0;
            for (int c = 0; c < kClasses; ++c)
                denominator += std::exp(static_cast<double>(value(c)) - value(top));
            const double score = 1.0 / denominator;
            run.x += score * (2 * t + 1 + 4.0 * value(kClasses));
            run.pitch += score * (16 + 4.0 * value(kClasses + 1));
            run.conflict += score * value(kClasses + 2);
            for (int c = 0; c < kClasses; ++c) local[c] += score * value(kClasses + 3 + c);
            run.score = std::max(run.score, score);
            weight += score;
            ++run.support;
        }
        flush();
        return true;
    }
};

inline bool Digit(char c) { return c >= '0' && c <= '9'; }

// Font advances, in units of one numeric cell. Thin punctuation has its
// center to the left of the center of a digit at the same pen position.
inline double Advance(char c) { return c == ',' ? .5165 : c == '-' ? .699 : 1.; }
inline double Offset(char c) { return c == ',' ? -.278 : c == '-' ? -.178 : 0.; }

struct Geometry {
    double origin = 0, pitch = 0, error = 0;

    // Fit only through the second comma. Neither height nor any date
    // character can change the fit or provide a missing digit on X or Y.
    bool Fit(std::span<const Glyph> head) {
        double u = 0, su = 0, sx = 0, suu = 0, sux = 0, learned = 0;
        for (const auto& g : head) {
            const double cell = u + Offset(g.symbol);
            su += cell;
            sx += g.x;
            suu += cell * cell;
            sux += cell * g.x;
            learned += g.pitch;
            u += Advance(g.symbol);
        }
        const double n = static_cast<double>(head.size());
        const double denom = n * suu - su * su;
        if (denom <= 0) return false;
        pitch = (n * sux - su * sx) / denom;
        origin = (sx - pitch * su) / n;
        // For a centered crop with extra padding an *observed* strong
        // minus anchors the beginning of X. An unsigned line displaced by
        // the same amount is indistinguishable from one with a lost sign.
        const bool signedAnchor = head.front().symbol == '-' && head.front().support >= 2 &&
                                  head.front().score >= .99;
        // A clipped leading digit can leave a bar about half a cell
        // past the true origin. Such a late minus needs a full anchor.
        if (head.front().symbol == '-' && !signedAnchor && origin > 2. * pitch) return false;
        if (!(pitch >= 12 && pitch <= 21.5 && std::abs(learned / n - pitch) < .14 * pitch &&
              origin >= 21.8 && (head.front().symbol == '-' || origin <= 36.5) &&
              origin >= 1.34 * pitch && origin <= (signedAnchor ? 3.8 : 2.24) * pitch))
            return false;
        u = 0;
        for (const auto& g : head) {
            error = std::max(error, std::abs(g.x - origin - (u + Offset(g.symbol)) * pitch));
            u += Advance(g.symbol);
        }
        return error <= .172 * pitch;
    }

    double Gap(const Glyph& left, const Glyph& right) const {
        return (right.x - left.x) / pitch - Advance(left.symbol) + Offset(left.symbol) - Offset(right.symbol);
    }
};

struct Reading {
    Geometry geometry;
    int x = 0, y = 0, z = 0;
    double xyScore = 0, zScore = 0, gap = 0;
    double xyConflict = 0, zConflict = 0;
    double verifierEnd = 0;
    int maskedColumns = 0, attempts = 0;
    int firstZ = 0;
    bool checkedXY = false, processed = false;
    const char* confirmedView = "none";
    bool valid = false, hasHeight = false, needsCheck = false, separateSuffix = false;
    bool pendingHeight = false;
    bool weakXY = false, weakZ = false;
    const char* reason = "incomplete";

    int VerificationWidth(int height, int inset, int width) const {
        if (verifierEnd <= 0. || pendingHeight || weakZ) return width;
        const int end = static_cast<int>(std::lround(verifierEnd * height / kHeight)) - inset;
        return end < 4 ? width : std::min(end, width);
    }

    bool NeedsCheck() const { return valid && (needsCheck || pendingHeight); }
    std::string XY() const { return std::to_string(x) + "," + std::to_string(y); }
    std::string Text() const {
        if (!valid) return {};
        return hasHeight ? XY() + "," + std::to_string(z) : XY();
    }

    // A view of the same pixels may validate the original candidate
    // but must never supply a replacement or complete a partial Z.
    bool CanRetry() const {
        return valid && needsCheck && xyScore >= .96 && (xyConflict < .96 || xyScore >= .97);
    }
    bool RequireIndependent() const { return processed || xyConflict >= .96; }
    bool SamePrefix(const Reading& other) const {
        return other.valid && other.xyScore >= .85 && other.x == x && other.y == y &&
               firstZ == other.firstZ && std::abs(geometry.pitch - other.geometry.pitch) < .05 * geometry.pitch &&
               std::abs(geometry.origin - other.geometry.origin) < .14 * geometry.pitch;
    }
    bool ConfirmView(const Reading& other) {
        if (!CanRetry() || !SamePrefix(other)) return false;
        if ((RequireIndependent() || other.needsCheck) && !other.checkedXY) return false;
        xyScore = std::min(xyScore, other.xyScore);
        hasHeight = hasHeight && other.hasHeight && other.z == z;
        if (hasHeight) zScore = std::min(zScore, other.zScore);
        pendingHeight = false;
        reason = hasHeight ? "confirmed-view" : "confirmed-view-xy";
        return true;
    }

    // Require an independently parsed line for weak strokes or heavily
    // processed images. It cannot fill in a sign, coordinate or height.
    void Check(bool confirmed, int otherX, int otherY, bool height, int otherZ, double confidence) {
        if (!NeedsCheck()) return;
        const bool match = confirmed && otherX == x && otherY == y;
        if (needsCheck) {
            if (!match) {
                valid = hasHeight = pendingHeight = false;
                reason = "unconfirmed-xy";
                return;
            }
            checkedXY = true;
            xyScore = std::min(xyScore, confidence);
        }
        if (pendingHeight || hasHeight) {
            hasHeight = match && height && otherZ == z;
            if (hasHeight) zScore = std::min(zScore, confidence);
            if (!hasHeight) reason = "unconfirmed-z";
            else if (pendingHeight) reason = "confirmed-z";
            pendingHeight = false;
        }
    }
};

inline Reading Decode(std::span<const Glyph> line) {
    Reading result;
    size_t i = 0;
    double score = 1;
    const auto axis = [&](int& value) {
        const bool negative = i < line.size() && line[i].symbol == '-';
        if (negative) {
            if (line[i].score < .97) return false;
            score = std::min(score, line[i++].score);
        }
        const auto begin = i;
        while (i < line.size() && Digit(line[i].symbol)) {
            if (i - begin == 5 || (i > begin && value == 0) || line[i].score < .60) return false;
            result.xyConflict = std::max(result.xyConflict, line[i].conflict);
            score = std::min(score, line[i].score);
            value = value * 10 + (line[i++].symbol - '0');
        }
        if (i == begin || value > 20000 || (negative && !value) ||
            i == line.size() || line[i].symbol != ',' || line[i].score < .60) return false;
        score = std::min(score, line[i++].score);
        if (negative) value = -value;
        return true;
    };
    if (!axis(result.x)) return result;
    constexpr double mixedAxis = .90;
    const bool changingX = result.xyConflict >= mixedAxis;
    const auto yBegin = i;
    if (!axis(result.y) || i == line.size()) return result;
    if (changingX && score < .97) {
        // Two different frames can provide different axes. In this
        // case agreement on a weak digit does not prove simultaneity.
        for (const auto& g : line.subspan(yBegin, i - yBegin)) {
            if (Digit(g.symbol) && g.conflict >= mixedAxis) {
                result.reason = "overlapping-axes";
                return result;
            }
        }
    }
    // Recompression can produce modest conflict in many cells. Treat
    // the line as weak even if no individual digit looks like a second
    // exposure. Do not let a single confident character outvote the row.
    constexpr double diffuse = .08;
    int disturbed = 0, weakDisturbed = 0;
    for (const auto& g : line.first(i)) {
        if (Digit(g.symbol) && g.conflict >= diffuse) {
            if (g.score < .99) ++weakDisturbed;
            if (g.score < .80 || weakDisturbed >= 2) {
                result.reason = "unclear-digit";
                return result;
            }
            ++disturbed;
        }
        if (g.Erased() || (g.score < .90 && (g.local < .70 || g.blank >= .12))) {
            result.reason = "erased-xy";
            return result;
        }
        if (g.Uncertain()) result.weakXY = true;
    }
    if (disturbed >= 2) result.weakXY = true;
    // On a double exposure two full-line readers can both prefer the
    // same wrong digit. Require direct support in the conflicting cell.
    // A weak vote elsewhere cannot be hidden by this check.
    if (result.xyConflict >= .80) {
        for (const auto& g : line.first(i)) {
            if ((g.conflict >= .80 && g.score < .85) ||
                (g.conflict >= .96 && (g.local < .40 || (g.score < .97 && g.local < .80))) ||
                (result.xyConflict >= .96 && g.score < .91 && (g.score < .85 || g.local < .95 || g.support < 2))) {
                result.reason = "overlapping-xy";
                return result;
            }
        }
    }
    if (!result.geometry.Fit(line.first(i))) {
        result.reason = "misaligned-xy";
        return result;
    }

    // A second comma by itself is insufficient. An actual height digit
    // must occupy the first slot, with a visible sign if it is negative.
    result.reason = "missing-height";
    const auto& fit = result.geometry;
    const bool negative = line[i].symbol == '-';
    const auto startZ = i;
    double zScore = 1;
    if (negative) {
        if (line[i].score < .94 || std::abs(fit.Gap(line[i - 1], line[i])) > .24) return result;
        zScore = line[i++].score;
    }
    const auto begin = i;
    if (i == line.size() || !Digit(line[i].symbol) || line[i].score < .92 || line[i].support < 2 ||
        std::abs(fit.Gap(line[i - 1], line[i])) > .24) return result;
    for (const auto& g : line.subspan(startZ, i + 1 - startZ)) {
        if (g.Erased()) {
            result.reason = "erased-start-z";
            return result;
        }
        if (g.Uncertain()) result.weakZ = true;
    }
    result.firstZ = (negative ? -1 : 1) * (1 + line[i].symbol - '0');
    result.valid = true;
    // When height is unavailable the verifier needs only one observed
    // digit after the second comma. Never splice in a placeholder.
    result.verifierEnd = line[i].x + .53 * fit.pitch;
    result.xyScore = score;
    result.needsCheck = score < .91 || result.xyConflict >= .96 || result.weakXY || result.weakZ;
    result.reason = "ambiguous-height";
    const auto suffix = [&](size_t start, size_t required, double gap) {
        if (gap < .91 || gap > 1.58 || line.size() - start < required) return false;
        for (size_t j = start; j < start + required; ++j) {
            // A spurious first year digit can make an erased final Z
            // look like the normal gap. Demand visible suffix evidence.
            const auto& g = line[j];
            if (g.score < (j == start ? .95 : .82) || g.local <= g.blank || g.support < 2) return false;
            if (j == start && g.score < .99 && g.local < .70) return false;
            if (j != start && std::abs(fit.Gap(line[j - 1], g)) > .22) return false;
            if (Digit(g.symbol)) continue;
            // A short field such as "1-2" cannot be the rest of Z. Only
            // an internal delimiter between two visible digits proves
            // the boundary. A detached or trailing minus is inconclusive.
            if (j == start || g.symbol != '-' || g.score < .94 || j + 1 == line.size()) return false;
            const auto& next = line[j + 1];
            if (!Digit(next.symbol) || next.score < .86 || next.local <= next.blank || next.support < 2 ||
                std::abs(fit.Gap(g, next)) > .22) return false;
            break;
        }
        result.gap = gap;
        result.separateSuffix = true;
        return true;
    };
    bool noisyBoundary = false;
    for (; i < line.size(); ++i) {
        const auto& g = line[i];
        const double gap = fit.Gap(line[i - 1], g);
        if (gap > .4) {
            result.gap = gap;
            // A single hole could also be an erased height digit. Only
            // separate a run too long to fit the remaining height slots,
            // including the hole. A one-digit height may need three
            // consecutive suffix digits. Their values never enter Z.
            if (!suffix(i, std::max<size_t>(1, 4 - (i - begin)), gap)) return result;
            break;
        }
        // A single-column response inside the separator is ambiguous.
        // Require three following cells AND an independent exact XYZ.
        // Never let the verifier substitute a digit of its own.
        if (i > begin && i + 1 < line.size() && g.support == 1 && Digit(g.symbol) &&
            std::abs(gap) <= .24 && suffix(i + 1, 3, fit.Gap(line[i - 1], line[i + 1]))) {
            noisyBoundary = true;
            break;
        }
        if (!Digit(g.symbol) || std::abs(gap) > .24 || i - begin == 4 ||
            (i != begin && result.z == 0)) return result;
        if (g.Erased()) {
            result.reason = "erased-z";
            return result;
        }
        if (g.Uncertain()) result.weakZ = true;
        result.zConflict = std::max(result.zConflict, g.conflict);
        if (result.zConflict >= .99 || (g.conflict >= .80 && g.score < .99) ||
            (disturbed && g.conflict >= diffuse && g.local < .95)) {
            result.reason = "overlapping-z";
            return result;
        }
        zScore = std::min(zScore, g.score);
        result.z = result.z * 10 + (g.symbol - '0');
    }
    if (result.z > 5000 || (negative && !result.z) || zScore < .94) return result;
    if (negative) result.z = -result.z;
    result.pendingHeight = noisyBoundary || result.zConflict >= .90 || result.weakZ;
    result.hasHeight = !result.pendingHeight;
    // An uncertain end needs independent evidence from unmodified
    // pixels. Masking it here could prove an artificial truncation.
    result.verifierEnd = result.hasHeight ? line[i - 1].x + .53 * fit.pitch : 0.;
    result.zScore = zScore;
    result.reason = noisyBoundary ? "check-boundary" : result.pendingHeight ? "check-height" : "complete";
    return result;
}

} // namespace CoordinateFields
