#include "audionode/dsp/pitch_effect.hpp"

#include <algorithm>
#include <cmath>

namespace audionode::dsp {

namespace {

constexpr float kMaxSemitones = 24.0f;
constexpr float kUnisonSemitones = 0.01f;

float clampedRatio(float semitones) { return std::exp2(std::clamp(semitones, -kMaxSemitones, kMaxSemitones) / 12.0f); }

}  // namespace

void PitchEffect::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    maxBlock_ = maxBlockSize;
    wet_.assign(maxBlockSize, 0.0f);
    shift_.assign(maxBlockSize, 0.0f);
    dry_.prepare(sampleRate, 0.010);
    tracker_.prepare(sampleRate);
    for (Voice& v : voice_) {
        v.shifter.prepare(sampleRate, 40.0f, false);
        v.level.prepare(sampleRate, 0.010);
        v.direct.prepare(sampleRate, 0.003);
    }
    reset();
}

void PitchEffect::reset() noexcept {
    first_ = true;
    tracker_.reset();
    tracking_ = false;
    for (Voice& v : voice_) {
        v.shifter.reset();
        v.ratio = 1.0f;
        v.running = false;
    }
}

void PitchEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min({input.frames, output.frames, maxBlock_});
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float dryTarget = std::clamp(params[kDry], 0.0f, 100.0f) * 0.01f;
    if (first_) dry_.setCurrentAndTarget(dryTarget);
    dry_.setTarget(dryTarget);

    const float* in = input.channels[0];
    float* out0 = output.channels[0];
    // The dry path and the voices are summed into a scratch copy so the input stays intact for in-place use
    for (uint32_t i = 0; i < frames; ++i) wet_[i] = in[i] * dry_.next();

    bool tracked = false;
    for (int k = 0; k < kVoices; ++k) {
        Voice& v = voice_[k];
        const float semitones = std::clamp(params[k == 0 ? kInterval1 : kInterval2], -kMaxSemitones, kMaxSemitones);
        const float levelTarget = std::clamp(params[k == 0 ? kLevel1 : kLevel2], 0.0f, 100.0f) * 0.01f;
        if (first_) {
            v.level.setCurrentAndTarget(levelTarget);
            v.direct.setCurrentAndTarget(std::fabs(semitones) < kUnisonSemitones ? 1.0f : 0.0f);
            v.ratio = clampedRatio(semitones);
        }
        v.level.setTarget(levelTarget);
        v.direct.setTarget(std::fabs(semitones) < kUnisonSemitones ? 1.0f : 0.0f);

        const bool silent = levelTarget == 0.0f && !v.level.isSmoothing() && v.level.current() == 0.0f;
        if (silent) {
            v.running = false;
            continue;
        }
        if (!v.running) {
            v.shifter.reset();
            v.ratio = clampedRatio(semitones);
            v.running = true;
        }

        // A new interval is reached within one block: the ratio ramps linearly across it
        const float previousRatio = v.ratio;
        v.ratio = clampedRatio(semitones);
        // Both voices shift the same input: its period and its pick attacks are followed once
        if (!tracked) {
            if (!tracking_) tracker_.reset();
            tracker_.push(in, frames);
            tracked = tracking_ = true;
        }
        for (uint32_t i = 0; i < frames; ++i) shift_[i] = in[i];
        v.shifter.process(shift_.data(), frames, previousRatio, v.ratio, &tracker_);
        for (uint32_t i = 0; i < frames; ++i) {
            const float d = v.direct.next();
            const float shifted = shift_[i] * (1.0f - d) + in[i] * d;
            wet_[i] += shifted * v.level.next();
        }
    }
    first_ = false;
    if (!tracked) tracking_ = false;

    for (uint32_t i = 0; i < frames; ++i) out0[i] = wet_[i];
    for (uint32_t c = 1; c < channels; ++c) std::copy(out0, out0 + frames, output.channels[c]);
}

CostEstimate PitchEffect::estimateCost() const {
    CostEstimate c;
    c.name = "pitch";
    // Per voice: two biquads, two cubic reads and the fade (about 35), plus a match of 17 windows of 240 samples at each jump,
    // up to one jump every 55 samples (a high note two octaves up). The tracker scores one 120-sample window per sample.
    c.macsPerSample = (35.0 + 4800.0 / 55.0) * kVoices + 120.0;
    c.otherOpsPerSample = 8.0 * kVoices + 8.0;
    c.stateBytes = 20 * 1024 * kVoices + 5 * 1024;  // delay line and match windows of each voice, decimated copy and scores of the tracker
    c.latencySamples = 0;                // the dry path has none; a shifted voice is one period of the note behind (12 ms on E2)
    return c;
}

}  // namespace audionode::dsp
