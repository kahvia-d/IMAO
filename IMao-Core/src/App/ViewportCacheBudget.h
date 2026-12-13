#pragma once
#include <algorithm>
#include <cstddef>

namespace ViewportCacheBudget {
// Reserve the known lower bound, but only if there is also room for
// the index. Two 32-byte aligned nodes per row per tree, block
// padding and the shared 4-byte row index fit in 136 B/row for
// two trees or 272 for four in the bundled x64 OpenCV. Final
// admission always uses usedMemory().
inline std::size_t Reservation(std::size_t rows, std::size_t columns, std::size_t pointBytes,
                               std::size_t budget, std::size_t trees = 4) {
    const auto perRow = columns * sizeof(float) + pointBytes;
    const std::size_t indexBound = trees == 2 ? 136 : 272;
    return rows <= budget / (perRow + indexBound) ? rows * perRow : 0;
}

// A zero budget is the isolated single-entry mode.
template<class Cache>
std::size_t MakeRoom(Cache& entries, std::size_t& held, std::size_t incoming,
                     std::size_t budget, std::size_t limit) {
    if (budget && incoming > budget) return 0;
    const auto before = entries.size();
    while (!entries.empty() && (!budget || held > budget - incoming || entries.size() >= limit)) {
        auto oldest = std::min_element(entries.begin(), entries.end(),
            [](const auto& a, const auto& b) { return a.second.lastUsed < b.second.lastUsed; });
        held -= oldest->second.bytes;
        entries.erase(oldest);
    }
    return before - entries.size();
}
} // namespace ViewportCacheBudget
