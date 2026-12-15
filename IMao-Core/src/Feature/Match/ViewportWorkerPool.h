#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../../Runtime/ThreadPriority.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>

// One producer, the viewport worker. Each participant drains the same
// work queue, so the caller can finish a batch without waiting for a
// helper that hasn't been scheduled yet. No task survives Run().
class ViewportWorkerPool {
    using Job = std::function<void(unsigned)>;
    struct Helper {
        std::condition_variable wake;
        bool pending = false;
        std::jthread thread;
    };
    std::mutex mutex_;
    std::condition_variable done_;
    std::array<Helper, 3> helpers_;
    const Job* job_ = nullptr;
    std::exception_ptr failure_;
    unsigned active_ = 0;
    bool stopping_ = false;

    void Serve(unsigned id) {
        auto& self = helpers_[id - 1];
        std::unique_lock lock(mutex_);
        for (;;) {
            self.wake.wait(lock, [&] { return stopping_ || self.pending; });
            if (stopping_) return;
            self.pending = false;
            const auto* job = job_;
            ++active_;
            lock.unlock();
            std::exception_ptr error;
            try { (*job)(id); } catch (...) { error = std::current_exception(); }
            lock.lock();
            if (error && !failure_) failure_ = error;
            if (--active_ == 0) done_.notify_one();
        }
    }

public:
#ifdef IMAO_TEST_SURF_CHUNK_CLAIM
    // Only the standalone SURF test executable can control worker interleaving.
    std::function<void(int)> onChunkClaim;
#endif
    template<class Function>
    void RunBatches(unsigned participants, int rows, int grain, const Function& process) {
        std::atomic<int> next{0};
        Run(participants, [&](unsigned) {
            for (;;) {
                const int first = next.fetch_add(grain, std::memory_order_relaxed);
                if (first >= rows) break;
                process(first, (std::min)(grain, rows - first));
            }
        });
    }

    ~ViewportWorkerPool() { Trim(); }
    bool HasHelpers() const { return helpers_[0].thread.joinable(); }

    // Only called between batches, on idle trim or worker shutdown.
    void Trim() {
        {
            std::scoped_lock lock(mutex_);
            stopping_ = true;
        }
        for (auto& helper : helpers_) helper.wake.notify_one();
        for (auto& helper : helpers_) if (helper.thread.joinable()) helper.thread.join();
        stopping_ = false;
    }

    void Run(unsigned participants, const Job& drain) {
        if (participants == 1) return drain(0);
        if (!participants || participants > helpers_.size() + 1)
            throw std::invalid_argument("Invalid viewport worker count");
        std::unique_lock lock(mutex_);
        // Finish thread creation before publishing the stack-owned job.
        for (unsigned i = 1; i < participants; ++i) {
            auto& helper = helpers_[i - 1];
            if (!helper.thread.joinable()) {
                helper.thread = std::jthread([this, i] { Serve(i); });
                ThreadPriority::MakeBackground(helper.thread);
            }
        }
        job_ = &drain;
        for (unsigned i = 1; i < participants; ++i) {
            auto& helper = helpers_[i - 1];
            helper.pending = true;
            helper.wake.notify_one();
        }
        lock.unlock();
        std::exception_ptr error;
        try { drain(0); } catch (...) { error = std::current_exception(); }
        lock.lock();
        for (auto& helper : helpers_) helper.pending = false;
        job_ = nullptr;
        done_.wait(lock, [&] { return !active_; });
        if (!error) error = failure_;
        failure_ = nullptr;
        if (error) std::rethrow_exception(error);
    }
};
