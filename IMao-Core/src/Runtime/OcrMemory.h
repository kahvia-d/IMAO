#pragma once
#include <chrono>
#include <cstdint>
#include <mutex>

// One model is owned by the serialized coordinate runtime. The diagnostics worker
// only sees a copy of the counters, never a pointer into ORT or a mutable Mat.
namespace OcrMemory {
using Clock = std::chrono::steady_clock;
struct Snapshot {
    const char* status = "idle";
    uint64_t input = 0, workspace = 0;
    uint64_t inUse = 0, maxInUse = 0, totalAllocated = 0;
    Clock::time_point sampled{};
};
inline std::mutex gate;
inline Snapshot latest;
inline void Publish(const Snapshot& sample) {
    std::scoped_lock lock(gate);
    latest = sample;
}
inline Snapshot Read() {
    std::scoped_lock lock(gate);
    return latest;
}
}
