#pragma once
#include "ViewportFlann.h"
#include <bit>
#include <cstdint>
#include <numeric>
#include <limits>
#include <vector>

namespace ViewportFlann {
#if defined(_MSC_VER) && defined(_M_X64)
void PackedMomentsAvx2(const float* sample, const int* rows, int n, float* mean, float* variance);
#endif
// Kernel for map resources already stored as 128 byte SURF codes. No
// requantization: each component is decoded using its original shard scale.
// Keep the same randomized splits, leaf budget, branch order and distance
// arithmetic as the floating point OpenCV 4.11 viewport index.
// The ranking vocabulary uses the same traversal with four trees, original
// float rows and a single nearest word. Its input never goes through the codec.
template<bool Encoded>
class CompactIndex {
public:
    struct Encoding { float scale; int offset; };
    static constexpr int Width = 128;
    static constexpr int Trees = Encoded ? 2 : 4;
    static constexpr int MaxRows = 1 << 22;

    template<class Ranges>
    static std::vector<Encoding> Encodings(int rows, const Ranges& ranges) {
        CV_Assert(!ranges.empty() && ranges.back().endRow == rows);
        if (ranges.size() == 1) return {{ranges.front().scale, ranges.front().offset}};
        std::vector<Encoding> result;
        result.reserve(rows);
        for (const auto& range : ranges) {
            CV_Assert(range.endRow > int(result.size()) && range.endRow <= rows);
            result.resize(range.endRow, {range.scale, range.offset});
        }
        return result;
    }

    CompactIndex(const cv::Mat& data, std::vector<Encoding> encodings, const std::function<void()>& checkpoint)
        : data_(data), encodings_(std::move(encodings)) {
        CV_Assert(data.type() == (Encoded ? CV_8UC1 : CV_32FC1) && data.isContinuous() && data.cols == Width &&
            data.rows > 0 && data.rows <= MaxRows);
        if constexpr (Encoded) CV_Assert(encodings_.size() == 1 || encodings_.size() == size_t(data.rows));
        // One node per leaf plus one per split. Siblings are consecutive.
        nodes_.reserve(Trees * (2 * data.rows - 1));
        nodes_.resize(Trees);
        std::vector<int> order(data.rows);
        std::iota(order.begin(), order.end(), 0);
        Scratch scratch;
#if defined(_MSC_VER) && defined(_M_X64)
        if constexpr (Encoded) scratch.avx2 = cv::checkHardwareSupport(CV_CPU_AVX2);
#endif
        for (int root = 0; root < Trees; ++root) {
            cv::randShuffle(order);
            Build(root, order.data(), data.rows, scratch, checkpoint);
        }
    }

    size_t Bytes() const {
        return nodes_.capacity() * sizeof(Node) + encodings_.capacity() * sizeof(Encoding);
    }

    void Search(const cv::Mat& queries, cv::Mat& ids, cv::Mat& distances,
                int first, int count, int k, int checks) const {
        using Branch = cvflann::BranchStruct<int, float>;
        // A leaf can be encountered once per tree. A descent queues at most
        // one sibling per level. Avoid a training-sized allocation per batch.
        const auto bound = size_t(Trees) * (std::max)(checks, k) * maxDepth_;
        cvflann::Heap<Branch> pending(int((std::min)(size_t(data_.rows), bound)));
        std::vector<unsigned char> seen(data_.rows);
        alignas(16) float decoded[Width];
        for (int i = 0; i < count; ++i) {
            if (i && i % 255 == 0) std::fill(seen.begin(), seen.end(), 0);
            const auto tag = static_cast<unsigned char>(1 + i % 255);
            int checked = 0;
            int found = 0;
            float limit = (std::numeric_limits<float>::max)();
            auto* neighbors = ids.ptr<int>(first + i);
            auto* squared = distances.ptr<float>(first + i);
            // The visit tag already prevents duplicate IDs. Insert straight
            // into the output instead of allocating an ordered set per row.
            // FLANN rejects a tie at the current cutoff, but sorts ties
            // already inside the list by ID.
            auto offer = [&](int row, float distance) {
                if (distance >= limit) return;
                int slot = (std::min)(found, k - 1);
                while (slot && (squared[slot-1] > distance ||
                    (squared[slot-1] == distance && neighbors[slot-1] > row))) {
                    squared[slot] = squared[slot-1];
                    neighbors[slot] = neighbors[slot-1];
                    --slot;
                }
                squared[slot] = distance;
                neighbors[slot] = row;
                if (found < k) ++found;
                if (found == k) limit = squared[k-1];
            };
            pending.clear();
            const float* query = queries.ptr<float>(first + i);
            auto descend = [&](int index, float lowerBound) {
                if (lowerBound > limit) return;
                for (;;) {
                    const auto& node = nodes_[index];
                    if (!node.children) {
                        if (seen[node.row] == tag) return;
                        seen[node.row] = tag;
                        ++checked;
                        if constexpr (Encoded) {
                            Decode(node.row, decoded);
                            offer(node.row, Distance{}(decoded, query, Width));
                        } else {
                            offer(node.row, Distance{}(data_.ptr<float>(node.row), query, Width));
                        }
                        return;
                    }
                    const int left = node.children >> 7;
                    const float delta = query[node.children & 127] - node.pivot;
                    const float other = lowerBound + delta * delta;
                    if (found < k || other < limit)
                        pending.insert(Branch(left + (delta < 0), other));
                    index = left + !(delta < 0);
                }
            };
            for (int root = 0; root < Trees && (checked < checks || found < k); ++root) descend(root, 0);
            Branch branch;
            while ((checked < checks || found < k) && pending.popMin(branch))
                descend(branch.node, branch.mindist);
            CV_Assert(found == k);
        }
    }

private:
    struct Node {
        std::uint32_t children = 0; // left child in high bits, dimension in low 7 bits
        union { int row; float pivot; };
    };
    static_assert(sizeof(Node) == 8);
    static constexpr int Sample = 101;
    struct Scratch {
        alignas(16) float sample[Sample * Width], mean[Width], variance[Width];
        int ids[Sample];
        bool avx2 = false;
        unsigned splits = 0;
    };
    cv::Mat data_;
    std::vector<Encoding> encodings_;
    std::vector<Node> nodes_;
    int maxDepth_ = 0;

    const Encoding& Format(int row) const { return encodings_[encodings_.size() == 1 ? 0 : row]; }
    float Value(int row, int dim) const {
        if constexpr (!Encoded) return data_.ptr<float>(row)[dim];
        const auto& e = Format(row);
        return static_cast<float>(data_.data[size_t(row) * Width + dim] + e.offset) * e.scale;
    }
    void Decode(int row, float* dst) const {
        const auto& e = Format(row);
        const auto* src = data_.data + size_t(row) * Width;
#if defined(_M_X64) || defined(__SSE2__)
        const auto scale = _mm_set1_ps(e.scale);
        const auto offset = _mm_set1_epi32(e.offset);
        const auto zero = _mm_setzero_si128();
        const auto unpack = [&](const __m128i v) {
            return _mm_mul_ps(_mm_cvtepi32_ps(_mm_add_epi32(v, offset)), scale);
        };
        for (int j = 0; j < Width; j += 16) {
            const auto codes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + j));
            const auto lo = _mm_unpacklo_epi8(codes, zero), hi = _mm_unpackhi_epi8(codes, zero);
            _mm_store_ps(dst+j,    unpack(_mm_unpacklo_epi16(lo, zero)));
            _mm_store_ps(dst+j+4,  unpack(_mm_unpackhi_epi16(lo, zero)));
            _mm_store_ps(dst+j+8,  unpack(_mm_unpacklo_epi16(hi, zero)));
            _mm_store_ps(dst+j+12, unpack(_mm_unpackhi_epi16(hi, zero)));
        }
#else
        for (int j = 0; j < Width; ++j) dst[j] = static_cast<float>(src[j] + e.offset) * e.scale;
#endif
    }

    // Select uniformly among the five widest dimensions. Earlier dimensions
    // take precedence for tied variances, including all-identical descriptors.
    static int Choose(const float* variance) {
        int top[5]{};
        auto insert = [&](int dim, int rank) {
            while (rank && variance[dim] > variance[top[rank - 1]]) {
                top[rank] = top[rank - 1];
                --rank;
            }
            top[rank] = dim;
        };
        for (int i = 1; i < 5; ++i) insert(i, i);
        for (int i = 5; i < 8; ++i)
            if (variance[i] > variance[top[4]]) insert(i, 4);
#if defined(_M_X64) || defined(__SSE2__)
        // The fifth-largest variance only increases. Skip whole groups
        // below it but keep the original order for surviving dimensions.
        for (int i = 8; i < Width; i += 8) {
            const auto floor = _mm_set1_ps(variance[top[4]]);
            unsigned mask = _mm_movemask_ps(_mm_cmpgt_ps(_mm_load_ps(variance+i), floor)) |
                (_mm_movemask_ps(_mm_cmpgt_ps(_mm_load_ps(variance+i+4), floor)) << 4);
            while (mask) {
                const auto dim = i + std::countr_zero(mask);
                if (variance[dim] > variance[top[4]]) insert(dim, 4);
                mask &= mask - 1;
            }
        }
#else
        for (int i = 8; i < Width; ++i)
            if (variance[i] > variance[top[4]]) insert(i, 4);
#endif
        return top[cvflann::rand_int(5)];
    }

    void Build(int index, int* rows, int count, Scratch& scratch, const std::function<void()>& checkpoint,
        int depth = 0, int* window = nullptr) {
        if (count == 1) {
            maxDepth_ = (std::max)(maxDepth_, depth);
            nodes_[index].row = *rows;
            return;
        }
        if (checkpoint && ((scratch.splits++ & 511u) == 0 || count >= 4096)) checkpoint();
        const int n = (std::min)(count, Sample);
        auto sample = scratch.sample;
        auto ids = scratch.ids;
        if constexpr (Encoded) {
            // Once the whole subtree fits, both children can reference the
            // same decoded rows. Partition the local indices in lockstep with
            // the original row IDs so that sums, ties and the next tree's
            // shuffle still see exactly the original order.
            if (!window) {
                std::iota(ids, ids + n, 0);
                for (int i = 0; i < n; ++i) Decode(rows[i], scratch.sample + i * Width);
                if (count <= Sample) window = ids;
            } else ids = window;
        } else {
            sample = data_.ptr<float>();
            ids = rows;
        }
#if defined(_M_X64) || defined(__SSE2__)
#if defined(_MSC_VER) && defined(_M_X64)
        if (Encoded && scratch.avx2)
            PackedMomentsAvx2(sample, ids, n, scratch.mean, scratch.variance);
        else
#endif
            Moments({sample, size_t(Encoded ? Sample : data_.rows), Width}, ids, n, scratch.mean, scratch.variance);
#else
        for (int j = 0; j < Width; ++j) {
            float sum = 0, variance = 0;
            for (int i = 0; i < n; ++i) sum += sample[ids[i] * Width + j];
            scratch.mean[j] = sum / n;
            for (int i = 0; i < n; ++i) {
                const float delta = sample[ids[i] * Width + j] - scratch.mean[j];
                variance += delta * delta;
            }
            scratch.variance[j] = variance;
        }
#endif
        const int dim = Choose(scratch.variance);
        const float pivot = scratch.mean[dim];
        const auto component = [&](int i) {
            if constexpr (Encoded) {
                if (window) return sample[window[i] * Width + dim];
            }
            return Value(rows[i], dim);
        };
        // Keep partition swap order identical even when many codes are equal.
        auto partition = [&](int begin, auto before) {
            int end = count;
            while (begin < end) {
                while (begin < end && before(component(begin))) ++begin;
                while (begin < end && !before(component(end - 1))) --end;
                if (begin < end) {
                    --end;
                    if constexpr (Encoded) {
                        if (window) std::swap(window[begin], window[end]);
                    }
                    std::swap(rows[begin++], rows[end]);
                }
            }
            return begin;
        };
        const int below = partition(0, [pivot](float v) { return v < pivot; });
        const int through = partition(below, [pivot](float v) { return v <= pivot; });
        const int split = below == count || !through ? count / 2 : std::clamp(count / 2, below, through);
        const int left = static_cast<int>(nodes_.size());
        nodes_[index].children = (std::uint32_t(left) << 7) | dim;
        nodes_[index].pivot = pivot;
        nodes_.resize(left + 2);
        Build(left, rows, split, scratch, checkpoint, depth + 1, window);
        Build(left + 1, rows + split, count - split, scratch, checkpoint, depth + 1,
            window ? window + split : nullptr);
    }
};
using PackedIndex = CompactIndex<true>;
using WordIndex = CompactIndex<false>;
} // namespace ViewportFlann
