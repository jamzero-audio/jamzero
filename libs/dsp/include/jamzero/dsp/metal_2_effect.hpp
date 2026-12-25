#pragma once

#include "jamzero/dsp/curve_table.hpp"
#include "jamzero/dsp/half_band.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// The high-gain distortion with a sweepable mid of 1991, after its service schematic: a hump at 1 kHz, up to 48 dB of gain, silicon diodes to ground,
// two narrow peaks (105 Hz and 4.9 kHz), then the low, high and mid controls. Every op amp saturates at its supply. Checked against ngspice.
class Metal2Effect final : public StageEffect {
public:
    // 0..10, as on the pedal: 5 is flat for the low, the mid and the high
    enum Param { kDistortion, kLow, kMid, kMidFreq, kHigh, kLevel, kParamCount };

    // A digital full scale is 1 Vrms at the jack (the ES8388's)
    static constexpr float kVoltsFullScale = 1.41421356f;

    StageType type() const noexcept override { return StageType::Metal2; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

private:
    static constexpr int kGroup = 16;  // samples between two steps of a gliding knob

    // A simulated coil and its capacitor to ground (two capacitors around a follower), seen from its one terminal: i = g v + j
    struct Resonator {
        float g1 = 0, g2 = 0;            // 2C/T of the capacitors
        float yA = 0, y2 = 0;            // what is behind the first one
        float bA = 0, b2 = 0;            // the follower's input
        float open = 0, g = 0;
        float s1 = 0, s2 = 0;
        void set(float c1, float c2, float series, float bias, float load, float re, float beta) noexcept;
        float j() const noexcept { return y2 * s2 - yA * open * (s1 + y2 * s2); }
        float step(float v) noexcept;  // the current, and the capacitors a sample later
    };

    void setDistortion(float knob) noexcept;
    void setTone(float low, float high) noexcept;
    void setMid(float mid, float freq) noexcept;
    float half(float volts) noexcept;  // from the first op amp to the diodes' filter, at twice the rate
    float tick(float volts) noexcept;

    float sampleRate_ = 48000.0f;
    std::array<float, 6> knobs_{};  // 0..1, gliding; the level is a gain
    float glide_ = 0, levelGlide_ = 0;
    int left_ = 0;
    bool first_ = true;

    // Input high-pass, first op amp with its hump
    float in_ = 0, g32_ = 0, feed1_ = 0, ease1_ = 0;
    Resonator hump_;
    // The filter between the two op amps
    float g31_ = 0, g29_ = 0, node31_ = 0, series29_ = 0;
    // The second op amp
    float leg_ = 0, back30_ = 0, g28_ = 0, feed2_ = 0, ease2_ = 0, held2_ = 0;
    // The diodes and the filter behind them
    float back27_ = 0, send_ = 0, load_ = 0, join_ = 0, tap_ = 0, branch23_ = 0, back23_ = 0;
    // The two peaks
    Resonator low_, high_;
    // Low and high controls
    Resonator bass_;
    float treble_ = 0, trebleBack_ = 0;
    float bassG_ = 0, trebleG_ = 0, bassE_ = 0, trebleE_ = 0, bassP_ = 0, trebleP_ = 0, held4_ = 0;  // op amp within its supply
    float bassTop_ = 0, bassEnd_ = 0, bassT_ = 0, trebleTop_ = 0, trebleEnd_ = 0, trebleT_ = 0;       // and against it
    float mPP_ = 0, mPM_ = 0, mMM_ = 0;
    // The mid's bridge
    float mid_ = 0, g36_ = 0, g43_ = 0, arm_ = 0, wien_ = 0, wienE_ = 0, bridge_ = 0;
    float before_ = 0, after_ = 0;  // the coupling capacitors

    // One state per capacitor left
    float s33_ = 0, s32_ = 0, s31_ = 0, s29_ = 0, s30_ = 0, s28_ = 0, s27_ = 0, s23_ = 0, s44_ = 0, s36_ = 0, s43_ = 0, sBefore_ = 0, sAfter_ = 0;

    HalfBand<5> up_{kHalfBandSteep}, down_{kHalfBandSteep};
    CurveTable<512> diodes_;  // their voltage against the current sent into them, the filter behind included
};

}  // namespace jamzero::dsp
