#pragma once

#include <cstdint>
#include <vector>

#include "audionode/audio_io.hpp"
#include "audionode/device/i2s_port.hpp"

namespace audionode::device {

// Counters of the sample conversion (the DMA counters live in the port)
struct ConversionStats {
    uint64_t clippedSamples = 0;  // output samples beyond full scale that were clamped
    uint64_t readFailures = 0;    // capture blocks that could not be read (delivered as silence)
    uint64_t writeFailures = 0;   // playback blocks the port refused
};

// Adapts a stereo I2S port to the platform audio boundary: planar float <-> interleaved 24-bit left-justified in 32-bit slots.
// input() and output() are called from the audio thread; neither allocates.
class I2sAudioDevice {
public:
    I2sAudioDevice(II2sPort& port, uint32_t maxBlockFrames);

    IAudioInput& input() { return input_; }
    IAudioOutput& output() { return output_; }
    II2sPort& port() { return port_; }
    const ConversionStats& conversionStats() const { return stats_; }

private:
    class Input final : public IAudioInput {
    public:
        explicit Input(I2sAudioDevice& d) : d_(d) {}
        uint32_t channelCount() const noexcept override { return kI2sChannels; }
        void read(AudioBlock& out) noexcept override;

    private:
        I2sAudioDevice& d_;
    };

    class Output final : public IAudioOutput {
    public:
        explicit Output(I2sAudioDevice& d) : d_(d) {}
        uint32_t channelCount() const noexcept override { return kI2sChannels; }
        void write(const ConstAudioBlock& in) noexcept override;

    private:
        I2sAudioDevice& d_;
    };

    II2sPort& port_;
    std::vector<int32_t> rx_;
    std::vector<int32_t> tx_;
    ConversionStats stats_;
    Input input_{*this};
    Output output_{*this};
};

}  // namespace audionode::device
