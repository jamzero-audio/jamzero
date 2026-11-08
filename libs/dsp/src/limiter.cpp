#include "audionode/dsp/limiter.hpp"

#include <algorithm>
#include <cmath>

#include "audionode/dsp/db.hpp"

namespace audionode::dsp {

Limiter::Limiter(float ceilingDb, float releaseMs) : ceilingDb_(ceilingDb), releaseMs_(releaseMs) {
    prepare(48000, 0);
}

void Limiter::prepare(uint32_t sampleRate, uint32_t) {
    releaseCoeff_ = static_cast<float>(std::exp(-1.0 / (sampleRate * static_cast<double>(releaseMs_) * 0.001)));
    gain_ = 1.0f;
}

void Limiter::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    const float ceiling = dbToLinear(ceilingDb_.load(std::memory_order_relaxed));
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    float minGain = 1.0f;

    for (uint32_t i = 0; i < input.frames; ++i) {
        float peak = 0.0f;
        for (uint32_t c = 0; c < channels; ++c) peak = std::max(peak, std::fabs(input.channels[c][i]));

        // Release towards unity, but never above what this sample requires
        const float required = peak > ceiling ? ceiling / peak : 1.0f;
        const float released = 1.0f + (gain_ - 1.0f) * releaseCoeff_;
        gain_ = std::min(required, released);
        minGain = std::min(minGain, gain_);

        for (uint32_t c = 0; c < channels; ++c) {
            const float y = input.channels[c][i] * gain_;
            output.channels[c][i] = std::min(std::max(y, -ceiling), ceiling);
        }
    }
    lastMinGain_.store(minGain, std::memory_order_relaxed);
    output.frames = input.frames;
    output.samplePosition = input.samplePosition;
}

}  // namespace audionode::dsp
