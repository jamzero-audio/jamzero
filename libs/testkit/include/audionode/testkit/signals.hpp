#pragma once

#include <cstdint>
#include <vector>

namespace audionode::testkit {

using Signal = std::vector<float>;

Signal makeSilence(size_t frames);
Signal makeSine(double freqHz, double amplitude, uint32_t sampleRate, size_t frames, double phase = 0.0);
// Single-sample impulse at the given position
Signal makeImpulse(size_t frames, size_t position = 0, float amplitude = 1.0f);
// Deterministic white noise (own PRNG, identical on every platform)
Signal makeNoise(double amplitude, size_t frames, uint64_t seed);
// Logarithmic sweep from f0 to f1
Signal makeSweep(double f0, double f1, double amplitude, uint32_t sampleRate, size_t frames);

}  // namespace audionode::testkit
