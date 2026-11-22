#pragma once

#include <algorithm>
#include <cstdint>

#include "audionode/desktop/live_audio.hpp"

namespace audionode::desktop {

// Joins a duplex device callback (captured frames in, played frames out, same count) to the node's block-based audio.
// The callback runs on the audio thread, so the node processes inside it: with a device buffer equal to the node block the
// bridge adds no buffering at all; with other sizes it adds at most one block on the output.
class DuplexBridge {
public:
    // `fixedSlack`: the output always starts with block - 1 frames of silence, whatever the size of the callbacks, so the delay
    // is known in advance (a plugin reports it to its host)
    DuplexBridge(uint32_t inputChannels, uint32_t blockFrames, uint32_t marginFrames = 0, bool fixedSlack = false)
        : blockFrames_(std::max(blockFrames, 1u)), input_(inputChannels, blockFrames_, marginFrames), output_(2, 8192), fixedSlack_(fixedSlack) {}

    // What the node reads its capture from and writes its master to
    IAudioInput& input() { return input_; }
    IAudioOutput& output() { return output_; }

    // Device callback. `in` is null for a playback-only device. `runBlock()` processes one node block (read input, write output).
    // Always fills `frames` interleaved stereo frames in `out`.
    template <class RunBlock>
    void process(const float* in, uint32_t deviceChannels, uint32_t firstChannel, float* out, uint32_t frames, RunBlock&& runBlock) noexcept {
        // A device buffer that is not a multiple of the block needs a little output slack, once, so no block ever comes up short
        if (!started_) {
            started_ = true;
            if (fixedSlack_ || frames % blockFrames_ != 0) writeSilence(blockFrames_ - 1);
        }
        // Capture goes in block-sized chunks so the input ring never holds more than one block over its margin
        for (uint32_t done = 0; done < frames;) {
            const uint32_t chunk = std::min(blockFrames_, frames - done);
            if (in) {
                input_.push(in + static_cast<size_t>(done) * deviceChannels, chunk, deviceChannels, firstChannel);
            } else {
                input_.push(kZeros, chunk, 1, 0);
            }
            done += chunk;
            while (input_.bufferedFrames() >= input_.prefillFrames()) runBlock();
        }
        output_.drain(out, frames);
    }

    // Back to the state of a new bridge (call while no device runs it: before another device starts)
    void reset() noexcept {
        input_.reset();
        output_.clear();
        started_ = false;
    }

    uint32_t blockFrames() const { return blockFrames_; }
    uint32_t inputPrefillFrames() const { return input_.prefillFrames(); }
    desktop::LiveInputStats inputStats() const { return input_.stats(); }
    uint64_t starvedFrames() const { return output_.starvedFrames(); }
    float takeInputPeak() { return input_.takePeak(); }

private:
    // Silence ahead of the first block (output only)
    void writeSilence(uint32_t frames) noexcept {
        static const float zeros[64] = {};
        const float* channels[2] = {zeros, zeros};
        for (uint32_t done = 0; done < frames;) {
            const uint32_t n = std::min<uint32_t>(frames - done, 64);
            output_.write(ConstAudioBlock(channels, 2, n));
            done += n;
        }
    }

    static constexpr float kZeros[1024] = {};

    uint32_t blockFrames_;
    desktop::LiveInput input_;
    desktop::LiveOutput output_;
    bool fixedSlack_ = false;
    bool started_ = false;
};

}  // namespace audionode::desktop
