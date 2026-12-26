#pragma once

#include <array>

#include "jamzero/dsp/curve_table.hpp"
#include "jamzero/dsp/half_band.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// The open-sounding, low-gain overdrive with a high-gain switch, after its published schematic and captures of its fourth version: a gain op amp whose drive pot
// also feeds the next one, an inverting op amp with soft diodes in its feedback, a passive tone control. Checked against ngspice.
class MorningDriveEffect final : public StageEffect {
public:
    // Drive, tone and volume 0..10, then the two switches: 0 or 1
    enum Param { kDrive, kTone, kVolume, kHighGain, kHighCut, kParamCount };

    // A digital full scale is 1 Vrms at the jack (the ES8388's)
    static constexpr float kVoltsFullScale = 1.41421356f;

    StageType type() const noexcept override { return StageType::MorningDrive; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

private:
    static constexpr int kGroup = 16;  // samples between two steps of a gliding knob

    void setDrive(float knob) noexcept;
    void setTone(float knob) noexcept;
    void setSwitches(bool highGain, bool highCut) noexcept;

    // The diodes with their resistor: their current against the voltage across them, and tangents of that curve (slope, and the current each has too much at zero)
    static constexpr size_t kLines = 5;
    struct Diodes {
        CurveTable<256> curve;
        std::array<float, kLines> slope{}, less{};
    };
    // A conductance beside the diodes, and what each tangent makes of it
    struct Load {
        float g = 0;
        std::array<float, kLines> r{};
    };
    void setLoad(Load& load, float g) const noexcept;
    float clip(const Load& load, float amps) const noexcept;  // the voltage where both take these amps
    float half(float volts) noexcept;                // the op amps and the tone control, at twice the rate

    float sampleRate_ = 48000.0f;
    float drive_ = 0, tone_ = 0, level_ = 0;  // 0..1, gliding; the level is a gain
    float glide_ = 0, levelGlide_ = 0, fadeStep_ = 0;
    float fade_ = 1.0f;  // down to 0 and back when a switch moves
    bool highGain_ = false, highCut_ = false;
    int left_ = 0;
    bool first_ = true;

    // Conductances and what is derived from them
    float in_ = 0, leg_ = 0, back4_ = 0;              // the input's high-pass, the first op amp's leg to ground
    float g2_ = 0, feed1_ = 0, back1_ = 0, ease1_ = 0;  // and its feedback
    float z5_ = 0, into_ = 0;                         // C5 with the other half of the drive pot
    float g10_ = 0;                                   // the second op amp's feedback without its diodes
    float up6_ = 0, down6_ = 0, back6_ = 0, wiper_ = 0, g8_ = 0, node_ = 0;
    float out7_ = 0, outLast_ = 0, outHigh_ = 0;      // the high-passes behind the tone control; the last only with the high gain

    // One state per capacitor
    float s1_ = 0, s2_ = 0, s4_ = 0, s5_ = 0, s6_ = 0, s7_ = 0, s8_ = 0, s10_ = 0, sLast_ = 0, sHigh_ = 0;

    HalfBand<5> up_{kHalfBandSteep}, down_{kHalfBandSteep};
    Diodes soft_, hard_;  // normal, high gain
    const Diodes* diodes_ = &soft_;
    Load free_, held_;  // the second op amp within its supply, and against it
};

}  // namespace jamzero::dsp
