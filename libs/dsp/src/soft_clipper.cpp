#include "audionode/dsp/soft_clipper.hpp"

#include <algorithm>

#include "audionode/dsp/db.hpp"

namespace audionode::dsp {

SoftClipper::SoftClipper(float driveDb) : driveDb_(driveDb) {}

void SoftClipper::prepare(uint32_t, uint32_t) {}

void SoftClipper::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    const float drive = dbToLinear(driveDb_.load(std::memory_order_relaxed));
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    for (uint32_t c = 0; c < channels; ++c) {
        const float* in = input.channels[c];
        float* out = output.channels[c];
        for (uint32_t i = 0; i < input.frames; ++i) out[i] = fastTanh(in[i] * drive);
    }
    output.frames = input.frames;
    output.samplePosition = input.samplePosition;
}

}  // namespace audionode::dsp
