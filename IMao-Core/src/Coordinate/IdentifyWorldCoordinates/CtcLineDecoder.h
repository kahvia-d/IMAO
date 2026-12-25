#pragma once
#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace CoordinateCtc {

// Both exported recognizers operate on the same 10:1 line (320 px, 80
// columns). Collapse a run to its strongest column, not its first column.
// A blank terminates a run even between two equal digits.
struct Line {
    std::string text;
    double minProb = 1;
    bool spacingValid = true;
    bool separateSuffix = false;
};

class LineDecoder {
    Line line;
    int columns;
    char active = 0;
    double peakProb = 0;
    int peak = 0, previous = -1;
    double nextDigit;
    bool hole = false;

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
            if (gap > 5) hole = true;
        }
        // Digit, comma and sign advance in 80-column units, measured from
        // aligned HUD traces. Both models share the font but not the phase.
        nextDigit += active == ',' ? 2.05 : active == '-' ? 2.65 : 4.15;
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
        if (hole && std::abs(80.0 * previous / columns - (nextDigit - 4.15)) > 1.75)
            line.spacingValid = false;
        if (line.text.empty()) line.minProb = 0;
        return std::move(line);
    }
};
} // namespace CoordinateCtc
