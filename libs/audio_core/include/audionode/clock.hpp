#pragma once

#include <cstdint>

namespace audionode {

// Monotonic time source (virtual in the simulator, hardware timer on the device)
class IClock {
public:
    virtual ~IClock() = default;
    virtual uint64_t nowNs() const noexcept = 0;
    // CPU cycle counter where available, otherwise 0
    virtual uint64_t cycles() const noexcept { return 0; }
};

}  // namespace audionode
