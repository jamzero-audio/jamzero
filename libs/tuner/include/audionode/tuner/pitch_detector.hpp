#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "audionode/dsp/biquad.hpp"

namespace audionode::tuner {

// One analysis of the latest audio
struct PitchResult {
    bool voiced = false;        // a stable period was found
    float frequencyHz = 0.0f;   // fundamental, meaningful when voiced
    float clarity = 0.0f;       // 0..1, how periodic the signal is (1 - YIN dip depth)
    float level = 0.0f;         // RMS of the analysed window
};

struct PitchConfig {
    uint32_t sampleRate = 48000;
    float minHz = 40.0f;    // lowest note (a 5-string bass goes down to 31 Hz, a guitar to 62 Hz in drop tunings)
    float maxHz = 1000.0f;  // highest note of a guitar with a capo
    float silenceRms = 0.002f;  // ASSUMED: about -54 dBFS, above the noise floor of the shield's input stage
};

// Monophonic pitch detector for a tuner: YIN on a decimated copy finds the period, then a difference search at the full
// sample rate refines it to a fraction of a sample (about 1 cent on a guitar string). Streaming, control thread only:
// the caller feeds samples and gets an analysis every hop(); the object allocates in prepare() and never afterwards.
class PitchDetector {
public:
    // Allocates the buffers; false when the configuration cannot be analysed (sample rate too low or range inverted)
    bool prepare(const PitchConfig& config);
    // Forgets the audio heard so far
    void reset();

    // Consumes samples until one analysis completes or the input ends; returns how many samples were used. `ready` tells
    // that `result()` holds a new analysis, call again with the remaining samples.
    size_t push(const float* samples, size_t count, bool& ready);

    const PitchResult& result() const { return result_; }
    // Seconds between two analyses once the buffers are full
    float hopSeconds() const { return static_cast<float>(hop_ * decimation_) / static_cast<float>(config_.sampleRate); }

private:
    void analyze();
    // Fractional lag (in decimated samples) of the first periodic dip, or 0 when there is none
    float coarsePeriod(float& clarity);
    // Period in full-rate samples around `lagCenter`, to a fraction of a sample
    float finePeriod(float lagCenter);

    PitchConfig config_;
    PitchResult result_;
    uint32_t decimation_ = 1;
    size_t window_ = 0;     // decimated samples compared against their delayed copy
    size_t hop_ = 0;        // decimated samples between two analyses
    size_t tauMin_ = 0;
    size_t tauMax_ = 0;

    // Anti-alias filter of the decimated copy (4th order Butterworth)
    dsp::BiquadCoeffs lowpass_[2];
    dsp::BiquadState lowpassState_[2];

    std::vector<float> history_;  // full-rate ring (power of two)
    size_t historyMask_ = 0;
    uint64_t total_ = 0;          // full-rate samples received
    std::vector<float> decimated_;  // decimated ring (power of two)
    size_t decimatedMask_ = 0;
    uint64_t decimatedTotal_ = 0;
    uint32_t phase_ = 0;
    size_t sinceAnalysis_ = 0;

    std::vector<float> linear_;  // the latest decimated samples in order
    std::vector<float> diff_;    // difference function, then its normalized form
    std::vector<float> cmnd_;
    std::vector<float> fine_;      // the latest full-rate samples in order
    std::vector<float> fineDiff_;  // difference function around the coarse lag
};

}  // namespace audionode::tuner
