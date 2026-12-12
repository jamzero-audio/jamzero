#pragma once

#include <cstddef>

namespace jamzero {

// One block of fast memory lent to the model that plays, for a platform whose main memory sits behind a cache shared with
// other work (the ESP32-P4: the screen's drawing evicts the model's history from it). Only one model runs at a time there,
// so the next one takes the block over and nothing is allocated twice on a change. No block (the default): nothing happens.
struct FastMemory {
    void* data = nullptr;  // 16-byte aligned
    std::size_t bytes = 0;
    const void* owner = nullptr;  // audio thread only: the model whose data it holds
};

inline FastMemory& fastMemory() noexcept {
    static FastMemory memory;
    return memory;
}

// At startup, before any audio: only on a platform where a single thread runs every model
inline void setFastMemory(void* data, std::size_t bytes) noexcept { fastMemory() = {data, bytes, nullptr}; }

}  // namespace jamzero
