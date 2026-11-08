#pragma once

#include <cstdint>

namespace audionode::testkit {

// Global allocation counter backed by a replaced operator new/delete (link audionode::alloc_guard).
// Used to prove that audio-thread code paths perform no heap allocation.
class AllocGuard {
public:
    AllocGuard();
    ~AllocGuard();

    // Allocations made by any thread since this guard was created
    uint64_t allocations() const;

private:
    uint64_t start_;
};

}  // namespace audionode::testkit
