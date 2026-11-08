#pragma once

#include <cstdint>

namespace audionode {

// Upper bound on channels handled by any processor
constexpr uint32_t kMaxChannels = 8;

// Mutable planar audio block (non-owning)
struct AudioBlock {
    float* const* channels = nullptr;
    uint32_t channelCount = 0;
    uint32_t frames = 0;
    uint64_t samplePosition = 0;
};

// Read-only planar audio block (non-owning)
struct ConstAudioBlock {
    const float* const* channels = nullptr;
    uint32_t channelCount = 0;
    uint32_t frames = 0;
    uint64_t samplePosition = 0;

    ConstAudioBlock() = default;
    ConstAudioBlock(const float* const* ch, uint32_t count, uint32_t numFrames, uint64_t position = 0)
        : channels(ch), channelCount(count), frames(numFrames), samplePosition(position) {}
    // Implicit view of a mutable block
    ConstAudioBlock(const AudioBlock& b)  // NOLINT(google-explicit-constructor)
        : channels(b.channels), channelCount(b.channelCount), frames(b.frames), samplePosition(b.samplePosition) {}
};

}  // namespace audionode
