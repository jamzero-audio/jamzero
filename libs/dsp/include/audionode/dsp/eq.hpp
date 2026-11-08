#pragma once

#include <array>

#include "audionode/dsp/biquad.hpp"

namespace audionode::dsp {

struct EqBand {
    float freqHz = 1000.0f;
    float gainDb = 0.0f;
    float q = 0.707f;
};

// Basic 3-band EQ: low shelf, peaking mid and high shelf
class ParametricEq final : public AudioProcessor {
public:
    static constexpr size_t kBands = 3;

    ParametricEq();

    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override;

    // Single producer (control thread); band 0 = low shelf, 1 = peak, 2 = high shelf
    void setBand(size_t band, const EqBand& params);

private:
    std::array<BiquadFilter, kBands> filters_;
    std::array<EqBand, kBands> bands_;
    double sampleRate_ = 48000.0;
};

}  // namespace audionode::dsp
