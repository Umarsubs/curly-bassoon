// jobs.h - thread pool + parallel-for for engine work (asset cooking,
// culling, animation evaluation, physics islands). Header-only.
//
// Usage:
//   ne::JobSystem jobs;                 // hardware_concurrency-1 workers
//   auto f = jobs.Submit([] { ... });   // std::future<void>
//   jobs.ParallelFor(0, count, [&](int i) { ... });
//   jobs.WaitIdle();
//
// The calling thread participates in ParallelFor/WaitIdle work stealing
// is intentionally simple: one mutex queue, fine for coarse jobs.
#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <future>
#include <mutex>
#include <queue>
#include <thread>
#include <utility>
#include <vector>

namespace ne {

class JobSystem {
public:
    // workerCount 0 = hardware_concurrency-1 (main thread also works).
    explicit JobSystem(uint32_t workerCount = 0) {
        if (workerCount == 0) {
            uint32_t hw = std::thread::hardware_concurrency();
            workerCount = hw > 1 ? hw - 1 : 1;
        }
        workers_.reserve(workerCount);
        for (uint32_t i = 0; i < workerCount; ++i)
            workers_.emplace_back([this] { WorkerLoop(); });
    }
    ~JobSystem() { Shutdown(); }
    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    uint32_t WorkerCount() const { return (uint32_t)workers_.size(); }
    // Jobs queued + running (approx; for stats/debug overlay).
    int Pending() const { return pending_.load(std::memory_order_relaxed); }

    template <typename Fn>
    auto Submit(Fn&& fn) -> std::future<std::invoke_result_t<Fn>> {
        using R = std::invoke_result_t<Fn>;
        auto task = std::make_shared<std::packaged_task<R()>>(std::forward<Fn>(fn));
        std::future<R> fut = task->get_future();
        Enqueue([task] { (*task)(); });
        return fut;
    }

    // Fire-and-forget; exceptions are swallowed (log inside the job).
    void SubmitDetached(std::function<void()> fn) { Enqueue(std::move(fn)); }

    // Run fn(i) for i in [begin, end), split into grain-sized chunks.
    // Blocks until done; the caller executes chunks too.
    template <typename Fn>
    void ParallelFor(int begin, int end, Fn&& fn, int grain = 0) {
        int count = end - begin;
        if (count <= 0) return;
        if (grain <= 0)
            grain = std::max(1, count / (int)(workers_.size() + 1) / 4);
        if (count <= grain) { // not worth waking workers
            for (int i = begin; i < end; ++i) fn(i);
            return;
        }
        std::atomic<int> next{begin};
        std::atomic<int> remaining{0};
        std::mutex doneMutex;
        std::condition_variable doneCv;
        auto chunk = [&] {
            for (;;) {
                int start = next.fetch_add(grain, std::memory_order_relaxed);
                if (start >= end) break;
                int stop = std::min(start + grain, end);
                for (int i = start; i < stop; ++i) fn(i);
            }
            std::lock_guard<std::mutex> lock(doneMutex);
            if (--remaining == 0) doneCv.notify_one();
        };
        int helpers = (int)workers_.size();
        remaining.store(helpers + 1);
        for (int i = 0; i < helpers; ++i) Enqueue(chunk);
        chunk(); // caller participates
        std::unique_lock<std::mutex> lock(doneMutex);
        doneCv.wait(lock, [&] { return remaining.load() == 0; });
    }

    // Block until the queue is empty and no job is running.
    // Caller helps execute queued jobs while waiting.
    void WaitIdle() {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (pending_.load(std::memory_order_relaxed) == 0) return;
                if (queue_.empty()) {
                    idleCv_.wait(lock, [this] {
                        return !queue_.empty() ||
                               pending_.load(std::memory_order_relaxed) == 0;
                    });
                    continue;
                }
                job = std::move(queue_.front());
                queue_.pop();
            }
            RunJob(job);
        }
    }

    void Shutdown() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) return;
            stopping_ = true;
        }
        cv_.notify_all();
        for (auto& t : workers_)
            if (t.joinable()) t.join();
        workers_.clear();
    }

private:
    void Enqueue(std::function<void()> job) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) return; // dropped during shutdown
            queue_.push(std::move(job));
            pending_.fetch_add(1, std::memory_order_relaxed);
        }
        cv_.notify_one();
    }

    void RunJob(std::function<void()>& job) {
        try { job(); } catch (...) { /* packaged_task stores its own */ }
        if (pending_.fetch_sub(1, std::memory_order_relaxed) == 1) {
            std::lock_guard<std::mutex> lock(mutex_);
            idleCv_.notify_all();
        }
    }

    void WorkerLoop() {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (stopping_ && queue_.empty()) return;
                if (queue_.empty()) continue;
                job = std::move(queue_.front());
                queue_.pop();
            }
            RunJob(job);
        }
    }

    std::vector<std::thread> workers_;
    std::queue<std::function<void()>> queue_;
    std::mutex mutex_;
    std::condition_variable cv_;     // new work / stopping
    std::condition_variable idleCv_; // pending reached 0
    std::atomic<int> pending_{0};
    bool stopping_ = false;
};

// Process-wide pool, created on first use. Engine::Init sizes it via
// config "jobs.workers" by constructing its own instead when needed.
inline JobSystem& Jobs() {
    static JobSystem jobs;
    return jobs;
}

} // namespace ne
