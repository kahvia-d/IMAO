#pragma once
#include <algorithm>
#include <cstddef>

namespace ViewportCacheBudget {
// Keep the LRU and the RNG sequence independent of storage format. This
// admission weight models the existing x64 two-tree OpenCV 4.11 allocation.
// Each tree has 2N-1 nodes. Each 8 KiB pool block has an 8-byte link and
// holds 255 aligned nodes. Report actual owned bytes separately.
inline std::size_t FloatTreeWeight(std::size_t rows) {
    if (!rows) return 0;
    const auto nodes = 2 * (2 * rows - 1);
    return nodes * 32 + (nodes - 1) / 255 * 24 + rows * sizeof(int);
}

// Reserve the known lower bound, but only if there is also room for
// the index. Two 32-byte aligned nodes per row per tree, block
// padding and the shared 4-byte row index fit in 136 B/row for
// two trees or 272 for four in the bundled x64 OpenCV. Admission
// uses the float equivalent even when the stored index is smaller.
inline std::size_t Reservation(std::size_t rows, std::size_t columns, std::size_t pointBytes,
                               std::size_t budget, std::size_t trees = 4) {
    const auto perRow = columns * sizeof(float) + pointBytes;
    const std::size_t indexBound = trees == 2 ? 136 : 272;
    return rows <= budget / (perRow + indexBound) ? rows * perRow : 0;
}

// A zero budget is the isolated single-entry mode.
template<class Cache, class Weight>
std::size_t MakeRoom(Cache& entries, std::size_t& held, std::size_t incoming,
                     std::size_t budget, std::size_t limit, Weight weight) {
    if (budget && incoming > budget) return 0;
    const auto before = entries.size();
    while (!entries.empty() && (!budget || held > budget - incoming || entries.size() >= limit)) {
        auto oldest = std::min_element(entries.begin(), entries.end(),
            [](const auto& a, const auto& b) { return a.second.lastUsed < b.second.lastUsed; });
        held -= weight(oldest->second);
        entries.erase(oldest);
    }
    return before - entries.size();
}

template<class Cache>
std::size_t MakeRoom(Cache& entries, std::size_t& held, std::size_t incoming,
                     std::size_t budget, std::size_t limit) {
    return MakeRoom(entries, held, incoming, budget, limit, [](const auto& entry) { return entry.bytes; });
}
} // namespace ViewportCacheBudget
