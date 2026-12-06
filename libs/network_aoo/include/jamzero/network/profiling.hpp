#pragma once

#include <atomic>

namespace jamzero::network {

// The network thread's time per part (AooSession::profile, AudioNode::pumpProfile, the seals and opens, the transport's
// sends): on by default; off, no clock is read and no counter of time is touched (on the ESP32-P4 the clock reads and the
// 64-bit atomics cost about 6% of core 0 in a room of two). Counts of packets stay.
inline std::atomic<bool> gProfiling{true};
inline void setProfiling(bool on) noexcept { gProfiling.store(on, std::memory_order_relaxed); }
inline bool profiling() noexcept { return gProfiling.load(std::memory_order_relaxed); }

}  // namespace jamzero::network
