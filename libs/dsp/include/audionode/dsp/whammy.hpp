#pragma once

#include "audionode/audio_processor.hpp"
#include "audionode/dsp/pitch_shifter.hpp"
#include "audionode/dsp/smoothed_value.hpp"
#include "audionode/spsc_queue.hpp"

namespace audionode::dsp {

struct WhammyParams {
    float semitones = 12.0f;  // shift, -24..24 (fractional values allowed)
    float mix = 1.0f;         // 0 = dry, 1 = shifted only
};

// Whammy pedal: pitch shifts the first channel with `PitchShifter` and blends it with the dry signal; other channels are copies
class Whammy final : public AudioProcessor {
public:
    explicit Whammy(const WhammyParams& params = {});

    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override;

    // Single producer (control thread); applied at the next block boundary
    void setParams(const WhammyParams& params);

    // Pitch ratio currently applied
    float currentRatio() const noexcept { return ratio_; }
    // Latency of the shifted signal right now, in samples
    float shiftedDelaySamples() const noexcept { return shifter_.delaySamples(); }

private:
    SpscQueue<WhammyParams> pending_{4};
    PitchShifter shifter_;
    SmoothedValue mix_;
    SmoothedValue direct_;  // 1 = the shifted path is replaced by the dry signal (unison keeps the latency out of the sound)
    std::vector<float> wet_;
    WhammyParams params_;
    double sampleRate_ = 48000.0;
    float ratio_ = 1.0f;
    uint32_t maxBlock_ = 0;
};

}  // namespace audionode::dsp
