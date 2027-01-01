#pragma once
#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace CoordinateCtc {

// Keep a possible split separate from the normal decode. A complete read
// from either pass takes precedence over this shorter interpretation.
struct Prefix {
    std::size_t length = 0;
    double minProb = 0, gap = 0, threshold = 0;
};

// Both exported recognizers operate on the same 10:1 line (320 px, 80
// columns). Collapse a run to its strongest column, not its first column.
// A blank terminates a run even between two equal digits.
struct Line {
    std::string text;
    double minProb = 1;
    bool spacingValid = true;
    bool separateSuffix = false;
    Prefix prefix;
};

class LineDecoder {
    Line line;
    int columns;
    char active = 0;
    double peakProb = 0;
    int peak = 0, previous = -1;
    double nextDigit;
    bool hole = false;
    int commas = 0, digitPairs = 0, pairSteps = 0;

    static bool Digit(char c) { return c >= '0' && c <= '9'; }
    bool EndAligned() const {
        return std::abs(80.0 * previous / columns - (nextDigit - 4.15)) <= 1.75;
    }

    void Emit() {
        if (!active || line.separateSuffix) return;
        // Coordinates are left aligned. In both models, the first peak is
        // normally at 4..7. Starting at 9..10 often means a lost minus.
        const double position = 80.0 * peak / columns;
        if (previous < 0) {
            if (position < 3 || position >= 8) line.spacingValid = false;
        } else {
            // A date may contribute an entire second group of labels. Its
            // confidence must not make or break the first group. A distant
            // group cannot supply missing Z: the prefix must still parse.
            const double gap = 80.0 * (peak - previous) / columns;
            if (gap >= 18) {
                line.separateSuffix = true;
                return;
            }
            // Estimate this line's pitch from adjacent digits on the same
            // axis. Signs, commas, Z and the suffix must not bias it.
            if (commas < 2 && Digit(line.text.back()) && Digit(active)) {
                pairSteps += peak - previous;
                ++digitPairs;
            }
            if (gap > 5) {
                // Only the first hole can be a boundary. Keep the original
                // confidence and alignment before consuming any suffix.
                if (!hole && line.spacingValid && commas == 2 && Digit(line.text.back()) &&
                    digitPairs >= 3 && EndAligned()) {
                    const double threshold = std::floor(3.0 * 80 * pairSteps / columns / digitPairs);
                    if (gap >= threshold)
                        line.prefix = {line.text.size(), line.minProb, gap, threshold};
                }
                hole = true;
            }
        }
        // Digit, comma and sign advance in 80-column units, measured from
        // aligned HUD traces. Both models share the font but not the phase.
        nextDigit += active == ',' ? 2.05 : active == '-' ? 2.65 : 4.15;
        if (active == ',') ++commas;
        line.text.push_back(active);
        line.minProb = std::min(line.minProb, peakProb);
        previous = peak;
    }

public:
    explicit LineDecoder(int steps, bool cloud = false)
        : columns(steps), nextDigit(cloud ? 6.1 : 7.) { line.text.reserve(20); }

    void Push(char symbol, int step, double probability) {
        if (symbol != active) {
            Emit();
            active = symbol;
            peak = step;
            peakProb = probability;
        } else if (probability > peakProb) {
            peak = step;
            peakProb = probability;
        }
    }

    Line Finish() {
        Emit();
        // The strongest column of a single run can slide. Only treat an
        // internal hole as a deletion if the end of the line is displaced
        // as well. No insertion of a guessed sign or digit.
        if (hole && !EndAligned())
            line.spacingValid = false;
        if (line.text.empty()) line.minProb = 0;
        return std::move(line);
    }
};
} // namespace CoordinateCtc
