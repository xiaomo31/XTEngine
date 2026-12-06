#include "engine/core/job_system.h"

#include <algorithm>
#include <memory>

namespace engine {

JobSystem::~JobSystem() { Shutdown(); }

void JobSystem::Initialize(uint32_t workerCount) {
    if (running_.load(std::memory_order_acquire)) return;
    if (workerCount == 0u) {
        const uint32_t hc = std::thread::hardware_concurrency();
        workerCount = std::clamp(hc > 1u ? hc - 1u : 1u, 1u, 8u);
    }
    running_.store(true, std::memory_order_release);
    workers_.reserve(workerCount);
    for (uint32_t i = 0; i < workerCount; ++i) {
        workers_.emplace_back([this]() { WorkerLoop(); });
    }
}

void JobSystem::Shutdown() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) return;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        queueCv_.notify_all();
    }
    for (auto& t : workers_) {
        if (t.joinable()) t.join();
    }
    workers_.clear();
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        queue_.clear();
    }
}

void JobSystem::Submit(std::function<void()> task, Counter* counter) {
    if (!task) return;
    if (!running_.load(std::memory_order_acquire)) {
        task();
        return;
    }
    if (counter) {
        counter->remaining.fetch_add(1u, std::memory_order_acq_rel);
    }
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        queue_.push_back({std::move(task), counter});
    }
    queueCv_.notify_one();
}

void JobSystem::Dispatch(uint32_t itemCount, uint32_t batchSize,
                         std::function<void(uint32_t begin, uint32_t end)> fn, Counter* counter) {
    if (itemCount == 0u || !fn) return;
    const uint32_t step = std::max(1u, batchSize);
    if (!running_.load(std::memory_order_acquire) || itemCount <= step) {
        fn(0u, itemCount);
        return;
    }
    auto sharedFn =
        std::make_shared<std::function<void(uint32_t, uint32_t)>>(std::move(fn));
    const uint32_t numBatches = (itemCount + step - 1u) / step;
    if (counter) {
        counter->remaining.fetch_add(numBatches, std::memory_order_acq_rel);
    }
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        for (uint32_t b = 0; b < numBatches; ++b) {
            const uint32_t begin = b * step;
            const uint32_t end = std::min(begin + step, itemCount);
            queue_.push_back({[sharedFn, begin, end]() { (*sharedFn)(begin, end); }, counter});
        }
    }
    queueCv_.notify_all();
}

bool JobSystem::TryRunOneJob() {
    QueuedJob job{};
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (queue_.empty()) return false;
        job = std::move(queue_.front());
        queue_.pop_front();
    }
    if (job.fn) {
        job.fn();
    }
    if (job.counter) {
        job.counter->remaining.fetch_sub(1u, std::memory_order_acq_rel);
    }
    return true;
}

void JobSystem::Wait(Counter& counter) {
    while (counter.remaining.load(std::memory_order_acquire) > 0u) {
        if (!TryRunOneJob()) {
            std::this_thread::yield();
        }
    }
}

void JobSystem::WorkerLoop() {
    while (true) {
        QueuedJob job{};
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [this]() {
                return !queue_.empty() || !running_.load(std::memory_order_acquire);
            });
            if (queue_.empty()) {
                if (!running_.load(std::memory_order_acquire)) break;
                continue;
            }
            job = std::move(queue_.front());
            queue_.pop_front();
        }
        if (job.fn) {
            job.fn();
        }
        if (job.counter) {
            job.counter->remaining.fetch_sub(1u, std::memory_order_acq_rel);
        }
    }
}

}  // namespace engine
