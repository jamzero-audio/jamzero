#pragma once

#include <array>

#include "jamzero/dsp/smoothed_value.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Stereo spread: a filtered copy of the sound added on the left and taken away on the right, as if two amps or two microphones played it.
// No delay and no movement; the sum of the two sides is always the input. The fixed figures are set on one live recording (see AGENTS.md).
class SpreadEffect final : public StageEffect {
public:
    // Width 0..100 %, tilt -100..100 % (above 0 the right side is the brighter one), low cut in Hz (what is below stays in the middle)
    enum Param { kWidth, kTilt, kLowCut, kParamCount };

    StageType type() const noexcept override { return StageType::Spread; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    bool stereoOutput() const noexcept override { return true; }
    bool perChannel() const noexcept override { return true; }
    CostEstimate estimateCost() const override;

private:
    static constexpr int kGroup = 16;      // samples per step of the low cut
    static constexpr size_t kPasses = 24;  // first-order allpasses in a row: about three turns of the phase per octave

    float sampleRate_ = 48000.0f;
    std::array<float, kPasses> pass_{};       // their coefficients
    std::array<float, kPasses + 1> past_{};   // the last input of each, then the last output of the last one
    float tiltPass_ = 0.0f, tiltIn_ = 0.0f, tiltOut_ = 0.0f;
    float cutHz_ = 0.0f, cut_ = 0.0f, low_ = 0.0f;  // the low cut on its way to the knob, its step and its state
    SmoothedValue width_, tilt_;
    int left_ = 0;
    bool first_ = true;
};

}  // namespace jamzero::dsp
