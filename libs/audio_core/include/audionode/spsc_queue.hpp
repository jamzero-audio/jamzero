#pragma once

#include <atomic>
#include <cstddef>
#include <vector>

namespace audionode {

// Bounded lock-free single-producer/single-consumer queue; storage is allocated once at construction
template <typename T>
class SpscQueue {
public:
    explicit SpscQueue(size_t minCapacity) {
        size_t cap = 2;
        while (cap < minCapacity) cap <<= 1;
        buffer_.resize(cap);
        mask_ = cap - 1;
    }

    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    size_t capacity() const noexcept { return buffer_.size(); }

    // Producer side; returns false when full
    bool tryPush(const T& value) noexcept {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t tail = tail_.load(std::memory_order_acquire);
        if (head - tail >= buffer_.size()) return false;
        buffer_[head & mask_] = value;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    // Consumer side; returns false when empty
    bool tryPop(T& out) noexcept {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t head = head_.load(std::memory_order_acquire);
        if (head == tail) return false;
        out = buffer_[tail & mask_];
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    // Approximate number of queued items (exact when called from either endpoint)
    size_t size() const noexcept {
        return head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire);
    }

private:
    std::vector<T> buffer_;
    size_t mask_ = 0;
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

}  // namespace audionode
