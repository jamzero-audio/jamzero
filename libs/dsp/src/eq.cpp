#include "audionode/dsp/eq.hpp"

#include <cmath>

namespace audionode::dsp {

namespace {

constexpr FilterType kBandTypes[ParametricEq::kBands] = {FilterType::LowShelf, FilterType::Peaking,
                                                         FilterType::HighShelf};

// Flat (identity) coefficients when a band has no gain, so inactive bands are exactly transparent
BiquadCoeffs bandCoeffs(size_t band, const EqBand& p, double sampleRate) {
    if (std::fabs(p.gainDb) < 1e-3f) return BiquadCoeffs{};
    return designBiquad(kBandTypes[band], sampleRate, p.freqHz, p.q, p.gainDb);
}

}  // namespace

ParametricEq::ParametricEq() {
    bands_[0] = {120.0f, 0.0f, 0.707f};
    bands_[1] = {1000.0f, 0.0f, 1.0f};
    bands_[2] = {6000.0f, 0.0f, 0.707f};
}

void ParametricEq::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    sampleRate_ = sampleRate;
    for (size_t i = 0; i < kBands; ++i) {
        filters_[i].prepare(sampleRate, maxBlockSize);
        filters_[i].setCoeffs(bandCoeffs(i, bands_[i], sampleRate_));
    }
}

void ParametricEq::reset() noexcept {
    for (auto& f : filters_) f.reset();
}

void ParametricEq::setBand(size_t band, const EqBand& params) {
    if (band >= kBands) return;
    bands_[band] = params;
    filters_[band].setCoeffs(bandCoeffs(band, params, sampleRate_));
}

void ParametricEq::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    filters_[0].process(input, output);
    for (size_t i = 1; i < kBands; ++i) filters_[i].process(ConstAudioBlock(output), output);
}

}  // namespace audionode::dsp
