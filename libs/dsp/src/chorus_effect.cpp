#include "jamzero/dsp/chorus_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

constexpr float kTwoPi = 6.2831853f;
constexpr float kMiddleMs = 7.0f, kMaxSwayMs = 4.0f;
constexpr float kMaxDetune = 0.0234f;  // 40 cents either way
constexpr float kSlowestHz = 0.1f, kSpeedRange = 80.0f;
constexpr float kDarkHz = 7000.0f;     // the copy goes through a first-order high cut, as the old delay chips did

}  // namespace

float ChorusEffect::rateHz(float speed) noexcept { return kSlowestHz * std::pow(kSpeedRange, std::clamp(speed, 0.0f, 10.0f) * 0.1f); }

// The detune of a sine sway is 2 pi x rate x length
float ChorusEffect::swayMs(float speed, float depth) noexcept {
    return std::clamp(depth, 0.0f, 10.0f) * 0.1f * std::min(kMaxSwayMs, 1000.0f * kMaxDetune / (kTwoPi * rateHz(speed)));
}

void ChorusEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    uint32_t size = 64;
    while (static_cast<float>(size) < (kMiddleMs + kMaxSwayMs) * 0.001f * sampleRate_ + 8.0f) size *= 2;
    line_.assign(size, 0.0f);
    mask_ = size - 1;
    darkStep_ = 1.0f - std::exp(-kTwoPi * kDarkHz / sampleRate_);
    dry_.prepare(sampleRate, 0.010);
    wet_.prepare(sampleRate, 0.010);
    reset();
}

void ChorusEffect::reset() noexcept {
    std::fill(line_.begin(), line_.end(), 0.0f);
    write_ = 0;
    phase_ = sway_ = offset_ = step_ = dark_ = 0.0f;
    left_ = 0;
    first_ = true;
}

// Cubic (Hermite) interpolation `delay` samples behind the newest one
float ChorusEffect::read(float delay) const noexcept {
    const auto whole = static_cast<uint32_t>(delay);
    const float t = delay - static_cast<float>(whole);
    const uint32_t at = write_ - whole;
    const float a = line_[(at + 1) & mask_], b = line_[at & mask_], c = line_[(at - 1) & mask_], d = line_[(at - 2) & mask_];
    const float c1 = 0.5f * (c - a);
    const float c3 = 1.5f * (b - c) + 0.5f * (d - a);
    const float c2 = a - b + c1 - c3;
    return ((c3 * t + c2) * t + c1) * t + b;
}

void ChorusEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    // Equal power between the two, so the level stays about the same at any mix
    const float mix = std::clamp(params[kMix], 0.0f, 100.0f) * 0.01f;
    const float dry = std::cos(0.25f * kTwoPi * mix), wet = std::sin(0.25f * kTwoPi * mix);
    const float sway = swayMs(params[kSpeed], params[kDepth]) * 0.001f * sampleRate_;
    if (first_) {
        dry_.setCurrentAndTarget(dry);
        wet_.setCurrentAndTarget(wet);
        sway_ = sway;
        first_ = false;
    }
    dry_.setTarget(dry);
    wet_.setTarget(wet);
    const float advance = rateHz(params[kSpeed]) * kGroup / sampleRate_;
    const float glide = std::min(1.0f, kGroup / (0.030f * sampleRate_));
    const float middle = kMiddleMs * 0.001f * sampleRate_;

    const float* inL = input.channels[0];
    const float* inR = channels > 1 ? input.channels[1] : inL;
    float* outL = output.channels[0];
    float* outR = channels > 1 ? output.channels[1] : nullptr;
    for (uint32_t i = 0; i < frames; ++i) {
        if (left_ == 0) {
            phase_ += advance;
            if (phase_ >= 1.0f) phase_ -= 1.0f;
            sway_ += glide * (sway - sway_);
            step_ = (sway_ * std::sin(kTwoPi * phase_) - offset_) * (1.0f / kGroup);
            left_ = kGroup;
        }
        --left_;
        offset_ += step_;
        const float x = 0.5f * (inL[i] + inR[i]);
        dark_ += darkStep_ * (x - dark_);
        write_ = (write_ + 1) & mask_;
        line_[write_] = dark_;
        const float d = dry_.next() * x, w = wet_.next();
        outL[i] = d + w * read(middle + offset_);
        if (outR) outR[i] = d + w * read(middle - offset_);
    }
    for (uint32_t c = 2; c < channels; ++c) std::copy(outL, outL + frames, output.channels[c]);
}

CostEstimate ChorusEffect::estimateCost() const {
    CostEstimate c;
    c.name = "chorus";
    c.macsPerSample = 2.0 * 9.0 + 5.0;  // two cubic reads, the high cut and the mix
    c.otherOpsPerSample = 45.0;         // ASSUMED: their indexes and loads, a sine every 16 samples
    c.stateBytes = sizeof(*this) + line_.size() * sizeof(float);
    return c;
}

}  // namespace jamzero::dsp
