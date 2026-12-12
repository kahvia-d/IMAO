#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

// Use the same mutex as the pixel swap. Arrivals between Read and wait are
// observable via the sequence even when their notification is already past.
inline bool WaitForWgcAdvance(std::mutex& mutex, std::condition_variable& changed,
    const std::atomic_bool& closed, const std::uint64_t& current, std::uint64_t consumed,
    std::chrono::steady_clock::time_point deadline) {
    std::unique_lock lock(mutex);
    changed.wait_until(lock, deadline, [&] { return closed.load() || current > consumed; });
    return !closed.load() && current > consumed;
}
