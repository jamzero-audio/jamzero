#include "audionode/dsp/bypass.hpp"

#include <algorithm>
#include <cstring>

namespace audionode::dsp {

Bypass::Bypass(AudioProcessor& inner, bool bypassed, double fadeSeconds)
    : inner_(inner), bypassed_(bypassed), fadeSeconds_(fadeSeconds), innerActive_(!bypassed) {
    mix_.prepare(48000.0, fadeSeconds_);
    mix_.setCurrentAndTarget(bypassed ? 0.0f : 1.0f);
}

void Bypass::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    inner_.prepare(sampleRate, maxBlockSize);
    mix_.prepare(sampleRate, fadeSeconds_);
    maxBlock_ = maxBlockSize;
    scratch_.assign(static_cast<size_t>(kMaxChannels) * maxBlockSize, 0.0f);
    ramp_.assign(maxBlockSize, 0.0f);
    reset();
}

void Bypass::reset() noexcept {
    inner_.reset();
    const bool bypassed = bypassed_.load(std::memory_order_relaxed);
    mix_.setCurrentAndTarget(bypassed ? 0.0f : 1.0f);
    innerActive_ = !bypassed;
}

void Bypass::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    const uint32_t frames = std::min(input.frames, maxBlock_);
    const uint32_t channels = std::min({input.channelCount, output.channelCount, kMaxChannels});
    mix_.setTarget(bypassed_.load(std::memory_order_relaxed) ? 0.0f : 1.0f);
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    // Fully bypassed: pass the dry signal through without running the inner processor
    if (!mix_.isSmoothing() && mix_.current() == 0.0f) {
        innerActive_ = false;
        for (uint32_t c = 0; c < channels; ++c) {
            if (output.channels[c] != input.channels[c]) {
                std::memcpy(output.channels[c], input.channels[c], frames * sizeof(float));
            }
        }
        return;
    }

    // Stale recurrent state must not leak when the processor is re-engaged
    if (!innerActive_) {
        inner_.reset();
        innerActive_ = true;
    }

    // Fully active: no crossfade needed
    if (!mix_.isSmoothing() && mix_.current() == 1.0f) {
        inner_.process(input, output);
        return;
    }

    // Crossfade: wet goes through scratch buffers so that the dry input stays intact
    float* wetPtrs[kMaxChannels];
    for (uint32_t c = 0; c < channels; ++c) {
        wetPtrs[c] = scratch_.data() + static_cast<size_t>(c) * maxBlock_;
        std::memcpy(wetPtrs[c], input.channels[c], frames * sizeof(float));
    }
    AudioBlock wet{wetPtrs, channels, frames, input.samplePosition};
    inner_.process(ConstAudioBlock(wet), wet);

    for (uint32_t i = 0; i < frames; ++i) ramp_[i] = mix_.next();
    for (uint32_t c = 0; c < channels; ++c) {
        const float* dry = input.channels[c];
        const float* w = wetPtrs[c];
        float* out = output.channels[c];
        for (uint32_t i = 0; i < frames; ++i) out[i] = dry[i] + (w[i] - dry[i]) * ramp_[i];
    }
}

}  // namespace audionode::dsp
