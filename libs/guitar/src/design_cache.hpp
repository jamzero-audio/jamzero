#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace jamzero::guitar {

// 128-bit fingerprint of the inputs of a load-time computation (two independent 64-bit hashes of the same bytes)
struct ContentKey {
    uint64_t a = 0xcbf29ce484222325ull;  // FNV-1a
    uint64_t b = 0x9e3779b97f4a7c15ull;  // multiply-xorshift
    bool operator==(const ContentKey& o) const noexcept { return a == o.a && b == o.b; }

    // Adds raw bytes to the fingerprint
    ContentKey& add(const void* data, size_t size) noexcept {
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            a = (a ^ p[i]) * 0x100000001b3ull;
            b = (b ^ p[i]) * 0xff51afd7ed558ccdull;
            b ^= b >> 29;
        }
        return *this;
    }
    template <typename T>
    ContentKey& add(const std::vector<T>& v) noexcept {
        const uint64_t n = v.size();
        add(&n, sizeof(n));
        return add(v.data(), v.size() * sizeof(T));
    }
    template <typename T>
    ContentKey& value(const T& v) noexcept { return add(&v, sizeof(v)); }
};

// Counters of every design cache together (tests and reports)
struct DesignCacheCounters {
    std::atomic<uint64_t> hits{0}, misses{0};
};
DesignCacheCounters& designCacheCounters() noexcept;

// Results of a load-time computation kept by the fingerprint of its inputs, so a model loaded again or shared by several
// presets is not computed twice. Bounded (least recently used goes first), thread-safe; control threads only, never audio.
template <typename V>
class DesignCache {
public:
    explicit DesignCache(size_t capacity) : capacity_(capacity) {}

    // The value computed for `key`, from the cache or from `compute()` (run outside the lock)
    template <typename F>
    V get(const ContentKey& key, F&& compute) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto it = entries_.begin(); it != entries_.end(); ++it) {
                if (it->first == key) {
                    entries_.splice(entries_.begin(), entries_, it);
                    designCacheCounters().hits.fetch_add(1, std::memory_order_relaxed);
                    return entries_.front().second;
                }
            }
        }
        designCacheCounters().misses.fetch_add(1, std::memory_order_relaxed);
        V value = compute();
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.emplace_front(key, value);
        while (entries_.size() > capacity_) entries_.pop_back();
        return value;
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
    }

private:
    size_t capacity_;
    std::mutex mutex_;
    std::list<std::pair<ContentKey, V>> entries_;
};

struct WaveNetRanges;

// The caches: NAM calibration ranges (by network and rate) and FIR amp filters (by the tables and knobs they come from)
DesignCache<WaveNetRanges>& waveNetCalibrationCache();
DesignCache<std::vector<float>>& firTapsCache();

// Empties every design cache and zeroes the counters (tests)
void clearDesignCaches();

}  // namespace jamzero::guitar
