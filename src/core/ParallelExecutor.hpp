// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_map>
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

// C++20 multi-core scheduler split into a foreground frame/topology lane and a separate
// lower-priority background lane (image decoding, clipboard staging, export prep) within the
// same total CPU budget so background jobs do not saturate interactive frame workers.
class ParallelExecutor {
public:
    static ParallelExecutor& instance() {
        static ParallelExecutor pool;
        return pool;
    }

    uint32_t workerCount() const { return slotCount_; }
    uint32_t backgroundWorkerCount() const { return bgWorkerCount_; }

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

        {
            std::lock_guard<std::mutex> lk(bgMtx_);
            bgStop_ = true;
            while (!bgJobs_.empty()) bgJobs_.pop();
            bgCoalesced_.clear();
            bgCoalescedOrder_.clear();
        }
        bgCv_.notify_all();
        for (auto& w : bgWorkers_) {
            if (w.joinable()) w.join();
        }
        bgWorkers_.clear();
        bgWorkerCount_ = 0;
    }

    // Dispatches an asynchronous lower-priority job onto the reserved background lane.
    // Returns false if shutdown has begun, no background worker started, or the bounded queue is full.
    bool enqueueBackground(std::function<void()> job) {
        if (!job || shutdownCalled_.load(std::memory_order_acquire)) return false;
        {
            std::lock_guard<std::mutex> lk(bgMtx_);
            if (bgStop_ || bgWorkers_.empty() || bgJobs_.size() >= kMaxBackgroundQueue) return false;
            bgJobs_.push(std::move(job));
        }
        bgCv_.notify_one();
        return true;
    }

    // Dispatches a coalesced background job keyed by slotKey: if an unstarted job for slotKey is
    // already queued, replaces it in place instead of piling up redundant work.
    bool enqueueBackgroundCoalesced(uint64_t slotKey, std::function<void()> job) {
        if (!job || shutdownCalled_.load(std::memory_order_acquire)) return false;
        {
            std::lock_guard<std::mutex> lk(bgMtx_);
            if (bgStop_ || bgWorkers_.empty()) return false;
            auto it = bgCoalesced_.find(slotKey);
            if (it == bgCoalesced_.end()) {
                if (bgCoalesced_.size() >= kMaxBackgroundQueue) return false;
                bgCoalescedOrder_.push_back(slotKey);
                bgCoalesced_.emplace(slotKey, std::move(job));
            } else {
                it->second = std::move(job);
            }
        }
        bgCv_.notify_one();
        return true;
    }

    // Splits [0, totalCount) into cache-friendly chunks across caller + foreground worker threads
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

        // Caller thread executes chunk 0 directly; ALWAYS drain workers before rethrowing.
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
    static constexpr size_t kMaxBackgroundQueue = 64;

    ParallelExecutor() {
        unsigned int hc = std::thread::hardware_concurrency();
        unsigned int totalBudget = std::clamp(hc == 0 ? 4u : hc, 2u, 32u);
        unsigned int bgLane = (totalBudget >= 6u) ? 2u : 1u;
        // Reserve CPU budget for both lanes without oversubscribing hardware threads.
        unsigned int fgWorkers = (totalBudget > bgLane + 1u) ? (totalBudget - 1u - bgLane) : 1u;

        workers_.reserve(fgWorkers);
        try {
            for (unsigned int i = 0; i < fgWorkers; ++i) {
                workers_.emplace_back([this]() { workerLoop(); });
            }
        } catch (...) {
        }
        slotCount_ = static_cast<uint32_t>(workers_.size() + 1u);

        bgWorkers_.reserve(bgLane);
        try {
            for (unsigned int i = 0; i < bgLane; ++i) {
                bgWorkers_.emplace_back([this]() { backgroundLoop(); });
            }
        } catch (...) {
        }
        bgWorkerCount_ = static_cast<uint32_t>(bgWorkers_.size());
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

    void backgroundLoop() {
#if defined(__APPLE__)
        pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#elif defined(_WIN32)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
        while (true) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lk(bgMtx_);
                bgCv_.wait(lk, [this]() {
                    return bgStop_ || !bgJobs_.empty() || !bgCoalescedOrder_.empty();
                });
                if (bgStop_ && bgJobs_.empty() && bgCoalescedOrder_.empty()) return;
                if (!bgJobs_.empty()) {
                    job = std::move(bgJobs_.front());
                    bgJobs_.pop();
                } else {
                    const uint64_t key = bgCoalescedOrder_.front();
                    bgCoalescedOrder_.pop_front();
                    auto it = bgCoalesced_.find(key);
                    if (it != bgCoalesced_.end()) {
                        job = std::move(it->second);
                        bgCoalesced_.erase(it);
                    }
                }
            }
            if (!job) continue;
            try {
                job();
            } catch (...) {
            }
        }
    }

    std::mutex mtx_;
    std::condition_variable cv_;
    std::queue<std::function<void()>> jobs_;
    std::vector<std::thread> workers_;
    uint32_t slotCount_ = 1;

    std::mutex bgMtx_;
    std::condition_variable bgCv_;
    std::queue<std::function<void()>> bgJobs_;
    std::deque<uint64_t> bgCoalescedOrder_;
    std::unordered_map<uint64_t, std::function<void()>> bgCoalesced_;
    std::vector<std::thread> bgWorkers_;
    uint32_t bgWorkerCount_ = 0;

    std::atomic<bool> shutdownCalled_{false};
    bool stop_ = false;
    bool bgStop_ = false;
};

} // namespace xdc
