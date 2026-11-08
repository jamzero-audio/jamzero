#pragma once

#include <cstdint>
#include <vector>

namespace audionode::testkit {

using Signal = std::vector<float>;

double rms(const Signal& s, size_t begin = 0, size_t end = SIZE_MAX);
double peak(const Signal& s, size_t begin = 0, size_t end = SIZE_MAX);
double maxAbsDiff(const Signal& a, const Signal& b);

// Signal-to-error ratio of `test` against `reference` in dB (higher is closer)
double snrDb(const Signal& reference, const Signal& test);

// Amplitude of a single frequency component (Goertzel), same scale as a sine's amplitude
double toneAmplitude(const Signal& s, double freqHz, uint32_t sampleRate, size_t begin = 0, size_t end = SIZE_MAX);

// Lag (in samples, test delayed vs reference) with the strongest cross-correlation within +-maxLag
int64_t bestLag(const Signal& reference, const Signal& test, int64_t maxLag);

// Stable 64-bit hash of the exact sample bits, used to compare runs for reproducibility
uint64_t hashSignal(const Signal& s);

}  // namespace audionode::testkit
