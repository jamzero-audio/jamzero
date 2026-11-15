#include <doctest.h>

#include <vector>

#include "audionode/desktop/duplex_bridge.hpp"

using namespace audionode;
using namespace audionode::desktop;

namespace {

constexpr uint32_t kBlock = 64;

// Captured sample at absolute frame k (k >= 1), small enough for the output's clamp to [-1, 1]
float sample(uint64_t k) { return static_cast<float>(k) * 1e-4f; }

// Runs `callbacks` device callbacks of `frames` frames; the "node" copies its input block to both output channels.
// The captured sample at absolute frame i is sample(i + 1); returns the left output channel as played.
std::vector<float> runPassthrough(DuplexBridge& bridge, uint32_t frames, uint32_t callbacks, uint32_t deviceChannels = 1) {
    std::vector<float> played;
    std::vector<float> in(static_cast<size_t>(frames) * deviceChannels), out(static_cast<size_t>(frames) * 2);
    uint64_t absolute = 0;
    for (uint32_t c = 0; c < callbacks; ++c) {
        for (uint32_t i = 0; i < frames; ++i) {
            for (uint32_t ch = 0; ch < deviceChannels; ++ch) in[static_cast<size_t>(i) * deviceChannels + ch] = sample(absolute + i + 1) * (ch == 0 ? 1.0f : -1.0f);
        }
        absolute += frames;
        bridge.process(in.data(), deviceChannels, 0, out.data(), frames, [&] {
            std::vector<float> samples(kBlock);
            float* channels[1] = {samples.data()};
            AudioBlock block;
            block.channels = channels;
            block.channelCount = 1;
            block.frames = kBlock;
            bridge.input().read(block);
            const float* const copies[2] = {samples.data(), samples.data()};
            bridge.output().write(ConstAudioBlock(copies, 2, kBlock));
        });
        for (uint32_t i = 0; i < frames; ++i) played.push_back(out[static_cast<size_t>(i) * 2]);
    }
    return played;
}

}  // namespace

TEST_CASE("a device buffer equal to the block adds no delay at all") {
    DuplexBridge bridge(1, kBlock);
    const std::vector<float> played = runPassthrough(bridge, kBlock, 50);
    for (size_t i = 0; i < played.size(); ++i) CHECK(played[i] == sample(i + 1));
    CHECK(bridge.starvedFrames() == 0);
    CHECK(bridge.inputStats().underruns == 0);
}

TEST_CASE("a device buffer that is a multiple of the block adds no delay either") {
    DuplexBridge bridge(1, kBlock);
    const std::vector<float> played = runPassthrough(bridge, 4 * kBlock, 20);
    for (size_t i = 0; i < played.size(); ++i) CHECK(played[i] == sample(i + 1));
    CHECK(bridge.starvedFrames() == 0);
    CHECK(bridge.inputStats().droppedFrames == 0);
}

TEST_CASE("a device buffer that is not a multiple of the block costs less than one block and never starves") {
    DuplexBridge bridge(1, kBlock);
    const std::vector<float> played = runPassthrough(bridge, 100, 60);
    CHECK(bridge.starvedFrames() == 0);
    CHECK(bridge.inputStats().underruns == 0);
    // Slack of block - 1 frames in front of the first block, then the signal in order
    for (size_t i = 0; i < kBlock - 1; ++i) CHECK(played[i] == 0.0f);
    for (size_t i = kBlock - 1; i < played.size(); ++i) CHECK(played[i] == sample(i - (kBlock - 1) + 1));
}

TEST_CASE("the bridge takes the requested channel of a multichannel device") {
    DuplexBridge bridge(1, kBlock);
    std::vector<float> in(2 * kBlock), out(2 * kBlock);
    for (uint32_t i = 0; i < kBlock; ++i) {
        in[2 * i] = 0.25f;
        in[2 * i + 1] = -0.5f;
    }
    float seen = 0.0f;
    bridge.process(in.data(), 2, 1, out.data(), kBlock, [&] {
        std::vector<float> samples(kBlock);
        float* channels[1] = {samples.data()};
        AudioBlock block;
        block.channels = channels;
        block.channelCount = 1;
        block.frames = kBlock;
        bridge.input().read(block);
        seen = samples[10];
    });
    CHECK(seen == -0.5f);
}

TEST_CASE("without a capture device the node reads silence and still gets its blocks") {
    DuplexBridge bridge(1, kBlock);
    std::vector<float> out(2 * kBlock, 1.0f);
    int blocks = 0;
    float peak = 0.0f;
    for (int c = 0; c < 10; ++c) {
        bridge.process(nullptr, 0, 0, out.data(), kBlock, [&] {
            std::vector<float> samples(kBlock, 9.0f);
            float* channels[1] = {samples.data()};
            AudioBlock block;
            block.channels = channels;
            block.channelCount = 1;
            block.frames = kBlock;
            bridge.input().read(block);
            for (float v : samples) peak = std::max(peak, std::abs(v));
            ++blocks;
        });
    }
    CHECK(blocks == 10);
    CHECK(peak == 0.0f);
}
