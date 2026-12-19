#include "jamzero/dsp/pitch_sequencer_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

constexpr float kMaxSemitones = 24.0f;
constexpr float kUnisonSemitones = 0.01f;

float ratioOf(float semitones) { return std::exp2(semitones / 12.0f); }

}  // namespace

void PitchSequencerEffect::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    sampleRate_ = sampleRate;
    maxBlock_ = maxBlockSize;
    shift_.assign(maxBlockSize, 0.0f);
    shifter_.prepare(sampleRate, 40.0f, true);
    mix_.prepare(sampleRate, 0.020);
    direct_.prepare(sampleRate, 0.003);
    reset();
}

void PitchSequencerEffect::reset() noexcept {
    shifter_.reset();
    position_ = 0.0;
    step_ = 0;
    first_ = true;
    following_ = false;
}

void PitchSequencerEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min({input.frames, output.frames, maxBlock_});
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const double bpm = std::clamp(static_cast<double>(params[kTempo]), 20.0, 400.0);
    const int division = std::clamp(static_cast<int>(std::lround(params[kDivision])), 0, 5);
    const int steps = std::clamp(static_cast<int>(std::lround(params[kSteps])), 1, kMaxSteps);
    // A glide of g ms covers one semitone per g / |jump| ms: the whole jump takes g ms, as in motp
    const float glideSamples = std::max(1.0f, std::clamp(params[kGlide], 1.0f, 500.0f) * 0.001f * static_cast<float>(sampleRate_));
    const float mixTarget = std::clamp(params[kMix], 0.0f, 100.0f) * 0.01f;
    // While a song plays the place comes from the file at every block, in steps: nothing can drift
    const SongMap* const song = cue_ ? cue_->song : nullptr;
    const double stepLength = song ? 1.0 : kDivisions[division];
    const double quartersPerSample = song ? cue_->stepsPerFrame : bpm / 60.0 / static_cast<double>(sampleRate_);
    if (following_ != (song != nullptr)) {
        following_ = song != nullptr;
        position_ = 0.0;
    }
    if (song) position_ = cue_->step;

    const auto target = [&](int s) { return std::clamp(params[static_cast<size_t>(kFirstStep + s)], -kMaxSemitones, kMaxSemitones); };
    // The input filter is set once for the highest step: following each step would switch its coefficients at every change and ring
    float highest = 0.0f;
    for (int s = 0; s < steps; ++s) highest = std::max(highest, target(s));
    if (song) highest = std::max(highest, song->highest);
    shifter_.setFilterFloor(ratioOf(highest));
    if (first_) {
        semitones_ = goal_ = target(0);
        slope_ = 0.0f;
        mix_.setCurrentAndTarget(mixTarget);
        direct_.setCurrentAndTarget(std::fabs(semitones_) < kUnisonSemitones && mixTarget < 1.0f ? 1.0f : 0.0f);
    }
    mix_.setTarget(mixTarget);

    const float* in = input.channels[0];
    float* out0 = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) shift_[i] = in[i];

    // The block is cut at step boundaries; inside a piece the interval glides linearly towards the step's
    for (uint32_t done = 0; done < frames;) {
        const double index = std::floor(position_ / stepLength + 1e-9);
        step_ = static_cast<int>((static_cast<int64_t>(index) % steps + steps) % steps);  // negative before the first bar of a song
        const double toBoundary = ((index + 1.0) * stepLength - position_) / quartersPerSample;
        const uint32_t chunk = static_cast<uint32_t>(std::clamp<double>(std::ceil(toBoundary - 1e-6), 1.0, static_cast<double>(frames - done)));

        // A new goal sets the slope: the whole jump takes the glide time, as in motp
        float goal = target(step_);
        if (song) song->interval(static_cast<int64_t>(index), goal);
        if (goal != goal_) {
            goal_ = goal;
            shifter_.restart(ratioOf(goal));  // each step starts afresh: nothing of the old interval's head carries over
            slope_ = std::fabs(goal - semitones_) / glideSamples;
        }
        const float start = semitones_;
        const float move = slope_ * static_cast<float>(chunk);
        semitones_ = std::fabs(goal - start) <= move ? goal : start + std::copysign(move, goal - start);
        shifter_.process(shift_.data() + done, chunk, ratioOf(start), ratioOf(semitones_));

        // At unison the dry signal plays when it is mixed in: a delayed copy mixed with it would comb-filter. Fully wet there is
        // nothing to comb with, and switching between the two (a period apart) at every unison step would be heard
        const bool unison = std::fabs(semitones_) < kUnisonSemitones && std::fabs(goal) < kUnisonSemitones;
        direct_.setTarget(unison && mixTarget < 1.0f ? 1.0f : 0.0f);
        for (uint32_t i = done; i < done + chunk; ++i) {
            const float d = direct_.next();
            const float shifted = shift_[i] * (1.0f - d) + in[i] * d;
            const float wet = mix_.next();
            out0[i] = in[i] * (1.0f - wet) + shifted * wet;
        }
        position_ += static_cast<double>(chunk) * quartersPerSample;
        done += chunk;
    }
    // The position stays small: whole patterns are taken off
    const double pattern = stepLength * steps;
    if (!song && position_ > pattern * 1024.0) position_ = std::fmod(position_, pattern);
    first_ = false;
    for (uint32_t c = 1; c < channels; ++c) std::copy(out0, out0 + frames, output.channels[c]);
}

CostEstimate PitchSequencerEffect::estimateCost() const {
    CostEstimate c;
    c.name = "pitch sequencer";
    // One voice of PitchEffect with its own tracker (see its estimate); the sequencing itself is a few operations per step
    c.macsPerSample = 35.0 + 4800.0 / 55.0 + 120.0;
    c.otherOpsPerSample = 12.0;
    c.stateBytes = 20 * 1024 + 5 * 1024;
    c.latencySamples = 0;
    return c;
}

}  // namespace jamzero::dsp
