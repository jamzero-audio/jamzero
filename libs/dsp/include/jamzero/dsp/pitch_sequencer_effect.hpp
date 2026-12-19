#pragma once

#include <vector>

#include "jamzero/dsp/pitch_shifter.hpp"
#include "jamzero/dsp/smoothed_value.hpp"
#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Pitch sequencer (ported from the motp project): one shifted voice whose interval steps through a pattern of up to 16 steps at a
// tempo, gliding from one to the next, mixed with the dry signal. The node has no host clock, so the tempo is a parameter and the
// pattern runs free from the moment the stage starts; while a song plays its steps and their timing are the song's.
class PitchSequencerEffect final : public StageEffect {
public:
    // Parameter indexes: tempo (BPM), division (index of kDivisions), number of steps, glide (ms), mix (%), then the steps (semitones)
    enum Param { kTempo, kDivision, kSteps, kGlide, kMix, kFirstStep };
    static constexpr int kMaxSteps = 16;
    static constexpr int kParamCount = kFirstStep + kMaxSteps;
    // Length of a step in quarter notes: 1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32
    static constexpr double kDivisions[6] = {1.0, 0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125};

    StageType type() const noexcept override { return StageType::PitchSequencer; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    void setSongCue(const SongCue* cue) noexcept override { cue_ = cue; }
    CostEstimate estimateCost() const override;

    // Step playing now (0-based)
    int currentStep() const noexcept { return step_; }
    // Delay of the shifted signal now, in samples
    float delaySamples() const noexcept { return shifter_.delaySamples(); }

private:
    PitchShifter shifter_;
    SmoothedValue mix_;     // share of the shifted signal
    SmoothedValue direct_;  // 1 = the dry signal replaces the shifted one (a unison step keeps the delay out of the sound)
    std::vector<float> shift_;
    uint32_t sampleRate_ = 48000;
    uint32_t maxBlock_ = 0;
    double position_ = 0.0;     // quarter notes since the stage started
    float semitones_ = 0.0f;    // interval now, gliding towards the step's
    float goal_ = 0.0f;         // interval of the step playing
    float slope_ = 0.0f;        // semitones per sample of the glide towards it
    int step_ = 0;
    bool first_ = true;
    const SongCue* cue_ = nullptr;  // of the next block
    bool following_ = false;        // the last block followed a song
};

}  // namespace jamzero::dsp
