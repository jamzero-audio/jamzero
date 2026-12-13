#pragma once

#include <array>

#include "jamzero/dsp/smoothed_value.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Equalizer stage: a low shelf, a bell whose frequency moves, a high shelf, two cuts and a volume; a band at 0 dB and a cut at its end do
// nothing, sample for sample. State variable filters (A. Simper's trapezoidal form), which take a moving knob without a click.
// The fixed corners and the bell's width are ASSUMED (no listening test).
class EqualizerEffect final : public StageEffect {
public:
    // Gains in dB, frequencies in Hz (low cut off at 20, high cut off at 20000)
    enum Param { kLow, kMid, kHigh, kVolume, kMidFreq, kLowCut, kHighCut, kParamCount };
    static constexpr float kLowCutOff = 20.0f, kHighCutOff = 20000.0f;

    StageType type() const noexcept override { return StageType::Equalizer; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    bool perChannel() const noexcept override { return true; }
    CostEstimate estimateCost() const override;

private:
    static constexpr int kGroup = 16;  // samples per step of the knobs
    static constexpr uint32_t kSides = 2;

    enum Band { kLowShelf, kBell, kHighShelf, kHighPass, kLowPass, kBands };

    // Output = m0 x + m1 band + m2 low
    struct Coeffs {
        float a1 = 1.0f, a2 = 0.0f, a3 = 0.0f;
        float m0 = 1.0f, m1 = 0.0f, m2 = 0.0f;
    };
    // What m0, m1 and m2 move by at each sample of a group
    struct Ramp {
        float m0 = 0.0f, m1 = 0.0f, m2 = 0.0f;
    };
    struct State {
        float s1 = 0.0f, s2 = 0.0f;
    };

    void glide(const StageParams& target) noexcept;
    // Sets the target of a band from the knobs; false when it is flat
    bool design(Band band) noexcept;

    float sampleRate_ = 48000.0f;
    float rate_ = 1.0f;                      // share of the way to the knobs per group
    std::array<float, kParamCount> now_{};   // the knobs on their way, frequencies as log2
    std::array<float, 2> cutMix_{};          // how far each cut is in: 0 = off, 1 = on
    std::array<Coeffs, kBands> coeffs_{};
    std::array<Coeffs, kBands> target_{};    // the coefficients at the end of the group
    std::array<Ramp, kBands> ramps_{};
    std::array<bool, kBands> runs_{};        // a flat band is not run
    std::array<bool, kBands> moves_{};       // the band is on its way to its target
    std::array<std::array<State, kSides>, kBands> state_{};
    SmoothedValue volume_;
    uint32_t sides_ = 1;
    int left_ = 0;
    bool first_ = true;
};

}  // namespace jamzero::dsp
