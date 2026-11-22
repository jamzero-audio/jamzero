#pragma once

#include <cstdint>
#include <vector>

#include "audionode/dsp/biquad.hpp"

namespace audionode::dsp {

// Follows the period of what is played, for the pitch shifter: the first strong peak of the correlation between the newest
// 10 ms and the signal before them, on a four-times decimated copy. A measurement is spread over the blocks that follow
// (one lag per input sample), so no block pays for it alone, and it ends at the first peak that nothing can beat. The
// period measured last is kept until it no longer matches or a shorter one clearly does. It also flags pick attacks.
// Shifters fed with the same signal can share one tracker.
class PeriodTracker {
public:
    // Allocates the buffers (not real-time safe); `minHz` is the lowest note that can be followed
    bool prepare(uint32_t sampleRate, float minHz = 40.0f);
    // Forgets the signal and the last measurement
    void reset();
    // Takes the next block of the signal and moves the running measurement on
    void push(const float* samples, uint32_t frames) noexcept;

    // Period of the last trusted measurement in samples, 0 before the first one
    int period() const noexcept { return period_; }
    // Whether the last finished measurement matched well; false from a pick attack until the next good one
    bool trusted() const noexcept { return trusted_; }
    // Index in the last pushed block of a pick attack well above what was ringing, -1 without one (the first one of a block)
    int attackAt() const noexcept { return attackAt_; }
    // Shortest and longest period that can be measured, in samples
    int shortestPeriod() const noexcept { return kDecimation * minLag_; }
    int longestPeriod() const noexcept { return kDecimation * maxLag_; }

private:
    static constexpr int kDecimation = 4;

    bool begin() noexcept;
    void advance(uint32_t frames) noexcept;
    void finish() noexcept;

    // Decimated signal (box average, enough for a correlation peak)
    std::vector<float> ring_;
    int mask_ = 0;
    int write_ = 0;
    int phase_ = 0;          // samples since the last complete group
    float groupSum_ = 0.0f;

    // Running measurement: a copy of the decimated signal in time order (the newest window last) and the score of each lag
    std::vector<float> snapshot_;
    std::vector<float> scores_;
    int window_ = 120;       // decimated samples compared
    int minLag_ = 30;        // lags searched, in decimated samples
    int maxLag_ = 330;
    int next_ = 0;           // next lag to score, counted from minLag_
    int keepLag_ = -1;       // lag of the period measured last (counted from minLag_), -1 when there is none to keep
    int credit_ = 0;         // samples pushed and not yet spent on lags
    float refEnergy_ = 0.0f;
    float energy_ = 0.0f;    // energy of the window at the next lag
    bool scanning_ = false;
    int settleLength_ = 120; // samples left out after a pick attack before the next measurement starts
    int settle_ = 0;

    int period_ = 0;
    bool trusted_ = false;

    // Pick attack detector: input power over a short and a long time
    float fastPower_ = 0.0f;
    float slowPower_ = 0.0f;
    float fastCoeff_ = 0.0f;
    float slowCoeff_ = 0.0f;
    int holdLength_ = 480;
    int hold_ = 0;           // samples before the next attack can be taken
    int attackAt_ = -1;
};

// Mono pitch shifter for a whammy: a variable-speed delay line whose read head jumps back or forward by one period of
// what is played and never runs into the write head. The period comes from a PeriodTracker; a jump only looks for the
// matching spot within a few samples of it. The fade to the new head lasts until the next jump is due, and a pick attack
// well above what was ringing brings the head back next to the write head. Ported from the motp project in single
// precision (the ESP32-P4 has no double FPU); the delay is a Q32.32 fixed-point number so tiny pitch steps do not vanish.
class PitchShifter {
public:
    // Allocates the delay line and the search buffers (not real-time safe); `minHz` is the lowest note that can be followed.
    // Without its own tracker the shifter must be given one at each process() call.
    bool prepare(uint32_t sampleRate, float minHz = 40.0f, bool ownTracker = true);
    // Empties the delay line
    void reset();

    // Shifts a block in place; the pitch ratio (2 = one octave up) moves linearly from `ratioStart` to `ratioEnd`.
    // `tracker`, when given, must already have been pushed this very block.
    void process(float* samples, uint32_t frames, float ratioStart, float ratioEnd, const PeriodTracker* tracker = nullptr) noexcept;

    // The ratio jumps to `ratio` (a sequencer step): the head starts afresh next to the write head, as after a pick attack, with the
    // shortest fade. What the old ratio left (a long fade, a head far behind or about to hit the write head) does not carry over,
    // and every step starts with the least delay.
    void restart(float ratio) noexcept;

    // The input low-pass (against aliasing when shifting up) follows the ratio; a ratio that jumps (a sequencer) would switch its
    // coefficients at every step and ring. With a floor the filter is set for at least that ratio and stays put below it (1 = none).
    void setFilterFloor(float ratio) noexcept { filterFloor_ = ratio < 1.0f ? 1.0f : ratio; }

    // Latency of the shifted signal: the distance between the read and write heads, weighted by the fade while two heads play
    float delaySamples() const noexcept {
        const float now = static_cast<float>(current_) * (1.0f / 4294967296.0f);
        if (fadePos_ >= fadeLength_) return now;
        const float g = (fadeBase_ + static_cast<float>(fadePos_) * fadeScale_) * (1.0f / kFadeSteps);
        return now * g + static_cast<float>(previous_) * (1.0f / 4294967296.0f) * (1.0f - g);
    }
    // Largest delay the line can reach
    float maxDelaySamples() const noexcept { return static_cast<float>(capacity_) - 8.0f; }

private:
    static constexpr int kFadeSteps = 256;  // steps of the fade table

    float at(int delay) const noexcept { return buffer_[static_cast<size_t>((write_ - delay) & mask_)]; }
    float read(int64_t delayQ) const noexcept;
    void updateFilters(float ratio) noexcept;
    void maybeSplice(float speed, bool upward, bool trusted) noexcept;
    // Delay within [lo, hi] where the signal best matches the window around `from`; `score` is the correlation there (-1..1)
    float match(int from, int lo, int hi, float& score) noexcept;
    void splice(float target, int fade) noexcept;
    void attack(float speed, bool upward) noexcept;

    uint32_t sampleRate_ = 48000;
    float filterFloor_ = 1.0f;
    int shortestJump_ = 120;   // a jump is never shorter
    int longestJump_ = 1320;
    int minCrossfade_ = 48;
    int maxCrossfade_ = 4800;
    int corrLength_ = 480;     // span of the window compared by a match (every second sample of it is used)
    int capacity_ = 0;
    int mask_ = 0;
    int write_ = 0;
    std::vector<float> buffer_;

    PeriodTracker own_;        // used when process() is not given one
    bool hasOwn_ = false;

    // Match scratch: the window around the head and the stretch of signal it is compared with, both in time order
    std::vector<float> ref_;
    std::vector<float> candidates_;

    // Anti-alias lowpass tracking the upward ratio (4th order Butterworth)
    BiquadCoeffs lowpass_[2];
    BiquadState lowpassState_[2];
    float filterRatio_ = -1.0f;

    std::vector<float> fadeTable_;  // raised cosine, 0..1

    int64_t current_ = 0;   // delay of the read head, Q32.32 samples
    int64_t previous_ = 0;  // delay of the head being faded out
    int fadeLength_ = 0;
    int fadePos_ = 0;
    float fadeScale_ = 0.0f;  // fade table steps per sample of the running fade
    float fadeBase_ = 0.0f;   // fade table position the running fade started from (not 0 when an attack cut it short)
    int wait_ = 0;            // samples before a jump that found no match is tried again
    int jumpGuess_ = 288;     // period of the last good measurement (samples)
};

}  // namespace audionode::dsp
