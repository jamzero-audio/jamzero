#include "audionode/dsp/channel_mixer.hpp"

#include <algorithm>

namespace audionode::dsp {

ChannelMixer::ChannelMixer(uint32_t inputChannels, uint32_t outputChannels)
    : inChannels_(std::min(inputChannels, kMaxChannels)), outChannels_(std::min(outputChannels, kMaxChannels)) {}

void ChannelMixer::setGain(uint32_t out, uint32_t in, float gain) noexcept {
    if (out < outChannels_ && in < inChannels_) matrix_[out][in] = gain;
}

void ChannelMixer::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    const uint32_t nIn = std::min(inChannels_, input.channelCount);
    const uint32_t nOut = std::min(outChannels_, output.channelCount);
    for (uint32_t i = 0; i < input.frames; ++i) {
        // Frame is gathered first so in-place operation is safe
        float in[kMaxChannels];
        for (uint32_t c = 0; c < nIn; ++c) in[c] = input.channels[c][i];
        for (uint32_t o = 0; o < nOut; ++o) {
            float sum = 0.0f;
            for (uint32_t c = 0; c < nIn; ++c) sum += matrix_[o][c] * in[c];
            output.channels[o][i] = sum;
        }
    }
    output.frames = input.frames;
    output.samplePosition = input.samplePosition;
}

ChannelMixer ChannelMixer::monoToStereo() {
    ChannelMixer m(1, 2);
    m.setGain(0, 0, 1.0f);
    m.setGain(1, 0, 1.0f);
    return m;
}

ChannelMixer ChannelMixer::stereoToMono() {
    ChannelMixer m(2, 1);
    m.setGain(0, 0, 0.5f);
    m.setGain(0, 1, 0.5f);
    return m;
}

ChannelMixer ChannelMixer::swapStereo() {
    ChannelMixer m(2, 2);
    m.setGain(0, 1, 1.0f);
    m.setGain(1, 0, 1.0f);
    return m;
}

}  // namespace audionode::dsp
