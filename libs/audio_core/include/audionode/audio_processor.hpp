#pragma once

#include <cstdint>

#include "audionode/audio_block.hpp"

namespace audionode {

// Real-time audio processor; process() must never allocate, lock or block
class AudioProcessor {
public:
    virtual ~AudioProcessor() = default;

    // Allocates and prepares all resources (not real-time safe)
    virtual void prepare(uint32_t sampleRate, uint32_t maxBlockSize) = 0;

    // Processes one block; in-place operation (input.channels == output.channels) is always allowed
    virtual void process(const ConstAudioBlock& input, AudioBlock& output) noexcept = 0;

    // Clears internal state (filters, envelopes, recurrent state)
    virtual void reset() noexcept = 0;

    // Algorithmic latency introduced by this processor
    virtual uint32_t latencySamples() const noexcept { return 0; }
};

}  // namespace audionode
