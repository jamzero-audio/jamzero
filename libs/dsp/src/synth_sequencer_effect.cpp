#include "jamzero/dsp/synth_sequencer_effect.hpp"

#include <algorithm>
#include <cmath>

#include "jamzero/dsp/pitch_sequencer_effect.hpp"

namespace jamzero::dsp {

namespace {

constexpr float kMaxSemitones = 24.0f;
constexpr float kUnison = 0.01f;
constexpr int64_t kNoStep = INT64_MIN;  // no step played yet
constexpr uint32_t kControlSamples = 16;  // the filters follow their envelopes every 16 samples

// Measured on a live recording of Map of the Problematique: the low voice about 6 dB and the high one 8 dB under the direct one
constexpr float kLowLevel = 0.5f, kHighLevel = 0.4f;
// ASSUMED (set from the same recording, not by ear): the rest of the voices' shape
constexpr float kAttackMs = 1.0f, kReleaseMs = 8.0f, kGateMs = 2.0f, kSweepMs = 12.0f;
constexpr float kSustain = 0.15f;         // level a struck voice decays to
constexpr float kCloseOctaves = 1.5f;     // how far the filter closes while the voice decays
constexpr float kSnapOctaves = 0.35f;     // filter sweep at a step, per unit of snap
constexpr float kSnapGain = 0.15f;        // extra level at a step, per unit of snap
constexpr float kFatDrive = 0.5f;         // saturation of the voices, per unit of fat
constexpr float kBodyHz = 380.0f, kBodyLevel = 0.07f, kBodyOther = 0.4f;  // the lows under a high step, per unit of fat; their share under the others
constexpr float kGapMs = 12.0f, kAccentMs = 8.0f, kAccentGain = 0.06f;    // punch: the gap before a step, the accent after it
// A block under kQuiet for half a second, then one over kLoud: the pattern starts over (peak levels, ASSUMED)
constexpr float kQuiet = 0.005f, kLoud = 0.01f;

float ratioOf(float semitones) { return std::exp2(semitones / 12.0f); }
// Soft saturation: unity for small signals, 1 at most
float saturate(float x) { return x / (1.0f + std::fabs(x)); }
float coefficient(float ms, uint32_t sampleRate) { return 1.0f - std::exp(-1.0f / (ms * 0.001f * static_cast<float>(sampleRate))); }

}  // namespace

void SynthSequencerEffect::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    sampleRate_ = sampleRate;
    maxBlock_ = maxBlockSize;
    shift_.assign(maxBlockSize, 0.0f);
    shifter_.prepare(sampleRate, 40.0f, true);
    synth_.prepare(sampleRate, 0.020);
    reset();
}

void SynthSequencerEffect::reset() noexcept {
    shifter_.reset();
    direct_ = shifted_ = Voice{};
    position_ = 0.0;
    interval_ = 0.0f;
    shiftLevel_ = shiftGoal_ = 0.0f;
    level_ = low1_ = low2_ = body_ = accent_ = 0.0f;
    hush_ = 1.0f;
    lastIndex_ = kNoStep;
    quiet_ = 0;
    control_ = 0;
    step_ = 0;
    first_ = true;
    following_ = false;
}

// Opens or closes a voice at a step; an open one is struck again
void SynthSequencerEffect::start(Voice& v, bool open, bool held) noexcept {
    v.open = v.rising = open;
    if (!open) return;
    v.held = held;
    v.struck = true;
}

// Cutoff from the envelopes: swept up at the start of a step, closing with the level unless the voice is held
void SynthSequencerEffect::setFilter(Voice& v, float cutoff, float damping, float sweepOctaves) const noexcept {
    const float octaves = sweepOctaves * v.sweep + (v.held ? 0.0f : kCloseOctaves * (std::min(v.level, 1.0f) - 1.0f));
    const float hz = std::clamp(cutoff * std::exp2(octaves), 60.0f, 0.35f * static_cast<float>(sampleRate_));
    const float g = std::tan(3.14159265f * hz / static_cast<float>(sampleRate_));
    v.a1 = 1.0f / (1.0f + g * (g + damping));
    v.a2 = g * v.a1;
    v.a3 = g * v.a2;
}

// The first note after a silence starts the pattern over, so it falls with the playing
void SynthSequencerEffect::watchSilence(const float* in, uint32_t frames) noexcept {
    float peak = 0.0f;
    for (uint32_t i = 0; i < frames; ++i) peak = std::max(peak, std::fabs(in[i]));
    if (peak > kLoud && quiet_ > sampleRate_ / 2) {
        position_ = 0.0;
        lastIndex_ = kNoStep;
    }
    if (peak > kQuiet) quiet_ = 0;
    else quiet_ = std::min(quiet_ + frames, sampleRate_);
}

void SynthSequencerEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min({input.frames, output.frames, maxBlock_});
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const double bpm = std::clamp(static_cast<double>(params[kTempo]), 20.0, 400.0);
    const double ownLength = PitchSequencerEffect::kDivisions[std::clamp(static_cast<int>(std::lround(params[kDivision])), 0, 5)];
    const int steps = std::clamp(static_cast<int>(std::lround(params[kSteps])), 1, kMaxSteps);
    // While a song plays the place comes from the file at every block, in steps: nothing can drift
    const SongMap* const song = cue_ ? cue_->song : nullptr;
    const double stepLength = song ? 1.0 : ownLength;
    const double quartersPerSample = song ? cue_->stepsPerFrame : bpm / 60.0 / static_cast<double>(sampleRate_);
    if (following_ != (song != nullptr)) {
        following_ = song != nullptr;
        position_ = 0.0;
        lastIndex_ = kNoStep;
    }
    if (song) position_ = cue_->step;
    const float snap = std::clamp(params[kSnap], 0.0f, 10.0f);
    const float resonance = std::clamp(params[kResonance], 0.0f, 10.0f);
    const float damping = 1.414f * std::exp2(-0.4f * resonance);     // Q 0.7 to 11
    const float makeup = std::exp2(-0.1f * resonance);               // the peak does not add up to the whole of its gain
    const float tone = std::clamp(params[kTone], 100.0f, 12000.0f);
    const float attack = coefficient(kAttackMs, sampleRate_), release = coefficient(kReleaseMs, sampleRate_), gate = coefficient(kGateMs, sampleRate_);
    const float decay = coefficient(std::clamp(params[kDecay], 5.0f, 2000.0f), sampleRate_), sweep = coefficient(kSweepMs, sampleRate_);
    const float snapGain = kSnapGain * snap, sweepOctaves = kSnapOctaves * snap;
    const float synthTarget = std::clamp(params[kSynth], 0.0f, 100.0f) * 0.01f;

    const float octaves = std::pow(10.0f, 0.05f * std::clamp(params[kOctaves], -12.0f, 12.0f));

    const auto target = [&](int s) { return std::clamp(params[static_cast<size_t>(kFirstStep + s)], -kMaxSemitones, kMaxSemitones); };
    // Interval of the step playing: the song's, or the pattern of the effect
    const auto current = [&] {
        float semitones = 0.0f;
        return song && song->interval(lastIndex_, semitones) ? semitones : target(step_);
    };
    // As in the pitch sequencer: the shifter's input filter is set once for the highest step
    float highest = 0.0f;
    for (int s = 0; s < steps; ++s) highest = std::max(highest, target(s));
    if (song) highest = std::max(highest, song->highest);
    shifter_.setFilterFloor(ratioOf(highest));
    if (first_) synth_.setCurrentAndTarget(synthTarget);
    synth_.setTarget(synthTarget);

    const float* in = input.channels[0];
    float* out0 = output.channels[0];
    if (!song) watchSilence(in, frames);

    const float fat = std::clamp(params[kFat], 0.0f, 10.0f), punch = std::clamp(params[kPunch], 0.0f, 10.0f);
    float peak = 0.0f;
    for (uint32_t i = 0; i < frames; ++i) peak = std::max(peak, std::fabs(in[i]));
    level_ = std::max(peak, level_ * (1.0f - static_cast<float>(frames) / (0.3f * static_cast<float>(sampleRate_))));
    const float drive = kFatDrive * fat / std::max(level_, 1.0e-3f);  // relative to the playing: the same colour soft or loud
    const float driveGain = 1.0f + 0.5f * kFatDrive * fat;            // the level lost to the saturation (ASSUMED)
    const float bodyPole = 1.0f - std::exp(-6.2831853f * kBodyHz / static_cast<float>(sampleRate_));
    const float hushDepth = 1.0f - 0.1f * punch, accentFall = coefficient(kAccentMs, sampleRate_), accentGain = kAccentGain * punch;
    const double gapSamples = std::min<double>(kGapMs * 0.001 * sampleRate_, 0.2 * stepLength / quartersPerSample);
    std::copy(in, in + frames, shift_.begin());

    for (uint32_t done = 0; done < frames;) {
        const double index = std::floor(position_ / stepLength + 1e-9);
        const double toBoundary = ((index + 1.0) * stepLength - position_) / quartersPerSample;
        const uint32_t chunk = static_cast<uint32_t>(std::clamp<double>(std::ceil(toBoundary - 1e-6), 1.0, static_cast<double>(frames - done)));
        if (static_cast<int64_t>(index) != lastIndex_) {
            lastIndex_ = static_cast<int64_t>(index);
            step_ = static_cast<int>((lastIndex_ % steps + steps) % steps);  // negative before the first bar of a song
            const float goal = current();
            const bool unison = std::fabs(goal) < kUnison;
            // At 0 the shifter keeps its interval while its voice closes
            if (!unison) {
                if (goal != interval_) shifter_.restart(ratioOf(goal));
                interval_ = goal;
            }
            start(direct_, goal < kUnison, false);
            start(shifted_, !unison, goal > 0.0f);
            control_ = 0;
            accent_ = 1.0f;
        }
        shifter_.process(shift_.data() + done, chunk, ratioOf(interval_), ratioOf(interval_));

        const float interval = current();
        const float directGate = std::fabs(interval) < kUnison ? 1.0f : 0.0f;  // the plain sound: one voice at a time
        shiftGoal_ = (interval_ > 0.0f ? kHighLevel : kLowLevel) * octaves;  // followed while the step plays: the knob is live
        const float bodyGoal = kBodyLevel * fat * (interval >= kUnison ? 1.0f : kBodyOther);
        for (uint32_t i = done; i < done + chunk; ++i) {
            if (control_ == 0) {
                setFilter(direct_, tone, damping, sweepOctaves);
                setFilter(shifted_, tone, damping, sweepOctaves);
                control_ = kControlSamples;
            }
            --control_;
            shiftLevel_ += gate * (shiftGoal_ - shiftLevel_);
            const float x[2] = {in[i], shift_[i]};
            Voice* const voices[2] = {&direct_, &shifted_};
            float synth = 0.0f, plain = 0.0f;
            for (int k = 0; k < 2; ++k) {
                Voice& v = *voices[k];
                if (!v.open) {
                    v.level -= release * v.level;
                } else if (v.rising) {
                    v.level += attack * (1.05f - v.level);
                    v.rising = v.level < 1.0f;
                } else if (!v.held) {
                    v.level += decay * (kSustain - v.level);
                }
                // The snap rises as fast as the attack: an instant jump on a voice still ringing would click
                if (v.struck) {
                    v.sweep += attack * (1.05f - v.sweep);
                    v.struck = v.sweep < 1.0f;
                } else {
                    v.sweep -= sweep * v.sweep;
                }
                v.gate += gate * ((k == 0 ? directGate : 1.0f - directGate) - v.gate);
                const float v3 = x[k] - v.s2;
                const float v1 = v.a1 * v.s1 + v.a2 * v3;
                const float v2 = v.s2 + v.a2 * v.s1 + v.a3 * v3;
                v.s1 = 2.0f * v1 - v.s1;
                v.s2 = 2.0f * v2 - v.s2;
                const float voice = fat > 0.0f ? saturate(v2 * drive) / drive * driveGain : v2;
                synth += voice * v.level * (1.0f + snapGain * v.sweep) * (k == 0 ? 1.0f : shiftLevel_);
                plain += x[k] * v.gate;
            }
            const float share = synth_.next();
            low1_ += bodyPole * (in[i] - low1_);
            low2_ += bodyPole * (low1_ - low2_);
            body_ += gate * (bodyGoal - body_);
            const bool closing = toBoundary - static_cast<double>(i - done) <= gapSamples;
            hush_ += (closing ? gate : attack) * ((closing ? hushDepth : 1.0f) - hush_);
            accent_ -= accentFall * accent_;
            out0[i] = (plain * (1.0f - share) + (synth * makeup + low2_ * body_) * share) * hush_ * (1.0f + accentGain * accent_);
        }
        position_ += static_cast<double>(chunk) * quartersPerSample;
        done += chunk;
    }
    // The position stays small: whole patterns are taken off
    const double pattern = stepLength * steps;
    if (!song && position_ > pattern * 1024.0) {
        position_ = std::fmod(position_, pattern);
        lastIndex_ = static_cast<int64_t>(std::floor((position_ - quartersPerSample) / stepLength + 1e-9));
    }
    first_ = false;
    for (uint32_t c = 1; c < channels; ++c) std::copy(out0, out0 + frames, output.channels[c]);
}

CostEstimate SynthSequencerEffect::estimateCost() const {
    CostEstimate c;
    c.name = "synth sequencer";
    // The pitch sequencer's voice and tracker, then two filters, envelopes and their mix (ASSUMED)
    c.macsPerSample = 35.0 + 4800.0 / 55.0 + 120.0 + 24.0;
    c.otherOpsPerSample = 30.0;
    c.stateBytes = 20 * 1024 + 5 * 1024;
    c.latencySamples = 0;
    return c;
}

}  // namespace jamzero::dsp
