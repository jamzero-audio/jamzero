#include "audionode/dsp/gain.hpp"

#include <algorithm>

#include "audionode/dsp/db.hpp"

namespace audionode::dsp {

Gain::Gain(float gainDb, double rampSeconds)
    : targetDb_(gainDb), rampSeconds_(rampSeconds), lastAppliedDb_(gainDb) {
    smoothed_.prepare(48000.0, rampSeconds_);
    smoothed_.setCurrentAndTarget(dbToLinear(gainDb));
}

void Gain::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    smoothed_.prepare(sampleRate, rampSeconds_);
    ramp_.assign(maxBlockSize, 1.0f);
    reset();
}

void Gain::reset() noexcept {
    lastAppliedDb_ = targetDb_.load(std::memory_order_relaxed);
    smoothed_.setCurrentAndTarget(dbToLinear(lastAppliedDb_));
}

void Gain::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    const uint32_t frames = std::min<uint32_t>(input.frames, static_cast<uint32_t>(ramp_.size()));
    const float db = targetDb_.load(std::memory_order_relaxed);
    if (db != lastAppliedDb_) {
        lastAppliedDb_ = db;
        smoothed_.setTarget(dbToLinear(db));
    }

    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (smoothed_.isSmoothing()) {
        for (uint32_t i = 0; i < frames; ++i) ramp_[i] = smoothed_.next();
        for (uint32_t c = 0; c < channels; ++c) {
            const float* in = input.channels[c];
            float* out = output.channels[c];
            for (uint32_t i = 0; i < frames; ++i) out[i] = in[i] * ramp_[i];
        }
    } else {
        const float g = smoothed_.current();
        for (uint32_t c = 0; c < channels; ++c) {
            const float* in = input.channels[c];
            float* out = output.channels[c];
            for (uint32_t i = 0; i < frames; ++i) out[i] = in[i] * g;
        }
    }
    output.frames = frames;
    output.samplePosition = input.samplePosition;
}

}  // namespace audionode::dsp
