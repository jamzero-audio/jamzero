#pragma once

#include <vector>

#include "jamzero/dsp/smoothed_value.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Chorus: the dry signal plus a slightly darkened copy whose delay sways around 7 ms, the two sides swaying in opposite directions.
// At fast speeds the sway gets shorter, so the detune never passes what Depth asks for. All the constants are ASSUMED (no listening test).
class ChorusEffect final : public StageEffect {
public:
    // Speed and depth 0..10, mix in percent (50 = as much of each, 100 = the moving copy alone: a vibrato)
    enum Param { kSpeed, kDepth, kMix, kParamCount };

    StageType type() const noexcept override { return StageType::Chorus; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    bool stereoOutput() const noexcept override { return true; }
    CostEstimate estimateCost() const override;

    // Sways per second at a knob position, and how far the delay goes either way (ms)
    static float rateHz(float speed) noexcept;
    static float swayMs(float speed, float depth) noexcept;

private:
    static constexpr int kGroup = 16;  // samples per step of the sway

    float read(float delay) const noexcept;

    float sampleRate_ = 48000.0f;
    std::vector<float> line_;  // a power of two long
    uint32_t mask_ = 0, write_ = 0;
    float phase_ = 0.0f;       // of the sway, 0..1
    float sway_ = 0.0f;        // samples, gliding to what the knobs ask for
    float offset_ = 0.0f, step_ = 0.0f;  // current distance from the middle delay, ramped over a group
    int left_ = 0;
    float dark_ = 0.0f, darkStep_ = 0.0f;
    SmoothedValue dry_, wet_;
    bool first_ = true;
};

}  // namespace jamzero::dsp
