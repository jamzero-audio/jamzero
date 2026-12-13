#pragma once

#include "jamzero/dsp/curve_table.hpp"
#include "jamzero/dsp/half_band.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// The hard-clipping distortion of the rat pedal, after its published schematic: an old, slow op amp with up to 67 dB of gain (more above 1.5 kHz
// than below), silicon diodes to ground, a low-pass set by the filter knob and a JFET follower. The op amp's slowness is part of the sound: its
// output never moves by more than 0.3 V a microsecond, and at full gain it has no treble left. Checked against ngspice.
class RemyDriveEffect final : public StageEffect {
public:
    // 0..10, as on the pedal: the filter takes the treble away as it goes up
    enum Param { kDistortion, kFilter, kVolume, kParamCount };

    // A digital full scale is 1 Vrms at the jack (the ES8388's)
    static constexpr float kVoltsFullScale = 1.41421356f;

    StageType type() const noexcept override { return StageType::RemyDrive; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

private:
    static constexpr int kGroup = 16;  // samples between two steps of a gliding knob

    void setDistortion(float knob) noexcept;
    void setFilter(float knob) noexcept;
    float half(float plus) noexcept;   // from the op amp's input to the filter's capacitor, at twice the rate
    float tick(float volts) noexcept;

    float sampleRate_ = 48000.0f;
    float distortion_ = 0, filter_ = 0, level_ = 0;  // 0..1, gliding
    float glide_ = 0, levelGlide_ = 0;
    int left_ = 0;
    bool first_ = true;

    // The op amp and its two legs to ground
    float legA_ = 0, legB_ = 0, backA_ = 0, backB_ = 0, g9_ = 0, feed_ = 0, node_ = 0;
    float share_ = 0;                        // of the output that comes back to the inverting input
    float slew_ = 0, now_ = 0, before_ = 0;  // most volts per step, and what this step and the one before weigh in it
    float pull_ = 0, ease_ = 0;              // K of u + K tanh(u) = q, and 1 / (1 + K)
    // The diodes and the filter
    float in10_ = 0, back10_ = 0, branch_ = 0, spare_ = 0, back11_ = 0, loaded_ = 0;
    // The ends: coupling capacitors and the follower's curve
    float in3_ = 0, back3_ = 0, gate_ = 0, dc_ = 0, bend1_ = 0, bend2_ = 0, bend3_ = 0;

    // One state per capacitor, the op amp's output and its input pair, the diodes' last voltage
    float s3_ = 0, sA_ = 0, sB_ = 0, s9_ = 0, s10_ = 0, s11_ = 0, s12_ = 0, s13_ = 0, amp_ = 0, pair_ = 0, volts_ = 0;

    HalfBand<5> up_{kHalfBandSteep}, down_{kHalfBandSteep};
    CurveTable<256> tanh_;
    CurveTable<512> diodes_;  // their voltage with the filter open against the current sent into them
};

}  // namespace jamzero::dsp
