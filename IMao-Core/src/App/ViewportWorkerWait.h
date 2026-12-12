#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

// The viewport worker owns the matchers. Keep them warm for quick reopens,
// then destroy them off the submission lock and sleep until work or shutdown.
template<class Ready, class Trim>
void WaitForViewportWork(std::condition_variable& condition, std::unique_lock<std::mutex>& lock,
    Ready ready, bool hasMatchers, Trim trim, std::chrono::milliseconds idle = std::chrono::seconds(30)) {
    if (hasMatchers && !condition.wait_for(lock, idle, ready)) {
        lock.unlock();
        trim();
        lock.lock();
    }
    condition.wait(lock, ready);
}
