#pragma once

#include <array>

#include "jamzero/dsp/smoothed_value.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Phaser 90: four first-order allpasses swept together and mixed with the dry signal in equal parts, after the one-knob JFET phasers.
// Two moving notches, 2.5 octaves apart. The structure is theirs; the sweep range, the speed law and the feedback are ours and ASSUMED.
class PhaserEffect final : public StageEffect {
public:
    // Speed 0..10; version 0 = script (no feedback, softer), 1 = block (feedback, more pronounced)
    enum Param { kSpeed, kVersion, kParamCount };
    static constexpr int kStages = 4;

    StageType type() const noexcept override { return StageType::Phaser90; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

    // Sweeps per second at a knob position
    static float rateHz(float speed) noexcept;

private:
    static constexpr int kGroup = 16;  // samples per step of the sweep

    float coefficient() const noexcept;  // of the allpasses at the current phase

    float sampleRate_ = 48000.0f;
    float phase_ = 0.0f;                  // of the sweep, 0..1
    float coeff_ = 0.0f, step_ = 0.0f;    // ramped over a group
    int left_ = 0;                        // samples before the next step
    std::array<float, kStages> state_{};
    SmoothedValue feedback_;
    bool first_ = true;
};

}  // namespace jamzero::dsp
