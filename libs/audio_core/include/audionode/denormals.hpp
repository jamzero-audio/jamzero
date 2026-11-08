#pragma once

#include <cstdint>

#if defined(__SSE__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace audionode {

// Flushes denormal floats to zero inside a scope: recurrent networks decay into denormals on silence,
// which is very slow on x86 and ARM. RISC-V cores handle denormals in hardware, so nothing is changed there.
class ScopedNoDenormals {
public:
    ScopedNoDenormals() noexcept {
#if defined(__SSE__) || defined(_M_X64)
        saved_ = _mm_getcsr();
        _mm_setcsr(saved_ | 0x8040u);  // FTZ | DAZ
#elif defined(__aarch64__)
        uint64_t fpcr;
        asm volatile("mrs %0, fpcr" : "=r"(fpcr));
        saved_ = fpcr;
        asm volatile("msr fpcr, %0" : : "r"(fpcr | (1ull << 24)));  // FZ
#endif
    }

    ~ScopedNoDenormals() {
#if defined(__SSE__) || defined(_M_X64)
        _mm_setcsr(static_cast<unsigned int>(saved_));
#elif defined(__aarch64__)
        asm volatile("msr fpcr, %0" : : "r"(saved_));
#endif
    }

    ScopedNoDenormals(const ScopedNoDenormals&) = delete;
    ScopedNoDenormals& operator=(const ScopedNoDenormals&) = delete;

private:
    uint64_t saved_ = 0;
};

}  // namespace audionode
