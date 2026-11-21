#pragma once

#include <array>
#include <cstdint>
#include <vector>

// Filter design of the FIR amp: gain tables of a profile -> FIR taps. Runs at load time on the control thread, in single
// precision (the ESP32-P4 has no double FPU). The constants are those of the reference model the golden fixtures come from.
namespace audionode::guitar::firamp {

constexpr int kBins = 256;              // values of a table: bin k at k * kTableRate / 512 Hz (86.13 Hz apart), bin 0 = DC
constexpr uint32_t kTableRate = 44100;  // rate at which the tables are defined and the taps are designed
constexpr int kPreTaps = 256;           // length of the filter before the tube stage, at kTableRate
constexpr int kPostTaps = 512;          // length of the filter after the tube stage, at kTableRate
constexpr int kPreFirstCall = 10;       // step-size schedule of the two designs (the pass that starts each filter)
constexpr int kPostFirstCall = 4;

using Table = std::array<float, kBins>;

// Cab table after the cab parameters High Shift, Low Shift and Character (positions 0..1, 0.5 = neutral)
Table shapeCab(const Table& cab, float highShift, float lowShift, float character);

// Taps (512 values at kTableRate, zeros after `length`) of the filter whose response follows `target` at the bin centres:
// minimum phase of the smoothed table, cut to `length` with a fade, then about 220 passes that pull the response of the cut
// filter back to the target
std::vector<float> designFir(const Table& target, int length, int firstCall);

// The first `length` taps (designed at kTableRate) as a filter that runs at `sampleRate` (44100 = unchanged): same response
// below 20 kHz with about one sample of delay, nothing above 22.05 kHz
std::vector<float> convertTaps(const std::vector<float>& taps, int length, uint32_t sampleRate);

}  // namespace audionode::guitar::firamp
