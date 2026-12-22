#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace jamzero::metrics {

// Relaxed atomic event counter
class Counter {
public:
    void add(uint64_t n = 1) noexcept { value_.fetch_add(n, std::memory_order_relaxed); }
    uint64_t get() const noexcept { return value_.load(std::memory_order_relaxed); }
    void reset() noexcept { value_.store(0, std::memory_order_relaxed); }

private:
    std::atomic<uint64_t> value_{0};
};

// Distribution summary of a set of samples
struct Summary {
    uint64_t count = 0;
    uint64_t dropped = 0;
    double min = 0;
    double mean = 0;
    double p50 = 0;
    double p95 = 0;
    double p99 = 0;
    double p999 = 0;
    double max = 0;
};

// Fixed-capacity sample store; add() never allocates and drops (counted) when full
class SampleRecorder {
public:
    explicit SampleRecorder(size_t capacity) : samples_(capacity) {}

    void add(double value) noexcept {
        const size_t i = count_.fetch_add(1, std::memory_order_relaxed);
        if (i >= samples_.size()) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        samples_[i] = value;
    }

    size_t size() const noexcept {
        const size_t n = count_.load(std::memory_order_acquire);
        return n < samples_.size() ? n : samples_.size();
    }
    void clear() noexcept {
        count_.store(0, std::memory_order_relaxed);
        dropped_.store(0, std::memory_order_relaxed);
    }

    // Computes min/mean/percentiles/max (not real-time safe)
    Summary summarize() const;

private:
    std::vector<double> samples_;
    std::atomic<size_t> count_{0};
    std::atomic<uint64_t> dropped_{0};
};

// Summarizes an arbitrary sample vector using nearest-rank percentiles
Summary summarize(std::vector<double> samples);

}  // namespace jamzero::metrics
