#pragma once

#include <cstdint>

#include "audionode/audio_block.hpp"

namespace audionode {

// Platform boundary: captures audio from an ADC/I2S DMA, a WAV file or a generator
class IAudioInput {
public:
    virtual ~IAudioInput() = default;
    virtual uint32_t channelCount() const noexcept = 0;
    // Fills out.frames frames per channel; must be real-time safe
    virtual void read(AudioBlock& out) noexcept = 0;
};

// Platform boundary: plays audio on a DAC/I2S DMA or records it to memory/WAV
class IAudioOutput {
public:
    virtual ~IAudioOutput() = default;
    virtual uint32_t channelCount() const noexcept = 0;
    // Consumes one block; must be real-time safe
    virtual void write(const ConstAudioBlock& in) noexcept = 0;
};

}  // namespace audionode
