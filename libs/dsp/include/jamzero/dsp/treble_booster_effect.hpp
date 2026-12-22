#pragma once

#include <array>

#include "jamzero/dsp/curve_table.hpp"
#include "jamzero/dsp/half_band.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Treble booster: the one-transistor germanium (or silicon) booster after its published schematic. The pickup in front of it is part of the circuit
// (its low input loads the guitar). Solved around the quiescent point at twice the rate: one equation, the transistor's base-emitter voltage, whose
// saturation comes from a table that no knob changes. Checked against ngspice.
class TrebleBoosterEffect final : public StageEffect {
public:
    // Boost and tone 0..10 (tone: the input capacitor, 5 is the original, lower lets the lows in), volume in dB, transistors 0 (germanium) or
    // 1 (silicon), bias 0..10 (the base's resistor to ground, 5 is the original)
    enum Param { kBoost, kTone, kVolume, kTransistors, kBias, kParamCount };

    // A digital full scale is 1 Vrms at the jack (the ES8388's)
    static constexpr float kVoltsFullScale = 1.41421356f;

    StageType type() const noexcept override { return StageType::TrebleBooster; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

    static float inputFarads(float tone) noexcept;
    static float biasOhms(float bias) noexcept;
    static float boostTrack(float boost) noexcept;  // how far along its track the pot is, 0..1

private:
    static constexpr int kGroup = 16;  // samples between two steps of a gliding knob
    using Table = CurveTable<256>;

    struct Model {
        float is, betaF, betaR, miller, polarity;  // miller: collector to base (F); polarity: -1 for a PNP
    };
    static const Model kModels[2];
    struct Transistor {
        Table reverse;                // the current that comes back through the collector junction, against what drives it (see tick)
        float miller, across;         // the conductance of its capacitance, and 1 / (1 + load x that)
        float perBetaF, perBetaR, back;  // back: load x (1 + 1 / betaR)
    };

    void setTone(float tone) noexcept;
    void setBias(float bias) noexcept;
    void rest() noexcept;              // the circuit at its quiescent point
    float tick(const Transistor& q, float volts) noexcept;  // at twice the rate: the collector's voltage

    float sampleRate_ = 48000.0f;
    float tone_ = 0.0f, bias_ = 0.0f, level_ = 0.0f;  // gliding
    float glide_ = 0.0f, levelGlide_ = 0.0f;
    int left_ = 0;
    size_t kind_ = 0;
    bool first_ = true;

    Table forward_;  // e^(v / Vt) - 1
    std::array<Transistor, 2> transistors_;
    float pickup_ = 0, step1_ = 0, inputG_ = 0;    // the pickup's inductance, the input capacitor, both with its resistance
    float baseG_ = 0, amps_ = 0, drive0_ = 0, reverse0_ = 0;  // the base's resistors; at rest: forward current, what drives the collector junction, its current
    float emitterStep_ = 0, emitterLeak_ = 0, outStep_ = 0;

    float x_ = 0, v_ = 0, z1_ = 0, kick_ = 0, held_ = 0, z2_ = 0;  // base-emitter, emitter, input capacitor, pickup, collector-base capacitance, output capacitor

    HalfBand<5> up_{kHalfBandSteep}, down_{kHalfBandSteep};
};

}  // namespace jamzero::dsp
