#pragma once

#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Guitar compressor: one Intensity knob lowers the threshold and makes up the level, the release follows what is played.
// The gain is computed every 8 samples in dB and ramped over the next 8; the signal itself has no latency.
// Every constant (threshold range, knee, ratio, reference level, release times) is ours and ASSUMED: no listening test yet.
class CompressorEffect final : public StageEffect {
public:
    // Intensity and attack 0..10, volume in dB, mix in percent
    enum Param { kIntensity, kAttack, kVolume, kMix, kParamCount };

    StageType type() const noexcept override { return StageType::Compressor; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

    // Gain reduction in dB (>= 0) of a steady level at an intensity
    static float reductionDb(float levelDb, float intensity) noexcept;
    // Attack time of a knob position (ms)
    static float attackMs(float knob) noexcept;

private:
    static constexpr int kGroup = 8;  // samples per gain computation

    float groupGain(float peak, const StageParams& params) noexcept;

    float groupRate_ = 6000.0f;     // gain computations per second
    float envelopeDecay_ = 0.0f;    // per group
    float fastRelease_ = 0.0f, slowAttack_ = 0.0f, slowRelease_ = 0.0f, glide_ = 0.0f;  // one-pole steps per group
    float attackKnob_ = -1.0f, attack_ = 0.0f;  // the attack step and the knob it was computed for

    float envelope_ = 0.0f;         // peak level, linear
    float fastDb_ = 0.0f, slowDb_ = 0.0f;  // gain reduction of a note, and of sustained playing
    float intensity_ = 0.0f, volumeDb_ = 0.0f, mix_ = 0.0f;  // the knobs, gliding
    float peak_ = 0.0f;             // of the group being read
    int filled_ = 0;
    float gain_ = 1.0f, step_ = 0.0f;
    float ceiling_ = 1.0f;          // full scale times the volume
    bool first_ = true;
};

}  // namespace jamzero::dsp
