#include <doctest.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <vector>

#include "audionode/desktop/audio_session.hpp"
#include "audionode/desktop/duplex_bridge.hpp"
#include "audionode/desktop/rate_adapter.hpp"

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

namespace {

// A device at `deviceRate` with `frames`-frame callbacks in front of a 48 kHz node that copies its input to both outputs;
// returns the left channel as played. The capture is a 1 kHz sine of amplitude 0.5.
std::vector<float> runConverted(RateAdapter& adapter, DuplexBridge& bridge, uint32_t deviceRate, uint32_t frames, uint32_t callbacks) {
    std::vector<float> played;
    std::vector<float> in(frames), out(static_cast<size_t>(frames) * 2);
    uint64_t absolute = 0;
    for (uint32_t c = 0; c < callbacks; ++c) {
        for (uint32_t i = 0; i < frames; ++i) in[i] = 0.5f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 1000.0 * static_cast<double>(absolute + i) / deviceRate));
        absolute += frames;
        adapter.process(in.data(), 1, 0, out.data(), frames, [&](const float* nodeIn, uint32_t channels, float* nodeOut, uint32_t nodeFrames) {
            bridge.process(nodeIn, channels, 0, nodeOut, nodeFrames, [&] {
                std::vector<float> samples(kBlock);
                float* ch[1] = {samples.data()};
                AudioBlock block;
                block.channels = ch;
                block.channelCount = 1;
                block.frames = kBlock;
                bridge.input().read(block);
                const float* const copies[2] = {samples.data(), samples.data()};
                bridge.output().write(ConstAudioBlock(copies, 2, kBlock));
            });
        });
        for (uint32_t i = 0; i < frames; ++i) played.push_back(out[static_cast<size_t>(i) * 2]);
    }
    return played;
}

}  // namespace

TEST_CASE("a device at another rate goes through the converter without gaps") {
    for (const uint32_t rate : {44100u, 88200u, 96000u, 192000u}) {
        for (const uint32_t frames : {32u, 64u, 100u, 512u, 4096u}) {
            RateAdapter adapter;
            REQUIRE(adapter.prepare(rate, 48000, 1));
            CHECK(adapter.active());
            DuplexBridge bridge(1, kBlock);
            const std::vector<float> played = runConverted(adapter, bridge, rate, frames, rate / frames);  // about one second
            CAPTURE(rate);
            CAPTURE(frames);
            CHECK(adapter.starvedFrames() == 0);
            CHECK(bridge.starvedFrames() == 0);
            CHECK(bridge.inputStats().underruns == 0);
            CHECK(bridge.inputStats().droppedFrames == 0);
            // After the start-up delay the played signal is the 1 kHz sine at full level and nothing else
            const size_t skip = played.size() / 4;
            double re = 0, im = 0;
            for (size_t i = skip; i < played.size(); ++i) {
                const double w = 2.0 * 3.14159265358979 * 1000.0 * static_cast<double>(i) / rate;
                re += played[i] * std::cos(w);
                im += played[i] * std::sin(w);
            }
            const double n = static_cast<double>(played.size() - skip);
            const double amp = 2.0 * std::sqrt(re * re + im * im) / n;
            const double phase = std::atan2(im, re);
            // What is left once the fitted sine is taken away
            double error = 0;
            for (size_t i = skip; i < played.size(); ++i) {
                const double w = 2.0 * 3.14159265358979 * 1000.0 * static_cast<double>(i) / rate;
                const double e = played[i] - amp * std::cos(w - phase);
                error += e * e;
            }
            const double residual = std::sqrt(error / n);
            CHECK(std::fabs(amp - 0.5) < 0.005);
            CHECK(20.0 * std::log10(residual / (amp / std::sqrt(2.0)) + 1e-12) < -60.0);
        }
    }
}

TEST_CASE("the converter is a bypass when the device runs at the node rate") {
    RateAdapter adapter;
    REQUIRE(adapter.prepare(48000, 48000, 1));
    CHECK_FALSE(adapter.active());
    CHECK_FALSE(adapter.prepare(48000, 47999, 1));
}

TEST_CASE("the audio device choice survives a round trip through its file and garbage is ignored") {
    const std::string path = (std::filesystem::temp_directory_path() / "audionode-test-audio-devices.settings").string();
    AudioDeviceChoice c{"Scarlett 2i2 USB", "Scarlett 2i2 USB", true, 1};
    REQUIRE(saveAudioDeviceChoice(path, c));
    AudioDeviceChoice read;
    REQUIRE(loadAudioDeviceChoice(path, read));
    CHECK(read == c);
    c.capture = false;
    c.output.clear();
    REQUIRE(saveAudioDeviceChoice(path, c));
    REQUIRE(loadAudioDeviceChoice(path, read));
    CHECK(read == c);
    {
        std::ofstream f(path, std::ios::trunc);
        f << "garbage\ninput_channel=900\n";
    }
    AudioDeviceChoice untouched{"x", "y", true, 0};
    CHECK_FALSE(loadAudioDeviceChoice(path, untouched));
    CHECK(untouched.output == "x");
    CHECK_FALSE(loadAudioDeviceChoice(path + ".missing", untouched));
    std::filesystem::remove(path);
}
