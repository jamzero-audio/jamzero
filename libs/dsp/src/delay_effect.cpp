#include "audionode/dsp/delay_effect.hpp"

#include <algorithm>
#include <cmath>

namespace audionode::dsp {

namespace {

constexpr float kTwoPi = 6.28318530718f;

// Cheap sine-like wave of a phase in 0..1 (parabolic approximation, no libm per sample)
float wave(float phase) noexcept {
    const float x = phase * 2.0f - 1.0f;
    return 4.0f * x * (1.0f - std::fabs(x));
}

// Gain-neutral for small signals, bounded for large ones: keeps the repeats of a saturated unit from running away
float softClip(float x) noexcept { return x / (1.0f + 0.3f * std::fabs(x)); }

}  // namespace

void DelayEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = sampleRate;
    size_ = static_cast<int>(maxTimeMs(kind_) * 0.001f * static_cast<float>(sampleRate)) + 128;
    line_.assign(static_cast<size_t>(size_), 0.0f);
    reset();
}

void DelayEffect::reset() noexcept {
    std::fill(line_.begin(), line_.end(), 0.0f);
    write_ = 0;
    lowpass_ = highpass_ = 0.0f;
    phaseA_ = phaseB_ = 0.0f;
    first_ = true;
}

void DelayEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0 || size_ == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float sr = static_cast<float>(sampleRate_);
    const float maxMs = maxTimeMs(kind_);
    const float targetDelay = std::clamp(params[kTime], 1.0f, maxMs) * 0.001f * sr;
    const float feedbackTarget = std::clamp(params[kFeedback], 0.0f, 95.0f) * 0.01f;
    const float levelTarget = std::clamp(params[kLevel], 0.0f, 100.0f) * 0.01f;
    const float tone = std::clamp(params[kTone], 0.0f, 100.0f) * 0.01f;
    const float mod = kind_ == Kind::Digital ? 0.0f : std::clamp(params[kMod], 0.0f, 100.0f) * 0.01f;
    if (first_) {
        delay_ = targetDelay;
        feedback_ = feedbackTarget;
        level_ = levelTarget;
        first_ = false;
    }

    // Repeat brightness: 1 kHz to 12 kHz; the analog and tape repeats are never brighter than their hardware
    float cutoff = 1000.0f * std::pow(12.0f, tone);
    if (kind_ == Kind::Analog) cutoff = std::min(cutoff, 3500.0f);
    if (kind_ == Kind::Tape) cutoff = std::min(cutoff, 5000.0f);
    const float lowCoeff = 1.0f - std::exp(-kTwoPi * cutoff / sr);
    const float highCoeff = 1.0f - std::exp(-kTwoPi * 120.0f / sr);  // tape: thinner low end in the repeats
    const float smooth = 1.0f - std::exp(-1.0f / (0.030f * sr));     // 30 ms: a time change glides like a real unit

    // Modulation: analog is one slow wobble, tape is wow plus flutter
    const float rateA = (kind_ == Kind::Analog ? 0.7f : 0.6f) / sr;
    const float rateB = 7.0f / sr;
    const float depthA = mod * (kind_ == Kind::Analog ? 1.5f : 2.5f) * 0.001f * sr;
    const float depthB = kind_ == Kind::Tape ? mod * 0.25f * 0.001f * sr : 0.0f;
    const float maxDelay = static_cast<float>(size_ - 8);

    const float* in = input.channels[0];
    float* out = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        delay_ += (targetDelay - delay_) * smooth;
        feedback_ += (feedbackTarget - feedback_) * 0.002f;
        level_ += (levelTarget - level_) * 0.002f;

        float d = delay_;
        if (mod > 0.0f) {
            d += wave(phaseA_) * depthA + wave(phaseB_) * depthB;
            phaseA_ += rateA;
            phaseA_ -= static_cast<float>(phaseA_ >= 1.0f);
            phaseB_ += rateB;
            phaseB_ -= static_cast<float>(phaseB_ >= 1.0f);
        }
        d = std::clamp(d, 2.0f, maxDelay);

        // Linear interpolation between the two samples around the read position
        const int di = static_cast<int>(d);
        const float frac = d - static_cast<float>(di);
        int p0 = write_ - di;
        if (p0 < 0) p0 += size_;
        int p1 = p0 - 1;
        if (p1 < 0) p1 += size_;
        const float wet = line_[static_cast<size_t>(p0)] + (line_[static_cast<size_t>(p1)] - line_[static_cast<size_t>(p0)]) * frac;

        float fb = wet;
        lowpass_ += (fb - lowpass_) * lowCoeff;
        fb = lowpass_;
        if (kind_ == Kind::Tape) {
            highpass_ += (fb - highpass_) * highCoeff;
            fb -= highpass_;
        }
        if (kind_ != Kind::Digital) fb = softClip(fb);

        const float x = in[i];
        line_[static_cast<size_t>(write_)] = x + fb * feedback_;
        if (++write_ == size_) write_ = 0;
        out[i] = x + wet * level_;
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate DelayEffect::estimateCost() const {
    CostEstimate c;
    c.name = kind_ == Kind::Digital ? "delay_digital" : kind_ == Kind::Analog ? "delay_analog" : "delay_tape";
    c.macsPerSample = kind_ == Kind::Digital ? 6.0 : 10.0;  // ASSUMED: interpolation, smoothing and the feedback filters
    c.otherOpsPerSample = kind_ == Kind::Digital ? 14.0 : 24.0;
    const double samples = static_cast<double>(maxTimeMs(kind_)) * 0.001 * 48000.0 + 128.0;
    c.stateBytes = static_cast<uint64_t>(samples * sizeof(float));
    return c;
}

}  // namespace audionode::dsp
