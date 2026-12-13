#pragma once

#include <array>

#include "jamzero/dsp/half_band.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Screamer: the green overdrive with the mid hump, after its published schematic: the lows stay out of the clipping, two silicon diodes in
// the op amp's feedback round the rest and the clean sound is added to them. Linear networks solved with trapezoidal capacitors, the
// diodes from a table corrected for the drive knob. Checked against ngspice.
class ScreamerEffect final : public StageEffect {
public:
    // Drive, tone and level 0..10, as on the pedal
    enum Param { kDrive, kTone, kLevel, kParamCount };

    // A digital full scale is 1 Vrms at the jack (the ES8388's)
    static constexpr float kVoltsFullScale = 1.41421356f;

    StageType type() const noexcept override { return StageType::Screamer; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

private:
    static constexpr int kGroup = 16;             // samples between two steps of a gliding knob
    static constexpr int kTable = 512;
    static constexpr float kTableAmps = 1.2e-3f;  // more than a full-scale step sends

    void setDrive(float drive) noexcept;
    void setTone(float tone) noexcept;
    float clip(float amps) noexcept;  // voltage across the feedback, at twice the rate
    float tick(float volts) noexcept;

    float sampleRate_ = 48000.0f;
    float drive_ = 0.0f, tone_ = 0.0f, level_ = 0.0f;  // 0..1, gliding
    float glide_ = 0.0f, levelGlide_ = 0.0f;
    int left_ = 0;
    bool first_ = true;

    // Conductances and what is derived from them
    float in1_ = 0, in2_ = 0, back1_ = 0, back2_ = 0;  // the two input high-passes
    float legG_ = 0, legR_ = 0;
    float g4_ = 0, spare_ = 0;                         // C4, and what the table's conductance has more than this drive's
    float g3_ = 0, g6_ = 0, r6_ = 0, pot_ = 0, share_ = 0, toPlus_ = 0, toMinus_ = 0, node_ = 0;

    // One state per capacitor, and the feedback's last voltage
    float s1_ = 0, s2_ = 0, z5_ = 0, s4_ = 0, s3_ = 0, z6_ = 0, volts_ = 0;

    HalfBand<5> up_{kHalfBandSteep}, down_{kHalfBandSteep}, clean_{kHalfBandSteep};
    std::array<float, 2 * (kTable + 1)> table_{};  // voltage and slope (per step) of the feedback at drive 0
};

}  // namespace jamzero::dsp
