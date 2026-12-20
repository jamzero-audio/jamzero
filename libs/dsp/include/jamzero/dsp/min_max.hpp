#pragma once

namespace jamzero::dsp {

// Smaller and larger of two floats (no NaN) without a branch: GCC makes one out of std::min on the ESP32-P4, whose FPU has
// both operations, and a taken branch costs about 5 cycles there
#if defined(__riscv)
inline float lower(float a, float b) noexcept { return __builtin_fminf(a, b); }
inline float upper(float a, float b) noexcept { return __builtin_fmaxf(a, b); }
#else
inline float lower(float a, float b) noexcept { return a < b ? a : b; }
inline float upper(float a, float b) noexcept { return a > b ? a : b; }
#endif

}  // namespace jamzero::dsp
