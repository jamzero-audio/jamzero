#pragma once

#include <array>

#include "jamzero/dsp/biquad.hpp"

namespace jamzero::guitar::firamp {

constexpr int kMostOver = 16;  // largest oversampling of the curve

// Saturation curve: straight up to the knee, a parabola up to the top, then flat; each polarity has its own
struct Curve {
    float kneeUp = 1.0f, topUp = 1.0f, bendUp = 0.0f;
    float kneeDown = 1.0f, topDown = 1.0f, bendDown = 0.0f;
};

// Two low-passes (biquads in series) that run over the oversampled values of one sample and give the last output only.
// Their four states and that output are linear in the states before and the values, so one sample is a single step
// (the same filter: nothing is approximated) instead of one step per value that waits for the one before.
struct Decimator {
    std::array<std::array<float, 4>, 4> fromState{};          // [new state][old state]
    std::array<std::array<float, 4>, kMostOver> fromValue{};  // [value][new state]
    std::array<float, 3> output{};                            // of the second state of each low-pass and of the last value
    static Decimator design(const dsp::BiquadCoeffs& first, const dsp::BiquadCoeffs& second, int over) noexcept;
};

// A value that moves along a straight line: at + step x t
struct Ramp {
    float at = 0.0f, step = 0.0f;
};

// One sample after the other through the oversampled curve and the low-passes, y[0..kSamples): `drive` and `undo` (its
// inverse) move along one line over all the values of the call, the input along one from each sample to the next, starting
// at `before`. Without `second` the curve takes `first` at 16 times the rate; with it, both at 8 times, their outputs added.
constexpr int kSamples = 4;
void runStage(const Curve& curve, const Decimator& filter, std::array<float, 4>& state, Ramp drive, Ramp undo,
              const float* first, const float* second, std::array<float, 2>& before, float* y) noexcept;

// A platform's own runStage() for one input (no Clarity), installed once before audio; the portable one is the reference,
// the outputs agree within rounding. nullptr: the portable one again
using StageKernel = void (*)(const Curve& curve, const Decimator& filter, std::array<float, 4>& state, Ramp drive, Ramp undo,
                             const float* input, float& before, float* y);
void setStageKernel(StageKernel kernel) noexcept;

}  // namespace jamzero::guitar::firamp
