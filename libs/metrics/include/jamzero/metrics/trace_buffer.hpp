#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "jamzero/metrics/event_types.hpp"

namespace jamzero::metrics {

constexpr uint32_t kNoStream = 0xFFFFFFFFu;

// One trace record; fixed size so recording never allocates
struct TraceEvent {
    uint64_t timestampNs = 0;
    uint64_t cycles = 0;
    uint32_t blockId = 0;
    uint32_t streamId = kNoStream;
    uint32_t data = 0;
    uint16_t nodeId = 0;
    EventType type = EventType::AUDIO_DMA_READY;
    uint8_t core = 0;
};

// Preallocated multi-producer trace buffer; events are dropped (and counted) when full
class TraceBuffer {
public:
    explicit TraceBuffer(size_t capacity) : events_(capacity) {}

    TraceBuffer(const TraceBuffer&) = delete;
    TraceBuffer& operator=(const TraceBuffer&) = delete;

    // Real-time safe: one atomic increment and one struct copy
    void record(const TraceEvent& event) noexcept {
        const size_t index = next_.fetch_add(1, std::memory_order_relaxed);
        if (index >= events_.size()) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        events_[index] = event;
    }

    // Convenience wrapper over record()
    void record(EventType type, uint64_t timestampNs, uint16_t nodeId, uint32_t blockId,
                uint32_t streamId = kNoStream, uint32_t data = 0, uint8_t core = 0,
                uint64_t cycles = 0) noexcept {
        TraceEvent e;
        e.type = type;
        e.timestampNs = timestampNs;
        e.nodeId = nodeId;
        e.blockId = blockId;
        e.streamId = streamId;
        e.data = data;
        e.core = core;
        e.cycles = cycles;
        record(e);
    }

    size_t capacity() const noexcept { return events_.size(); }
    size_t size() const noexcept {
        const size_t n = next_.load(std::memory_order_acquire);
        return n < events_.size() ? n : events_.size();
    }
    uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

    // Only valid while no producer is recording
    const TraceEvent& at(size_t index) const noexcept { return events_[index]; }
    void clear() noexcept {
        next_.store(0, std::memory_order_relaxed);
        dropped_.store(0, std::memory_order_relaxed);
    }

private:
    std::vector<TraceEvent> events_;
    std::atomic<size_t> next_{0};
    std::atomic<uint64_t> dropped_{0};
};

}  // namespace jamzero::metrics
