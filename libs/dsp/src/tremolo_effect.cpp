#include "jamzero/dsp/tremolo_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

constexpr float kSlowestHz = 1.0f, kSpeedRange = 12.0f;
constexpr float kEdgeSeconds = 0.003f;  // the chopped wave does not click

}  // namespace

float TremoloEffect::rateHz(float speed) noexcept { return kSlowestHz * std::pow(kSpeedRange, std::clamp(speed, 0.0f, 10.0f) * 0.1f); }

void TremoloEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    edge_ = 1.0f - std::exp(-kGroup / (kEdgeSeconds * sampleRate_));
    reset();
}

void TremoloEffect::reset() noexcept {
    phase_ = step_ = 0.0f;
    level_ = gain_ = 1.0f;
    left_ = 0;
}

void TremoloEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float depth = std::clamp(params[kDepth], 0.0f, 10.0f) * 0.1f;
    const bool square = params[kWave] >= 0.5f;
    const float advance = rateHz(params[kSpeed]) * kGroup / sampleRate_;

    const float* in = input.channels[0];
    float* out = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        if (left_ == 0) {
            phase_ += advance;
            if (phase_ >= 1.0f) phase_ -= 1.0f;
            const float down = square ? (phase_ < 0.5f ? 0.0f : 1.0f) : 0.5f - 0.5f * std::cos(6.2831853f * phase_);
            level_ += edge_ * (1.0f - depth * down - level_);
            step_ = (level_ - gain_) * (1.0f / kGroup);
            left_ = kGroup;
        }
        --left_;
        gain_ += step_;
        out[i] = in[i] * gain_;
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate TremoloEffect::estimateCost() const {
    CostEstimate c;
    c.name = "tremolo";
    c.macsPerSample = 2.0;
    c.otherOpsPerSample = 15.0;  // ASSUMED: the loop, and a cosine every 16 samples
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
