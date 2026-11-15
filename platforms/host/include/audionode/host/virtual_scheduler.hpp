#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <queue>
#include <vector>

namespace audionode::host {

// Deterministic discrete-event scheduler on a virtual monotonic clock (nanoseconds).
// Events with equal timestamps run in insertion order, so runs are reproducible.
// schedule() may be called from another thread while the owner runs tasks (live audio: control thread vs audio thread).
class VirtualScheduler {
public:
    using Task = std::function<void()>;

    uint64_t nowNs() const noexcept { return now_.load(std::memory_order_relaxed); }

    // Schedules a task; times in the past are clamped to "now"
    void schedule(uint64_t atNs, Task task);

    // Runs the earliest pending task; returns false when idle
    bool runNext();

    // Runs every task due up to and including endNs, then advances the clock to endNs
    void runUntil(uint64_t endNs);

    size_t pending() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
    }

private:
    struct Entry {
        uint64_t time;
        uint64_t seq;
        Task task;
    };
    struct Later {
        bool operator()(const Entry& a, const Entry& b) const {
            return a.time != b.time ? a.time > b.time : a.seq > b.seq;
        }
    };

    mutable std::mutex mutex_;  // guards queue_ and seq_; never held while a task runs
    std::priority_queue<Entry, std::vector<Entry>, Later> queue_;
    std::atomic<uint64_t> now_{0};
    uint64_t seq_ = 0;
};

// Small reproducible PRNG (splitmix64); identical sequences on every platform and standard library
class DeterministicRng {
public:
    explicit DeterministicRng(uint64_t seed = 1) : state_(seed) {}
    uint64_t next() noexcept {
        uint64_t z = (state_ += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    // Uniform in [0, 1)
    double uniform() noexcept { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }

private:
    uint64_t state_;
};

}  // namespace audionode::host
