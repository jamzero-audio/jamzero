#pragma once

#include <vector>

#include "jamzero/dsp/pitch_shifter.hpp"
#include "jamzero/dsp/smoothed_value.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Synth sequencer: the guitar through synth voices opened one step at a time. A step at 0 opens the direct voice, a step below 0 adds
// the shifted voice under it, a step above 0 plays the shifted voice alone, held. Each voice has a resonant low-pass and an envelope that
// restart at every step. One shifter is enough: only one shifted voice is open at a time. The pattern runs free, and starts over with
// the first note after a silence; while a song plays its steps and their timing are the song's.
class SynthSequencerEffect final : public StageEffect {
public:
    // Parameter indexes: tempo (BPM), division (PitchSequencerEffect::kDivisions), number of steps, share of the synth voices against the
    // plain sequenced sound (%), snap and resonance (0..10), cutoff (Hz), decay (ms), fat and punch (0..10), level of the shifted voices
    // (dB), then the steps (semitones)
    enum Param { kTempo, kDivision, kSteps, kSynth, kSnap, kResonance, kTone, kDecay, kFat, kPunch, kOctaves, kFirstStep };
    static constexpr int kMaxSteps = 16;
    static constexpr int kParamCount = kFirstStep + kMaxSteps;

    StageType type() const noexcept override { return StageType::SynthSequencer; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    void setSongCue(const SongCue* cue) noexcept override { cue_ = cue; }
    CostEstimate estimateCost() const override;

    // Step playing now (0-based)
    int currentStep() const noexcept { return step_; }

private:
    // A voice: its envelope, the gate of its plain sound and its filter (trapezoidal state variable low-pass)
    struct Voice {
        float level = 0.0f, sweep = 0.0f, gate = 0.0f;
        float s1 = 0.0f, s2 = 0.0f;
        float a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
        bool open = false, rising = false, struck = false, held = false;
    };
    void start(Voice& v, bool open, bool held) noexcept;
    void setFilter(Voice& v, float cutoff, float damping, float sweepOctaves) const noexcept;
    void watchSilence(const float* in, uint32_t frames) noexcept;

    PitchShifter shifter_;
    SmoothedValue synth_;
    std::vector<float> shift_;
    Voice direct_, shifted_;
    uint32_t sampleRate_ = 48000;
    uint32_t maxBlock_ = 0;
    uint32_t quiet_ = 0;      // samples since the input was last loud
    uint32_t control_ = 0;    // samples before the filters follow their envelopes again
    double position_ = 0.0;   // quarter notes since the pattern started
    float interval_ = 0.0f;   // semitones of the shifted voice
    float shiftLevel_ = 0.0f, shiftGoal_ = 0.0f;  // level of the shifted voice (low or high), and where it glides to
    float level_ = 0.0f;      // peak of the input, falling slowly: the saturation of the voices follows it
    float low1_ = 0.0f, low2_ = 0.0f, body_ = 0.0f;  // the guitar's lows kept under the voices, and their level
    float hush_ = 1.0f, accent_ = 0.0f;              // punch: the gap before a step and the accent after it
    int64_t lastIndex_ = INT64_MIN;  // step counted from the start of the pattern
    int step_ = 0;
    bool first_ = true;
    const SongCue* cue_ = nullptr;  // of the next block
    bool following_ = false;        // the last block followed a song
};

}  // namespace jamzero::dsp
