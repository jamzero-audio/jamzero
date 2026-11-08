#include "audionode/node/fading_output.hpp"

#include <algorithm>

#include "audionode/audio_block.hpp"

namespace audionode::node {

FadingOutput::FadingOutput(IAudioOutput& target, uint32_t maxFrames)
    : target_(target), maxFrames_(maxFrames), storage_(static_cast<size_t>(kMaxChannels) * maxFrames, 0.0f), ptrs_(kMaxChannels) {
    for (uint32_t c = 0; c < kMaxChannels; ++c) ptrs_[c] = storage_.data() + static_cast<size_t>(c) * maxFrames;
}

void FadingOutput::fadeTo(float gain, uint32_t frames) noexcept {
    targetGain_ = gain;
    if (frames == 0) {
        gain_ = gain;
        remaining_ = 0;
        step_ = 0.0f;
        return;
    }
    remaining_ = frames;
    step_ = (gain - gain_) / static_cast<float>(frames);
}

void FadingOutput::write(const ConstAudioBlock& in) noexcept {
    if (remaining_ == 0 && gain_ == 1.0f) {
        target_.write(in);
        return;
    }
    const uint32_t frames = std::min(in.frames, maxFrames_);
    const uint32_t channels = std::min(in.channelCount, kMaxChannels);
    float g = gain_;
    uint32_t left = remaining_;
    for (uint32_t i = 0; i < frames; ++i) {
        if (left > 0) {
            g += step_;
            if (--left == 0) g = targetGain_;
        }
        for (uint32_t c = 0; c < channels; ++c) const_cast<float*>(ptrs_[c])[i] = in.channels[c][i] * g;
    }
    gain_ = g;
    remaining_ = left;
    target_.write(ConstAudioBlock(ptrs_.data(), channels, frames, in.samplePosition));
}

}  // namespace audionode::node
