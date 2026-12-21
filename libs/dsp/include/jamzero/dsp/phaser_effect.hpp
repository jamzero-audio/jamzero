#pragma once

#include <array>

#include "jamzero/dsp/smoothed_value.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Phaser 90 after its published schematic: an input buffer, four allpass stages (47 nF into 22 kohm in parallel with a 2N5952 JFET, an op amp
// with 10 kohm and 10 kohm), the gates swept together by a triangle, dry and wet in equal parts. The block version feeds the last stage back into
// the first one's inverting input through 22 kohm. Each JFET is a square-law channel solved with the signal across it, so it bends loud notes.
class PhaserEffect final : public StageEffect {
public:
    // Speed 0..10; version 0 = script (no feedback), 1 = block (feedback); bias 0..10, the trimmer of the gates (7: the top of the sweep at Vgs 0)
    enum Param { kSpeed, kVersion, kBias, kParamCount };
    static constexpr int kStages = 4;
    static constexpr float kVoltsFullScale = 1.41421356f;  // the codec's 1 Vrms, as for the drives

    StageType type() const noexcept override { return StageType::Phaser90; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

    // Sweeps per second at a knob position
    static float rateHz(float speed) noexcept;
    // Gate to source voltage at the top of the triangle for a bias knob position
    static float topVolts(float bias) noexcept;

private:
    // One allpass stage: its capacitor (trapezoidal companion) and the node between the capacitor, 22 kohm and the JFET
    struct Stage {
        float vc = 0.0f, ic = 0.0f;  // capacitor voltage and current
        float v = 0.0f;              // node voltage against Vref
    };

    float solve(Stage& s, float x, float a) const noexcept;  // node voltage for an input x and a gate overdrive a (Vgs - VTO)
    void commit(Stage& s, float x, float v) const noexcept;  // the capacitor after a sample

    float sampleRate_ = 48000.0f;
    float gc_ = 0.0f;                          // 2C/T of a stage capacitor
    float inPole_ = 0.0f, inGain_ = 0.0f;      // input high-pass (10 nF into 480 kohm)
    float outPole_ = 0.0f, outGain_ = 0.0f;    // output high-pass (50 nF into 150 kohm)
    float inX_ = 0.0f, inY_ = 0.0f, outX_ = 0.0f, outY_ = 0.0f;
    float phase_ = 0.0f;                       // of the sweep, 0..1, 0 at the top
    std::array<Stage, kStages> stages_{};
    SmoothedValue feedback_, top_;
    bool first_ = true;
};

}  // namespace jamzero::dsp
