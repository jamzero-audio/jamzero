#pragma once

#include "jamzero/dsp/curve_table.hpp"
#include "jamzero/dsp/half_band.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Big Fuzz: the sustaining fuzz with three knobs, after its published schematic: a transistor booster, two transistor stages with silicon diodes in
// their feedback, a tone control that fades between a low-pass and a high-pass (the mids go down in the middle), and an output stage.
// Every stage is solved around its quiescent point, at twice the rate: one equation in one unknown, from two tables (the transistor,
// the diodes) and one Newton step from the half sample before. Checked against ngspice.
class BigFuzzEffect final : public StageEffect {
public:
    // Sustain, tone and volume 0..10
    enum Param { kSustain, kTone, kVolume, kParamCount };

    // A digital full scale is 1 Vrms at the jack (the ES8388's)
    static constexpr float kVoltsFullScale = 1.41421356f;

    StageType type() const noexcept override { return StageType::BigFuzz; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

private:
    static constexpr int kGroup = 16;  // samples between two steps of a gliding knob
    using Table = CurveTable<256>;

    // A common emitter stage with a feedback from its collector to its base; voltages are distances from the quiescent point
    struct Stage {
        Table base;                  // base voltage against the current sent into the emitter and kReference
        float u = 0.0f, b = 0.0f;    // base less collector, and base
        float back = 0.0f;           // state of the feedback capacitor
        float blocked = 0.0f;        // voltage of the capacitor in series with the diodes
        void reset() noexcept { u = b = back = blocked = 0.0f; }
    };

    // Fills the stage's table for its resistors and returns its quiescent base less collector voltage
    float bias(Stage& stage, float emitter, float toGround, float load) noexcept;
    // Solves a stage: current sources and conductances at its base and its collector; returns the collector voltage
    template <bool kDiodes>
    float solve(Stage& stage, float baseAmps, float baseG, float collectorAmps, float collectorG) noexcept;
    void setSustain(float sustain) noexcept;
    void setTone(float tone) noexcept;
    float tick(float volts) noexcept;  // at twice the rate, up to the base of the output stage

    float sampleRate_ = 48000.0f;
    float sustain_ = 0.0f, tone_ = 0.0f, level_ = 0.0f;  // 0..1, gliding
    float glide_ = 0.0f, levelGlide_ = 0.0f;
    int left_ = 0;
    bool first_ = true;

    Table diodes_;                   // voltage across the feedback of a clipping stage against its current
    Stage one_, two_, three_;
    float feedG_ = 0, feedR_ = 0, capG_ = 0;  // the feedback: 470k and 470 pF; the capacitor alone
    float ceiling_ = 0;              // where the first stage saturates
    float step1_ = 0, step3_ = 0, step4_ = 0, step6_ = 0, step7_ = 0, step12_ = 0;  // T/C of the coupling capacitors

    // The sustain pot, seen from its top and from the next stage
    float potIn_ = 0, potBack_ = 0, potShare_ = 0, potG_ = 0, potStep_ = 0;
    // The tone control
    float g10_ = 0, g11_ = 0, toLo_ = 0, toHi_ = 0, sum_ = 0, hold_ = 0, a11_ = 0, a12_ = 0, a22_ = 0, loadG_ = 0, loadLo_ = 0, loadHi_ = 0;

    float z1_ = 0, z3_ = 0, z4_ = 0, z7_ = 0, s10_ = 0, s11_ = 0, z12_ = 0;  // one state per capacitor
    float z13_ = 0, back13_ = 0, gain4_ = 0;                                 // the output stage, at the node's rate

    HalfBand<5> up_{kHalfBandSteep}, down_{kHalfBandSteep};
};

}  // namespace jamzero::dsp
