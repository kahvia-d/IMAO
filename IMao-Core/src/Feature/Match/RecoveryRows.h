#pragma once
#include "EncodedExactMatcher.h"
#include "UniqueFeatureSubset.h"
#include <bit>
#include <span>
#include <vector>

// Only a full-shard recovery needs the union of potentially hundreds of
// overlapping tiles. A bit per source row preserves sort/unique order without
// accumulating a copy for each appearance. Reuse the bitmap across shards.
class RecoveryRowSet {
public:
    explicit RecoveryRowSet(size_t count) : count_(count), words_((count + 63) / 64) {}

    void Add(uint32_t row) {
        if (row >= count_) throw std::out_of_range("Recovery row outside map");
        words_[row / 64] |= uint64_t{1} << (row % 64);
    }
    void Take(std::vector<uint32_t>& rows) {
        rows.clear();
        for (size_t i = 0; i < words_.size(); ++i) {
            auto word = words_[i];
            if (!word) continue;
            for (; word; word &= word - 1)
                rows.push_back(static_cast<uint32_t>(i * 64 + std::countr_zero(word)));
            words_[i] = 0;
        }
    }
private:
    size_t count_;
    std::vector<uint64_t> words_;
};

// Match directly from immutable source rows. The local row numbers still
// denote positions in the deduplicated sequence, including for reverse ties.
template<class Visit>
inline void VisitRecoveryNeighbors(const ImageFeatureData& source, std::span<const uint32_t> selected,
    const cv::Mat& query, ExactMatchScratch& scratch, Visit visit,
    const std::function<bool()>& interrupted = {}) {
    VisitDescriptorBatchesExactly(static_cast<int>(selected.size()), query, [&](int begin, int end) {
        auto& decoded = scratch.decoded;
        if (decoded.rows < end - begin || decoded.cols != source.imgDescriptors.cols)
            decoded.create(end - begin, source.imgDescriptors.cols, CV_32F);
        for (int i = begin; i < end; ++i) {
            if ((i - begin) % 512 == 0 && interrupted && interrupted()) throw SearchInterrupted{};
            source.CopyDescriptorRowTo(static_cast<int>(selected[i]), decoded.ptr<float>(i - begin));
        }
        return decoded.rowRange(0, end - begin);
    }, scratch, visit, interrupted);
}
