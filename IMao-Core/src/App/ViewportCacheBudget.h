#pragma once
#include <algorithm>
#include <cstddef>

namespace ViewportCacheBudget {
// Reserve the known lower bound, but only if there is also room for
// the index. Four binary trees, two 32-byte aligned nodes per row
// per tree plus row indices and block padding fit within 272 B/row
// for the bundled x64 OpenCV. Final admission always uses usedMemory().
inline std::size_t Reservation(std::size_t rows, std::size_t columns, std::size_t pointBytes, std::size_t budget) {
    const auto perRow = columns * sizeof(float) + pointBytes;
    return rows <= budget / (perRow + 272) ? rows * perRow : 0;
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
