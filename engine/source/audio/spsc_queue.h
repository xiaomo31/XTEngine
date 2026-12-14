#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace engine::audio {

// ENG-C-09: Wait-free, lock-free Single-Producer Single-Consumer (SPSC) ring buffer.
// Capacity must be a power of two; zero dynamic allocation, zero mutexes.
template <typename T, size_t Capacity>
class LockFreeSpscQueue {
    static_assert((Capacity >= 2u) && ((Capacity & (Capacity - 1u)) == 0u),
                  "LockFreeSpscQueue Capacity must be a power of two >= 2");

public:
    LockFreeSpscQueue() = default;
    LockFreeSpscQueue(const LockFreeSpscQueue&) = delete;
    LockFreeSpscQueue& operator=(const LockFreeSpscQueue&) = delete;

    bool Push(const T& item) noexcept {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t next = (head + 1u) & kMask;
        if (next == tail_.load(std::memory_order_acquire)) {
            return false;  // Full
        }
        buffer_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool Pop(T& outItem) noexcept {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return false;  // Empty
        }
        outItem = buffer_[tail];
        tail_.store((tail + 1u) & kMask, std::memory_order_release);
        return true;
    }

    void Clear() noexcept {
        head_.store(0u, std::memory_order_relaxed);
        tail_.store(0u, std::memory_order_relaxed);
    }

    size_t SizeApprox() const noexcept {
        const size_t h = head_.load(std::memory_order_acquire);
        const size_t t = tail_.load(std::memory_order_acquire);
        return (h - t) & kMask;
    }

private:
    static constexpr size_t kMask = Capacity - 1u;
    alignas(64) std::atomic<size_t> head_{0u};
    alignas(64) std::atomic<size_t> tail_{0u};
    std::array<T, Capacity> buffer_{};
};

}  // namespace engine::audio
