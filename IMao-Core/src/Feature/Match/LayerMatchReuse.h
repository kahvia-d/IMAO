#pragma once
#include "UniqueFeatureSubset.h"
#include <limits>

// Offline experiment. The local tracker computes map -> minimap neighbours
// while floor voting needs minimap -> floor neighbours. Retain the distances,
// not just the winning pairs. A scope covers one synchronous replay sample.
// Global search workers and subsequent frames never see this buffer.
class LayerMatchReuse {
public:
    inline static thread_local LayerMatchReuse* current = nullptr;
    explicit LayerMatchReuse(bool enabled) : saved_(current) { current = enabled ? this : nullptr; }
    ~LayerMatchReuse() { current = saved_; }
    LayerMatchReuse(const LayerMatchReuse&) = delete;
    LayerMatchReuse& operator=(const LayerMatchReuse&) = delete;

    void Begin(const ImageFeatureData& map, const ImageFeatureData& query,
               std::span<const std::uint32_t> rows, int distinct) {
        map_ = nullptr;
        written_ = 0;
        if (distinct < 2 || query.imgDescriptors.rows < 1 ||
            static_cast<size_t>(distinct) * query.imgDescriptors.rows > maxBytes / sizeof(float) ||
            !std::is_sorted(rows.begin(),rows.end())) return;
        if (rows.size() == static_cast<size_t>(distinct)) ids_.assign(rows.begin(),rows.end());
        else ids_ = UniqueFeatureRows(map,rows);
        if (ids_.size() != static_cast<size_t>(distinct)) return;
        map_ = &map;
        query_ = query.imgDescriptors.data;
        distances_.create(distinct,query.imgDescriptors.rows,CV_32F);
        peakBytes = std::max(peakBytes, distances_.total()*sizeof(float));
    }
    void Add(int row, const float* values) {
        if (!map_) return;
        if (row != written_ || row >= distances_.rows) { map_ = nullptr; return; }
        std::memcpy(distances_.ptr<float>(row),values,distances_.cols*sizeof(float));
        ++written_;
        ++capturedRows;
    }
    bool Neighbors(const ImageFeatureData& map, const ImageFeatureData& query,
                   const std::vector<int>& rows, std::vector<std::vector<cv::DMatch>>& pairs) {
        if (map_ != &map || written_ != distances_.rows || query_ != query.imgDescriptors.data ||
            distances_.cols != query.imgDescriptors.rows || rows.size() < 2) return false;
        // The last tracker lookup may cover just part of a floor. All absent
        // rows must still compete for both nearest neighbours, including ties.
        std::vector<int> offsets;
        offsets.reserve(rows.size());
        int missing = 0;
        for (const auto id : rows) {
            const auto it = std::lower_bound(ids_.begin(),ids_.end(),static_cast<std::uint32_t>(id));
            offsets.push_back(it != ids_.end() && *it == static_cast<std::uint32_t>(id)
                ? static_cast<int>(it-ids_.begin()) : -1 - missing++);
        }
        if (2 * missing > static_cast<int>(rows.size())) return false;
        cv::Mat extra;
        if (missing) {
            if (static_cast<size_t>(missing) * distances_.cols > maxBytes / sizeof(float)) return false;
            cv::Mat decoded(missing,map.imgDescriptors.cols,CV_32F);
            for (size_t i=0; i<rows.size(); ++i)
                if (offsets[i]<0) map.CopyDescriptorRowTo(rows[i],decoded.ptr<float>(-1-offsets[i]));
            cv::batchDistance(decoded,query.imgDescriptors,extra,CV_32F,cv::noArray(),cv::NORM_L2);
        }
        savedRows += rows.size() - missing;
        peakBytes = std::max(peakBytes, (distances_.total()+extra.total())*sizeof(float));
        pairs.assign(distances_.cols, std::vector<cv::DMatch>(2));
        for (size_t i=0; i<rows.size(); ++i) {
            const float* values = offsets[i]<0 ? extra.ptr<float>(-1-offsets[i]) : distances_.ptr<float>(offsets[i]);
            for (int q=0;q<distances_.cols;++q) {
                auto& p = pairs[q];
                if (values[q] < p[0].distance) {
                    p[1] = p[0];
                    p[0] = cv::DMatch(q,static_cast<int>(i),values[q]);
                } else if (values[q] < p[1].distance) p[1] = cv::DMatch(q,static_cast<int>(i),values[q]);
            }
        }
        return true;
    }
    size_t capturedRows = 0, savedRows = 0, peakBytes = 0;
private:
    static constexpr size_t maxBytes = 2*1024*1024;
    LayerMatchReuse* saved_;
    const ImageFeatureData* map_ = nullptr;
    const unsigned char* query_ = nullptr;
    std::vector<std::uint32_t> ids_;
    cv::Mat distances_;
    int written_ = 0;
};
