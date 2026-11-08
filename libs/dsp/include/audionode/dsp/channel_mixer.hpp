#pragma once

#include <array>
#include <cstdint>

#include "audionode/audio_processor.hpp"

namespace audionode::dsp {

// Static channel mixing matrix (outputs x inputs); configure before audio starts
class ChannelMixer final : public AudioProcessor {
public:
    ChannelMixer(uint32_t inputChannels, uint32_t outputChannels);

    void prepare(uint32_t, uint32_t) override {}
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override {}

    // Sets the gain routing input channel `in` to output channel `out`
    void setGain(uint32_t out, uint32_t in, float gain) noexcept;

    // Matrix presets
    static ChannelMixer monoToStereo();
    static ChannelMixer stereoToMono();
    static ChannelMixer swapStereo();

private:
    uint32_t inChannels_;
    uint32_t outChannels_;
    std::array<std::array<float, kMaxChannels>, kMaxChannels> matrix_{};
};

}  // namespace audionode::dsp
