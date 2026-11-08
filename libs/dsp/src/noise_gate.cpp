#include "audionode/dsp/noise_gate.hpp"

#include <algorithm>
#include <cmath>

#include "audionode/dsp/db.hpp"

namespace audionode::dsp {

namespace {

// One-pole smoothing coefficient for a time constant in milliseconds
float timeCoeff(double sampleRate, float ms) {
    if (ms <= 0.0f) return 0.0f;
    return static_cast<float>(std::exp(-1.0 / (sampleRate * static_cast<double>(ms) * 0.001)));
}

}  // namespace

NoiseGate::NoiseGate(const NoiseGateParams& params) : params_(params) {
    applyParams(params_);
    gain_ = floorGain_;
}

void NoiseGate::setParams(const NoiseGateParams& params) { pending_.tryPush(params); }

void NoiseGate::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = sampleRate;
    applyParams(params_);
    reset();
}

void NoiseGate::reset() noexcept {
    envelope_ = 0.0f;
    gain_ = floorGain_;
    holdCounter_ = 0;
    open_ = false;
}

void NoiseGate::applyParams(const NoiseGateParams& p) noexcept {
    params_ = p;
    openThreshold_ = dbToLinear(p.thresholdDb);
    closeThreshold_ = dbToLinear(p.thresholdDb - std::max(p.hysteresisDb, 0.0f));
    floorGain_ = dbToLinear(p.floorDb);
    envRelease_ = timeCoeff(sampleRate_, 5.0f);
    gainAttack_ = timeCoeff(sampleRate_, p.attackMs);
    gainRelease_ = timeCoeff(sampleRate_, p.releaseMs);
    holdSamples_ = static_cast<uint32_t>(sampleRate_ * static_cast<double>(p.holdMs) * 0.001);
}

void NoiseGate::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    NoiseGateParams latest;
    bool changed = false;
    while (pending_.tryPop(latest)) changed = true;
    if (changed) applyParams(latest);

    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    for (uint32_t i = 0; i < input.frames; ++i) {
        float peak = 0.0f;
        for (uint32_t c = 0; c < channels; ++c) peak = std::max(peak, std::fabs(input.channels[c][i]));

        // Instant attack, smooth release peak envelope
        envelope_ = peak > envelope_ ? peak : peak + (envelope_ - peak) * envRelease_;

        if (envelope_ >= openThreshold_) {
            open_ = true;
            holdCounter_ = holdSamples_;
        } else if (open_ && envelope_ < closeThreshold_) {
            if (holdCounter_ > 0) {
                --holdCounter_;
            } else {
                open_ = false;
            }
        }

        const float target = open_ ? 1.0f : floorGain_;
        const float coeff = target > gain_ ? gainAttack_ : gainRelease_;
        gain_ = target + (gain_ - target) * coeff;

        for (uint32_t c = 0; c < channels; ++c) output.channels[c][i] = input.channels[c][i] * gain_;
    }
    output.frames = input.frames;
    output.samplePosition = input.samplePosition;
}

}  // namespace audionode::dsp
