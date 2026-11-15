#pragma once

#include <cstdint>
#include <vector>

#include "audionode/dsp/biquad.hpp"

namespace audionode::dsp {

// Mono pitch shifter for a whammy: a variable-speed delay line whose read head jumps back or forward by whole periods
// of the signal (crossfaded, picked by waveform correlation) so it never runs into the write head. It needs no pitch
// detector: the jump is the first strong peak of the correlation. Ported from the motp project in single precision
// (the ESP32-P4 has no double FPU); the delay is a Q32.32 fixed-point number so tiny pitch steps do not vanish.
class PitchShifter {
public:
    // Allocates the delay line and the search buffers (not real-time safe); `minHz` is the lowest note that can be followed
    bool prepare(uint32_t sampleRate, float minHz = 40.0f);
    // Empties the delay line
    void reset();

    // Shifts a block in place; the pitch ratio (2 = one octave up) moves linearly from `ratioStart` to `ratioEnd`
    void process(float* samples, uint32_t frames, float ratioStart, float ratioEnd) noexcept;

    // Current distance between the read and write heads, i.e. the latency of the shifted signal
    float delaySamples() const noexcept { return static_cast<float>(current_) * (1.0f / 4294967296.0f); }
    // Largest delay the line can reach
    float maxDelaySamples() const noexcept { return static_cast<float>(capacity_) - 8.0f; }

private:
    float at(int delay) const noexcept { return buffer_[static_cast<size_t>((write_ - delay) & mask_)]; }
    float read(int64_t delayQ) const noexcept;
    float coarseAt(int delay) const noexcept { return coarse_[static_cast<size_t>((coarseWrite_ - delay) & coarseMask_)]; }
    void updateFilters(float ratio) noexcept;
    void maybeSplice(float speed, bool upward) noexcept;
    // Delay of the read head after jumping from `from` by [minJump, maxJump]; `score` is the correlation of the match (0..1)
    float findJump(int from, bool backwards, int minJump, int maxJump, int length, float& score) noexcept;
    float correlate(int from, int delay, int ahead, int behind, float refEnergy) const noexcept;

    uint32_t sampleRate_ = 48000;
    int maxPeriod_ = 1200;     // longest period followed (samples)
    int minCrossfade_ = 48;
    int maxCrossfade_ = 576;
    int corrLength_ = 480;     // samples compared by the correlation
    int capacity_ = 0;
    int mask_ = 0;
    int write_ = 0;
    std::vector<float> buffer_;

    // Four-times decimated copy for the wide search (box average, enough for a correlation peak)
    static constexpr int kDecimation = 4;
    std::vector<float> coarse_;
    int coarseMask_ = 0;
    int coarseWrite_ = 0;
    int phase_ = 0;          // samples since the last complete group
    float groupSum_ = 0.0f;
    std::vector<float> scores_;

    // Anti-alias lowpass tracking the upward ratio (4th order Butterworth)
    BiquadCoeffs lowpass_[2];
    BiquadState lowpassState_[2];
    float filterRatio_ = -1.0f;

    std::vector<float> fadeTable_;  // raised cosine, 0..1

    int64_t current_ = 0;   // delay of the read head, Q32.32 samples
    int64_t previous_ = 0;  // delay of the head being faded out
    int fadeLength_ = 0;
    int fadePos_ = 0;
    int cooldown_ = 0;      // samples before the next search after a poor match
    int jumpGuess_ = 288;   // size of the last jump: how long to wait before the next one when the head moves away
};

}  // namespace audionode::dsp
