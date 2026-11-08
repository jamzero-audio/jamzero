#include "audionode/testkit/signals.hpp"

#include <cmath>

namespace audionode::testkit {

namespace {
constexpr double kTwoPi = 6.283185307179586476925286766559;
}

Signal makeSilence(size_t frames) { return Signal(frames, 0.0f); }

Signal makeSine(double freqHz, double amplitude, uint32_t sampleRate, size_t frames, double phase) {
    Signal s(frames);
    for (size_t i = 0; i < frames; ++i) {
        s[i] = static_cast<float>(amplitude * std::sin(kTwoPi * freqHz * static_cast<double>(i) / sampleRate + phase));
    }
    return s;
}

Signal makeImpulse(size_t frames, size_t position, float amplitude) {
    Signal s(frames, 0.0f);
    if (position < frames) s[position] = amplitude;
    return s;
}

Signal makeNoise(double amplitude, size_t frames, uint64_t seed) {
    Signal s(frames);
    uint64_t state = seed ? seed : 0x9E3779B97F4A7C15ull;
    for (size_t i = 0; i < frames; ++i) {
        // xorshift64*
        state ^= state >> 12;
        state ^= state << 25;
        state ^= state >> 27;
        const uint64_t r = state * 0x2545F4914F6CDD1Dull;
        const double u = static_cast<double>(r >> 11) * (1.0 / 9007199254740992.0);
        s[i] = static_cast<float>(amplitude * (2.0 * u - 1.0));
    }
    return s;
}

Signal makeSweep(double f0, double f1, double amplitude, uint32_t sampleRate, size_t frames) {
    Signal s(frames);
    const double duration = static_cast<double>(frames) / sampleRate;
    const double k = std::log(f1 / f0);
    for (size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / sampleRate;
        const double phase = kTwoPi * f0 * duration / k * (std::exp(t / duration * k) - 1.0);
        s[i] = static_cast<float>(amplitude * std::sin(phase));
    }
    return s;
}

}  // namespace audionode::testkit
