#pragma once

#include <bit>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

// Tile lists overlap. Both budget accounting and matcher construction need
// distinct map rows, but only the latter needs to enumerate them in order.
class ViewportRowSet {
public:
    explicit ViewportRowSet(std::size_t rows)
        : rows_(rows), words_(rows / 64 + (rows % 64 != 0)) {}

    void Reset() { std::fill(words_.begin(), words_.end(), 0); }

    bool Insert(std::uint32_t row) {
        if (row >= rows_) return false;
        auto& word = words_[row / 64];
        const auto bit = std::uint64_t{1} << (row % 64);
        const bool fresh = (word & bit) == 0;
        word |= bit;
        return fresh;
    }

    template<class Visit, class Checkpoint>
    void VisitOrdered(Visit visit, Checkpoint checkpoint) const {
        for (std::size_t i = 0; i < words_.size(); ++i) {
            if (i % 16 == 0) checkpoint(); // Same 1024-row cancellation interval as the scalar scan.
            for (auto bits = words_[i]; bits; bits &= bits - 1) {
                visit(static_cast<std::uint32_t>(i * 64 + std::countr_zero(bits)));
            }
        }
    }

    std::size_t StorageBytes() const { return words_.size() * sizeof(std::uint64_t); }

private:
    std::size_t rows_;
    std::vector<std::uint64_t> words_;
};
