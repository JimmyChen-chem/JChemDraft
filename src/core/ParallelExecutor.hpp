// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <future>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <pthread/qos.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace xdc {

// Lightweight C++20 multi-core thread pool for parallelizing chemical topology analysis,
// SDF distance transforms, and lock-free thread-local GPU instance batch generation
// across Apple Silicon P-cores, Windows multi-core x86_64 CPUs, and Linux SMP.
class ParallelExecutor {
public:
    static ParallelExecutor& instance() {
        static ParallelExecutor pool;
        return pool;
    }

    uint32_t workerCount() const { return slotCount_; }

    // Explicit, idempotent pre-exit teardown: MUST be called before main() returns on Windows
    // so std::thread::join() never runs under the Windows PE loader / CRT static-destructor lock.
    void shutdown() {
        bool expected = false;
        if (!shutdownCalled_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            return;
        }
        {
            std::lock_guard<std::mutex> lk(mtx_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto& w : workers_) {
            if (w.joinable()) w.join();
        }
        workers_.clear();
    }

    // Splits [0, totalCount) into cache-friendly chunks across caller + worker threads
    // and waits for completion without blocking if totalCount <= minSerialThreshold.
    template <typename RangeFunc>
    void parallelForRange(size_t totalCount, size_t minSerialThreshold, RangeFunc&& fn) {
        if (totalCount == 0) return;
        if (shutdownCalled_.load(std::memory_order_acquire)) {
            fn(size_t(0), totalCount, size_t(0));
            return;
        }
        const size_t numThreads = static_cast<size_t>(slotCount_);
        if (totalCount <= minSerialThreshold || numThreads <= 1) {
            fn(size_t(0), totalCount, size_t(0));
            return;
        }

        const size_t numTasks = std::min(numThreads, (totalCount + 63) / 64);
        if (numTasks <= 1) {
            fn(size_t(0), totalCount, size_t(0));
            return;
        }

        const size_t chunk = (totalCount + numTasks - 1) / numTasks;
        size_t remaining = numTasks - 1;
        std::mutex doneMtx;
        std::condition_variable doneCv;
        std::exception_ptr capturedException;

        auto completeOneWorker = [&](std::exception_ptr ep = nullptr) {
            std::lock_guard<std::mutex> lk(doneMtx);
            if (ep && !capturedException) capturedException = ep;
            if (--remaining == 0) {
                doneCv.notify_one();
            }
        };

        for (size_t t = 1; t < numTasks; ++t) {
            size_t beginIdx = t * chunk;
            size_t endIdx = std::min(totalCount, beginIdx + chunk);
            if (beginIdx >= endIdx) {
                completeOneWorker();
                continue;
            }
            bool queued = enqueue([&, beginIdx, endIdx, t]() {
                std::exception_ptr workerErr;
                try {
                    fn(beginIdx, endIdx, t);
                } catch (...) {
                    workerErr = std::current_exception();
                }
                completeOneWorker(workerErr);
            });
            if (!queued) {
                std::exception_ptr inlineErr;
                try {
                    fn(beginIdx, endIdx, t);
                } catch (...) {
                    inlineErr = std::current_exception();
                }
                completeOneWorker(inlineErr);
            }
        }

        // Caller thread executes chunk 0 directly; ALWAYS drain workers before rethrowing!
        try {
            fn(size_t(0), std::min(totalCount, chunk), size_t(0));
        } catch (...) {
            std::lock_guard<std::mutex> lk(doneMtx);
            if (!capturedException) capturedException = std::current_exception();
        }

        {
            std::unique_lock<std::mutex> lk(doneMtx);
            doneCv.wait(lk, [&]() { return remaining == 0; });
        }
        if (capturedException) {
            std::rethrow_exception(capturedException);
        }
    }

private:
    ParallelExecutor() {
        unsigned int hc = std::thread::hardware_concurrency();
        unsigned int totalSlots = std::clamp(hc == 0 ? 4u : hc, 2u, 32u);
        unsigned int bgCount = totalSlots - 1u; // Caller participates as slot 0 -> zero oversubscription!
        workers_.reserve(bgCount);
        try {
            for (unsigned int i = 0; i < bgCount; ++i) {
                workers_.emplace_back([this]() { workerLoop(); });
            }
        } catch (...) {
            // Gracefully continue with whatever workers succeeded (+ caller thread)
        }
        slotCount_ = static_cast<uint32_t>(workers_.size() + 1u);
    }

    ~ParallelExecutor() {
        shutdown();
    }

    bool enqueue(std::function<void()> job) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (stop_) return false;
            jobs_.push(std::move(job));
        }
        cv_.notify_one();
        return true;
    }

    void workerLoop() {
#if defined(__APPLE__)
        // Hint XNU / Grand Central Dispatch to schedule frame & topology workers onto Apple Silicon P-cores
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
#elif defined(_WIN32)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif
        while (true) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lk(mtx_);
                cv_.wait(lk, [this]() { return stop_ || !jobs_.empty(); });
                if (stop_ && jobs_.empty()) return;
                job = std::move(jobs_.front());
                jobs_.pop();
            }
            job();
        }
    }

    std::mutex mtx_;
    std::condition_variable cv_;
    std::queue<std::function<void()>> jobs_;
    std::vector<std::thread> workers_;
    uint32_t slotCount_ = 1;
    std::atomic<bool> shutdownCalled_{false};
    bool stop_ = false;
};

} // namespace xdc
