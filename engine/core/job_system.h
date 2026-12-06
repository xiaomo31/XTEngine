#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace engine {

// E1: Multi-threaded Work-Helping Job System (zero external dependencies)
class JobSystem {
public:
    struct Counter {
        std::atomic<uint32_t> remaining{0};
    };

    JobSystem() = default;
    ~JobSystem();

    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    // workerCount == 0 chooses clamp(hardware_concurrency - 1, 1, 8)
    void Initialize(uint32_t workerCount = 0);
    void Shutdown();

    bool IsInitialized() const noexcept { return running_.load(std::memory_order_acquire); }
    uint32_t GetWorkerCount() const noexcept { return static_cast<uint32_t>(workers_.size()); }

    void Submit(std::function<void()> task, Counter* counter = nullptr);

    void Dispatch(uint32_t itemCount, uint32_t batchSize,
                  std::function<void(uint32_t begin, uint32_t end)> fn,
                  Counter* counter = nullptr);

    // Caller helps drain queued jobs while waiting -> guarantees deadlock-free nested Wait
    void Wait(Counter& counter);

private:
    struct QueuedJob {
        std::function<void()> fn;
        Counter* counter = nullptr;
    };

    void WorkerLoop();
    bool TryRunOneJob();

    std::atomic<bool> running_{false};
    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::deque<QueuedJob> queue_;
    std::vector<std::thread> workers_;
};

}  // namespace engine
