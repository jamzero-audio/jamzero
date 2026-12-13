#include "jamzero/dsp/phaser_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

constexpr float kLowestHz = 150.0f;  // allpass corner at the bottom of the sweep (24 kohm and 47 nF: 141 Hz)
constexpr float kOctaves = 3.4f;     // up to about 1.6 kHz: notches from 62 Hz to 660 Hz and from 360 Hz to 3.8 kHz
constexpr float kSlowestHz = 0.1f, kSpeedRange = 80.0f;
constexpr float kBlockFeedback = 0.35f;
constexpr float kPi = 3.14159265f;

}  // namespace

float PhaserEffect::rateHz(float speed) noexcept { return kSlowestHz * std::pow(kSpeedRange, std::clamp(speed, 0.0f, 10.0f) * 0.1f); }

// A triangle in octaves: the sweep sounds even from end to end
float PhaserEffect::coefficient() const noexcept {
    const float triangle = phase_ < 0.5f ? 2.0f * phase_ : 2.0f - 2.0f * phase_;
    const float t = std::tan(kPi * kLowestHz * std::exp2(kOctaves * triangle) / sampleRate_);
    return (t - 1.0f) / (t + 1.0f);
}

void PhaserEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    feedback_.prepare(sampleRate, 0.010);
    reset();
}

void PhaserEffect::reset() noexcept {
    phase_ = step_ = 0.0f;
    coeff_ = coefficient();
    left_ = 0;
    state_ = {};
    first_ = true;
}

void PhaserEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float feedback = params[kVersion] >= 0.5f ? kBlockFeedback : 0.0f;
    if (first_) feedback_.setCurrentAndTarget(feedback);
    first_ = false;
    feedback_.setTarget(feedback);
    const float advance = rateHz(params[kSpeed]) * kGroup / sampleRate_;

    const float* in = input.channels[0];
    float* out = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        if (left_ == 0) {
            phase_ += advance;
            if (phase_ >= 1.0f) phase_ -= 1.0f;
            step_ = (coefficient() - coeff_) * (1.0f / kGroup);
            left_ = kGroup;
        }
        --left_;
        coeff_ += step_;
        const float a = coeff_, x = in[i];
        // Each allpass gives a * input + state, so the loop is solved for its output without a delay in it
        const float rest = ((state_[0] * a + state_[1]) * a + state_[2]) * a + state_[3];
        const float a4 = a * a * a * a, k = feedback_.next();
        float u = k == 0.0f ? x : x + k * (a4 * x + rest) / (1.0f - k * a4);
        for (float& s : state_) {
            const float y = a * u + s;
            s = u - a * y;
            u = y;
        }
        out[i] = 0.5f * (x + u);
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate PhaserEffect::estimateCost() const {
    CostEstimate c;
    c.name = "phaser_90";
    c.macsPerSample = 17.0;
    c.otherOpsPerSample = 35.0;  // ASSUMED: the division of the feedback loop, a tangent and a power every 16 samples
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
