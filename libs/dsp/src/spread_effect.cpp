#include "jamzero/dsp/spread_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kLowestPassHz = 300.0f, kHighestPassHz = 6000.0f;  // the allpasses are spread evenly between them, in octaves
constexpr float kTiltHz = 160.0f;    // the tilt's allpass: the copy adds below it and takes away above
constexpr float kMostTilt = 0.8f;    // of the sound itself, at 100%
constexpr float kGlideSeconds = 0.020f;

// Coefficient of a first-order allpass that turns by 90 degrees at `hz`
float passAt(float hz, float sampleRate) noexcept {
    const float t = std::tan(kPi * hz / sampleRate);
    return (t - 1.0f) / (t + 1.0f);
}

}  // namespace

void SpreadEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    for (size_t i = 0; i < kPasses; ++i) {
        const float part = static_cast<float>(i) / static_cast<float>(kPasses - 1);
        pass_[i] = passAt(kLowestPassHz * std::pow(kHighestPassHz / kLowestPassHz, part), sampleRate_);
    }
    tiltPass_ = passAt(kTiltHz, sampleRate_);
    width_.prepare(sampleRate, kGlideSeconds);
    tilt_.prepare(sampleRate, kGlideSeconds);
    reset();
}

void SpreadEffect::reset() noexcept {
    past_.fill(0.0f);
    tiltIn_ = tiltOut_ = low_ = 0.0f;
    left_ = 0;
    first_ = true;
}

void SpreadEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;
    // One channel: the sum of the two sides, which is the input
    if (channels == 1) {
        if (output.channels[0] != input.channels[0]) std::copy(input.channels[0], input.channels[0] + frames, output.channels[0]);
        return;
    }

    const float width = std::clamp(params[kWidth], 0.0f, 100.0f) * 0.01f;
    const float tilt = std::clamp(params[kTilt], -100.0f, 100.0f) * 0.01f * kMostTilt;
    const float cutHz = std::clamp(params[kLowCut], 20.0f, 0.4f * sampleRate_);
    if (first_) {
        width_.setCurrentAndTarget(width);
        tilt_.setCurrentAndTarget(tilt);
        cutHz_ = cutHz;
    }
    width_.setTarget(width);
    tilt_.setTarget(tilt);
    const float glide = std::min(1.0f, kGroup / (kGlideSeconds * sampleRate_));

    const float* inL = input.channels[0];
    const float* inR = input.channels[1];
    float* outL = output.channels[0];
    float* outR = output.channels[1];
    for (uint32_t i = 0; i < frames; ++i) {
        if (left_ == 0) {
            if (first_ || cutHz_ != cutHz) {
                cutHz_ += glide * (cutHz - cutHz_);
                if (std::fabs(cutHz - cutHz_) < 0.5f) cutHz_ = cutHz;
                const float g = std::tan(kPi * cutHz_ / sampleRate_);
                cut_ = g / (1.0f + g);
            }
            first_ = false;
            left_ = kGroup;
        }
        --left_;
        const float l = inL[i], r = inR[i];
        const float middle = 0.5f * (l + r);
        const float v = cut_ * (middle - low_);
        const float low = low_ + v;
        low_ = low + v;
        const float high = middle - low;

        float x = high;
        for (size_t p = 0; p < kPasses; ++p) {
            const float y = past_[p] + pass_[p] * (x - past_[p + 1]);
            past_[p] = x;
            x = y;
        }
        past_[kPasses] = x;
        tiltOut_ = tiltIn_ + tiltPass_ * (high - tiltOut_);
        tiltIn_ = high;

        const float side = width_.next() * x + tilt_.next() * tiltOut_;
        outL[i] = l + side;
        outR[i] = r - side;
    }
    for (uint32_t c = 2; c < channels; ++c) std::copy(outL, outL + frames, output.channels[c]);
}

CostEstimate SpreadEffect::estimateCost() const {
    CostEstimate c;
    c.name = "spread";
    c.macsPerSample = static_cast<double>(kPasses) + 6.0;
    c.otherOpsPerSample = 4.0 * static_cast<double>(kPasses) + 14.0;  // ASSUMED: each allpass waits for the one before
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
