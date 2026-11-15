#include "audionode/dsp/whammy.hpp"

#include <algorithm>
#include <cmath>

namespace audionode::dsp {

namespace {

constexpr float kMaxSemitones = 24.0f;
constexpr float kUnisonSemitones = 0.01f;

}  // namespace

Whammy::Whammy(const WhammyParams& params) : params_(params) {}

void Whammy::setParams(const WhammyParams& params) { pending_.tryPush(params); }

void Whammy::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    sampleRate_ = sampleRate;
    maxBlock_ = maxBlockSize;
    shifter_.prepare(sampleRate);
    wet_.assign(maxBlockSize, 0.0f);
    mix_.prepare(sampleRate, 0.010);
    direct_.prepare(sampleRate, 0.003);
    reset();
}

void Whammy::reset() noexcept {
    shifter_.reset();
    ratio_ = std::exp2(std::clamp(params_.semitones, -kMaxSemitones, kMaxSemitones) / 12.0f);
    mix_.setCurrentAndTarget(std::clamp(params_.mix, 0.0f, 1.0f));
    direct_.setCurrentAndTarget(std::fabs(params_.semitones) < kUnisonSemitones ? 1.0f : 0.0f);
}

void Whammy::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    WhammyParams latest;
    bool changed = false;
    while (pending_.tryPop(latest)) changed = true;
    if (changed) params_ = latest;

    const uint32_t frames = std::min({input.frames, output.frames, maxBlock_});
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;

    // A new interval is reached within one block: the ratio ramps linearly across it
    const float target = std::clamp(params_.semitones, -kMaxSemitones, kMaxSemitones);
    const float previousRatio = ratio_;
    ratio_ = std::exp2(target / 12.0f);

    mix_.setTarget(std::clamp(params_.mix, 0.0f, 1.0f));
    direct_.setTarget(std::fabs(target) < kUnisonSemitones ? 1.0f : 0.0f);

    const float* dry = input.channels[0];
    for (uint32_t i = 0; i < frames; ++i) wet_[i] = dry[i];
    shifter_.process(wet_.data(), frames, previousRatio, ratio_);

    float* out0 = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        const float d = direct_.next();
        const float m = mix_.next();
        const float x = dry[i];
        const float shifted = wet_[i] * (1.0f - d) + x * d;
        out0[i] = x * (1.0f - m) + shifted * m;
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out0, out0 + frames, output.channels[c]);
}

}  // namespace audionode::dsp
