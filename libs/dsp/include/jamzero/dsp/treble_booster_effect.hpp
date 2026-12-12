#pragma once

#include <array>

#include "jamzero/dsp/smoothed_value.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Treble booster in the manner of the one-transistor germanium pedals: a low cut, a lot of gain, then a soft asymmetric saturation
// run at four times the rate. A behavioural model, not a circuit simulation: every constant is ours and ASSUMED (no listening test).
class TrebleBoosterEffect final : public StageEffect {
public:
    // Boost and tone 0..10, volume in dB
    enum Param { kBoost, kTone, kVolume, kParamCount };

    StageType type() const noexcept override { return StageType::TrebleBooster; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

    // Gain of a small signal above the low cut (dB) and corner of the low cut (Hz) at a knob position
    static float boostDb(float knob) noexcept;
    static float cornerHz(float knob) noexcept;

private:
    // First-order allpass at half the rate of its filter: one section of a polyphase half-band
    struct Allpass {
        float x1 = 0.0f, y1 = 0.0f;
        float run(float c, float x) noexcept {
            const float y = c * (x - y1) + x1;
            x1 = x;
            y1 = y;
            return y;
        }
    };
    using Outer = std::array<Allpass, 5>;  // between the node's rate and twice that
    using Inner = std::array<Allpass, 2>;  // between twice and four times the rate

    float sampleRate_ = 48000.0f;
    SmoothedValue gain_, volume_, cut_;  // linear gains, and the low cut's one-pole step
    float low_ = 0.0f;                   // what the low cut takes away
    float fizz_ = 0.0f, fizzStep_ = 0.0f;  // fixed high cut after the saturation
    float dc_ = 0.0f, dcStep_ = 0.0f;      // the asymmetry leaves a constant
    Outer outerUp_{}, outerDown_{};
    Inner innerUp_{}, innerDown_{};
    bool first_ = true;
};

}  // namespace jamzero::dsp
