#pragma once

#include <array>

#include "jamzero/dsp/curve_table.hpp"
#include "jamzero/dsp/half_band.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Round Fuzz: the two-transistor fuzz in a round case, after its published schematic, in germanium or in silicon. The pickup in front of it is
// part of the circuit (its input loads the guitar). Solved around the quiescent point at twice the rate: one equation for the loop of the two
// transistors, from tables of each with its load. Checked against ngspice.
class RoundFuzzEffect final : public StageEffect {
public:
    // Fuzz and volume 0..10, transistors 0 (germanium) or 1 (silicon)
    enum Param { kFuzz, kVolume, kTransistors, kParamCount };

    // A digital full scale is 1 Vrms at the jack (the ES8388's)
    static constexpr float kVoltsFullScale = 1.41421356f;

    StageType type() const noexcept override { return StageType::RoundFuzz; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

private:
    static constexpr int kGroup = 16;  // samples between two steps of a gliding knob
    using Table = CurveTable<256>;

    // One pair of transistors; every current and voltage is a distance from the quiescent point
    struct Pair {
        float polarity;            // -1 for PNP transistors
        float near;                // range of the fine tables of the first transistor (A)
        Table collector1;          // its collector current against the current sent to its base and the conductances there
        Table base1, base1Far;     // its base voltage against the same, finely then over the whole range
        Table emitter2, collector2;  // currents of the second transistor against its base-emitter voltage plus R2 times its base current
        Table starved;             // what both lose per volt that its emitter rises: nothing until it saturates
    };
    struct Model {
        float is, betaF1, betaF2, betaR, polarity, near, r3;
    };

    void fill(Pair& pair, const Model& model) noexcept;
    void setFuzz(float fuzz) noexcept;
    void rest() noexcept;                         // the circuit at its quiescent point
    float tick(const Pair& pair, float volts) noexcept;  // at twice the rate: the second collector's current

    float sampleRate_ = 48000.0f;
    float fuzz_ = 0.0f, level_ = 0.0f;  // 0..1, gliding
    float glide_ = 0.0f, levelGlide_ = 0.0f;
    int left_ = 0;
    size_t kind_ = 0;
    bool first_ = true;

    std::array<Pair, 2> pairs_;
    float pickupG_ = 0, pickupL_ = 0, step1_ = 0;                    // the pickup, its inductance alone, C1
    float emitterR_ = 0, potShare_ = 0, potTop_ = 0, potSum_ = 0, g3_ = 0;  // the fuzz pot and C3, seen from the second emitter

    float z1_ = 0, kick_ = 0, b1_ = 0, w_ = 0, s3_ = 0;  // C1, the pickup's inductance, the first base, the equation's unknown, C3
    float z2_ = 0, step2_ = 0;                           // C2 and the volume pot, at the node's rate

    HalfBand<5> up_{kHalfBandSteep}, down_{kHalfBandSteep};
};

}  // namespace jamzero::dsp
