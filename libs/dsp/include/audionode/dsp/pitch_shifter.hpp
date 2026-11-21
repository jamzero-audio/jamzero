#pragma once

#include <cstdint>
#include <vector>

#include "audionode/dsp/biquad.hpp"

namespace audionode::dsp {

// Mono pitch shifter for a whammy: a variable-speed delay line whose read head jumps back or forward by one period
// of what is played (picked by waveform correlation, the first strong peak, so no pitch detector) and never runs into
// the write head. The fade to the new head lasts until the next jump is due, and a pick attack well above what was
// ringing brings the head back next to the write head. Ported from the motp project in single precision (the ESP32-P4
// has no double FPU); the delay is a Q32.32 fixed-point number so tiny pitch steps do not vanish.
class PitchShifter {
public:
    // Allocates the delay line and the search buffers (not real-time safe); `minHz` is the lowest note that can be followed
    bool prepare(uint32_t sampleRate, float minHz = 40.0f);
    // Empties the delay line
    void reset();

    // Shifts a block in place; the pitch ratio (2 = one octave up) moves linearly from `ratioStart` to `ratioEnd`
    void process(float* samples, uint32_t frames, float ratioStart, float ratioEnd) noexcept;

    // Latency of the shifted signal: the distance between the read and write heads, weighted by the fade while two heads play
    float delaySamples() const noexcept {
        const float now = static_cast<float>(current_) * (1.0f / 4294967296.0f);
        if (fadePos_ >= fadeLength_) return now;
        const float g = static_cast<float>(fadePos_) / static_cast<float>(fadeLength_);
        return now * g + static_cast<float>(previous_) * (1.0f / 4294967296.0f) * (1.0f - g);
    }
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
    void splice(float target, int fade) noexcept;
    void attack(float speed, bool upward) noexcept;
    float correlate(int from, int delay, int ahead, int behind, float refEnergy) const noexcept;

    uint32_t sampleRate_ = 48000;
    int maxPeriod_ = 1200;     // longest period followed (samples)
    int shortestJump_ = 120;   // 2.5 ms: a jump is never shorter
    int minCrossfade_ = 48;
    int maxCrossfade_ = 4800;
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
    int cooldown_ = 0;      // samples before the next search while the head lags
    bool measured_ = false; // lagging: the period has been read and the jump is due
    bool trusted_ = false;  // that reading matched well
    int jumpGuess_ = 288;   // period of the last good match (samples)

    // Pick attack detector: input power over a short and a long time
    float fastPower_ = 0.0f;
    float slowPower_ = 0.0f;
    float fastCoeff_ = 0.0f;
    float slowCoeff_ = 0.0f;
    int attackHold_ = 0;    // samples before the next attack can be taken
};

}  // namespace audionode::dsp
