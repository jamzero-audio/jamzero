#pragma once

#include <vector>

#include "audionode/dsp/pitch_shifter.hpp"
#include "audionode/dsp/smoothed_value.hpp"
#include "audionode/dsp/stage_effect.hpp"

namespace audionode::dsp {

// Pitch stage: the dry signal plus two shifted voices, each with its own interval and level (a whammy is one voice, a harmony two)
class PitchEffect final : public StageEffect {
public:
    // Parameter indexes: interval and level of each voice (semitones, percent), then the dry level (percent)
    enum Param { kInterval1, kLevel1, kInterval2, kLevel2, kDry };
    static constexpr int kParamCount = 5;
    static constexpr int kVoices = 2;

    StageType type() const noexcept override { return StageType::Pitch; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

    // Latency of voice `v` right now, in samples
    float voiceDelaySamples(int v) const noexcept { return voice_[v].shifter.delaySamples(); }

private:
    struct Voice {
        PitchShifter shifter;
        SmoothedValue level;   // linear gain of the voice
        SmoothedValue direct;  // 1 = the dry signal replaces the shifted one (unison keeps the latency out of the sound)
        float ratio = 1.0f;
        bool running = false;  // a silent voice is not processed, so its delay line is cleared when it comes back
    };

    Voice voice_[kVoices];
    PeriodTracker tracker_;     // period of what is played and pick attacks, for both voices
    bool tracking_ = false;     // false while no voice runs: the tracker starts afresh with the next one
    SmoothedValue dry_;
    std::vector<float> wet_;    // dry path plus the voices
    std::vector<float> shift_;  // the voice being shifted
    uint32_t maxBlock_ = 0;
    bool first_ = true;
};

}  // namespace audionode::dsp
