#pragma once
#include "PackedViewportIndex.h"

namespace ViewportFlann {
// The resource snapshot is immutable while the worker is alive. Hold a
// reference to its vocabulary instead of miniflann's second 4096x128 copy.
class Vocabulary {
    cv::Mat words_;
    std::unique_ptr<Index> index_;
    std::unique_ptr<WordIndex> compact_;
public:
    explicit Vocabulary(const cv::Mat& words, bool compact = true)
        : words_(words.isContinuous() ? words : words.clone()) {
        if (compact && words.cols == WordIndex::Width && words.rows <= WordIndex::MaxRows) {
            compact_ = std::make_unique<WordIndex>(words_, std::vector<WordIndex::Encoding>{}, nullptr);
        } else {
            const cvflann::Matrix<float> view(words_.ptr<float>(), size_t(words_.rows), size_t(words_.cols));
            index_ = std::make_unique<Index>(view,cvflann::KDTreeIndexParams(4));
            index_->buildIndex();
        }
    }

    void Lookup(const cv::Mat& query, cv::Mat& ids, cv::Mat& errors, int checks,
                ViewportWorkerPool* workers = nullptr) {
        CV_Assert(query.type() == CV_32F && query.cols == words_.cols &&
                  ids.type() == CV_32S && errors.type() == CV_32F &&
                  ids.rows == query.rows && errors.rows == query.rows && ids.cols == 1 && errors.cols == 1);
        const cvflann::SearchParams params(checks);
        // FLANN already visits each leaf at most once. For one neighbour
        // the first minimum wins, so no per-query ordered set is needed.
        const auto search = [&](int first, int count) {
            if (compact_) {
                compact_->Search(query, ids, errors, first, count, 1, checks);
                return;
            }
            cvflann::KNNSimpleResultSet<float> best(1);
            for (int i = first; i < first + count; ++i) {
                best.init(ids.ptr<int>(i), errors.ptr<float>(i));
                index_->findNeighbors(best, query.ptr<float>(i), params);
            }
        };
        // Leave the caller free to finish a 128-row batch if the helper
        // is busy. The caller checks for cancellation between batches.
        static const bool useHelper = std::thread::hardware_concurrency() >= 4;
        if (!useHelper || query.rows < 96 || cv::getNumThreads() < 2) {
            search(0, query.rows);
            return;
        }
        std::optional<ViewportWorkerPool> local;
        auto& pool = workers ? *workers : local.emplace();
        pool.RunBatches(2, query.rows, 16, search);
    }
};
} // namespace ViewportFlann
