#pragma once

#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Tremolo: the level goes down and up at a steady speed, smoothly or chopped. The loudest moment keeps the level of the input.
// The speed law and the edges of the chopped wave are ASSUMED (no listening test).
class TremoloEffect final : public StageEffect {
public:
    // Speed and depth 0..10 (10 = down to silence); wave 0 = sine, 1 = square
    enum Param { kSpeed, kDepth, kWave, kParamCount };

    StageType type() const noexcept override { return StageType::Tremolo; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

    // Beats per second at a knob position
    static float rateHz(float speed) noexcept;

private:
    static constexpr int kGroup = 16;  // samples per step of the gain

    float sampleRate_ = 48000.0f;
    float phase_ = 0.0f;                 // 0..1, loudest at 0
    float level_ = 1.0f;                 // the gain wanted, its edges rounded
    float gain_ = 1.0f, step_ = 0.0f;    // ramped over a group
    float edge_ = 1.0f;                  // share of the way to the wanted gain per group
    int left_ = 0;
};

}  // namespace jamzero::dsp
