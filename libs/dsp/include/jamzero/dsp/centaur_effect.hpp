#pragma once

#include <array>

#include "jamzero/dsp/half_band.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Centaur: the overdrive whose gain knob also mixes the clean sound in, after its published schematic. The linear networks are solved
// exactly with trapezoidal capacitors, the gain op amp saturates with its capacitors, and the germanium diode pair is the root of a wave digital
// filter whose law is tabulated (the resistance it sees never changes). Checked against ngspice. Structure after J. Chowdhury, "A comparison
// of virtual analog modelling techniques for desktop and embedded implementations" (2020); the code is ours.
class CentaurEffect final : public StageEffect {
public:
    // Gain, treble and output 0..10, as on the pedal
    enum Param { kGain, kTreble, kOutput, kParamCount };

    // A digital full scale is 1 Vrms at the jack (the ES8388's). At output 10 the pedal is much louder than its input
    static constexpr float kVoltsFullScale = 1.41421356f;

    StageType type() const noexcept override { return StageType::Centaur; }

    // How far the gain pot's track is (0..1) with its knob at 0..10: an S, as measured on two pedals
    static float gainTrack(float knob) noexcept;
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

    // Voltage across the diode pair fed by `volts` through the resistance the filter sees
    float diodeVolts(float volts) const noexcept;

private:
    static constexpr int kGroup = 16;         // samples between two steps of a gliding knob
    static constexpr int kTable = 512;
    static constexpr float kTableVolts = 8.0f;

    void setGain(float gain) noexcept;
    void setTreble(float treble) noexcept;
    float gainStage(float in) noexcept;       // the op amp, at twice the rate
    float clip(float in) noexcept;            // the diodes, at twice the rate; the current into the summing amp
    float tick(float volts) noexcept;

    float sampleRate_ = 48000.0f;
    float gain_ = 0.0f, treble_ = 0.0f, level_ = 0.0f;  // positions on the tracks, 0..1, gliding
    float glide_ = 0.0f, levelGlide_ = 0.0f;
    int left_ = 0;
    bool first_ = true;

    // Conductances (2C/T) and what is derived from them
    float g3_ = 0, g4_ = 0, g5_ = 0, g16_ = 0, r6c_ = 0;
    float cleanThrough_ = 0, cleanBack_ = 0, cleanSum_ = 0;   // the first clean path, seen from its input
    float kneeA_ = 0, kneeB_ = 0, entry_ = 0, potGround_ = 0; // the way to the op amp, at this gain
    float g6s_ = 0, g11s_ = 0, g12s_ = 0, r6_ = 0, r11_ = 0, r12_ = 0;
    float wiper_ = 0, wiperGain_ = 0, potTop_ = 0, node_ = 0; // the second clean path, at this gain
    float g7_ = 0, g8_ = 0, legZ_ = 0, feedZ_ = 0, legG_ = 0, stageG_ = 0;
    float clipR9_ = 0, clipR10_ = 0, clipGa_ = 0, clipGb_ = 0, clipR_ = 0;
    float sumG13_ = 0, sumZ_ = 0;
    float toneIn_ = 0, toneOut_ = 0, toneN_ = 0, toneG14_ = 0, toneZ_ = 0;

    // One state per capacitor
    float s3_ = 0, s4_ = 0, s5_ = 0, z6_ = 0, s7_ = 0, s8_ = 0, z9_ = 0, z10_ = 0, z11_ = 0, z12_ = 0, s13_ = 0, s14_ = 0, s16_ = 0;

    HalfBand<5> up_{kHalfBandSteep}, down_{kHalfBandSteep}, cleanLow_{kHalfBandSteep}, cleanMid_{kHalfBandSteep};
    std::array<float, 2 * (kTable + 1)> table_{};  // voltage and slope (per step) of the diodes
};

}  // namespace jamzero::dsp
