#include "audionode/dsp/biquad.hpp"

#include <algorithm>
#include <cmath>

namespace audionode::dsp {

BiquadCoeffs designBiquad(FilterType type, double sampleRate, double freqHz, double q, double gainDb) noexcept {
    constexpr double kPi = 3.14159265358979323846;
    freqHz = std::min(std::max(freqHz, 1.0), sampleRate * 0.49);
    q = std::max(q, 0.05);

    const double w0 = 2.0 * kPi * freqHz / sampleRate;
    const double cosw = std::cos(w0);
    const double sinw = std::sin(w0);
    const double alpha = sinw / (2.0 * q);
    const double A = std::pow(10.0, gainDb / 40.0);

    double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
    switch (type) {
        case FilterType::LowPass:
            b0 = (1 - cosw) / 2; b1 = 1 - cosw; b2 = (1 - cosw) / 2;
            a0 = 1 + alpha; a1 = -2 * cosw; a2 = 1 - alpha;
            break;
        case FilterType::HighPass:
            b0 = (1 + cosw) / 2; b1 = -(1 + cosw); b2 = (1 + cosw) / 2;
            a0 = 1 + alpha; a1 = -2 * cosw; a2 = 1 - alpha;
            break;
        case FilterType::BandPass:
            b0 = alpha; b1 = 0; b2 = -alpha;
            a0 = 1 + alpha; a1 = -2 * cosw; a2 = 1 - alpha;
            break;
        case FilterType::Notch:
            b0 = 1; b1 = -2 * cosw; b2 = 1;
            a0 = 1 + alpha; a1 = -2 * cosw; a2 = 1 - alpha;
            break;
        case FilterType::Peaking:
            b0 = 1 + alpha * A; b1 = -2 * cosw; b2 = 1 - alpha * A;
            a0 = 1 + alpha / A; a1 = -2 * cosw; a2 = 1 - alpha / A;
            break;
        case FilterType::LowShelf: {
            const double s = 2.0 * std::sqrt(A) * alpha;
            b0 = A * ((A + 1) - (A - 1) * cosw + s);
            b1 = 2 * A * ((A - 1) - (A + 1) * cosw);
            b2 = A * ((A + 1) - (A - 1) * cosw - s);
            a0 = (A + 1) + (A - 1) * cosw + s;
            a1 = -2 * ((A - 1) + (A + 1) * cosw);
            a2 = (A + 1) + (A - 1) * cosw - s;
            break;
        }
        case FilterType::HighShelf: {
            const double s = 2.0 * std::sqrt(A) * alpha;
            b0 = A * ((A + 1) + (A - 1) * cosw + s);
            b1 = -2 * A * ((A - 1) + (A + 1) * cosw);
            b2 = A * ((A + 1) + (A - 1) * cosw - s);
            a0 = (A + 1) - (A - 1) * cosw + s;
            a1 = 2 * ((A - 1) - (A + 1) * cosw);
            a2 = (A + 1) - (A - 1) * cosw - s;
            break;
        }
    }

    BiquadCoeffs k;
    k.b0 = static_cast<float>(b0 / a0);
    k.b1 = static_cast<float>(b1 / a0);
    k.b2 = static_cast<float>(b2 / a0);
    k.a1 = static_cast<float>(a1 / a0);
    k.a2 = static_cast<float>(a2 / a0);
    return k;
}

void BiquadFilter::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = sampleRate;
    reset();
}

void BiquadFilter::reset() noexcept { state_.fill(BiquadState{}); }

void BiquadFilter::setParams(FilterType type, double freqHz, double q, double gainDb) {
    setCoeffs(designBiquad(type, sampleRate_, freqHz, q, gainDb));
}

void BiquadFilter::setCoeffs(const BiquadCoeffs& coeffs) { pending_.tryPush(coeffs); }

void BiquadFilter::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    BiquadCoeffs latest;
    while (pending_.tryPop(latest)) coeffs_ = latest;

    const uint32_t channels = std::min({input.channelCount, output.channelCount, kMaxChannels});
    for (uint32_t c = 0; c < channels; ++c) {
        const float* in = input.channels[c];
        float* out = output.channels[c];
        BiquadState s = state_[c];
        for (uint32_t i = 0; i < input.frames; ++i) out[i] = processBiquad(coeffs_, s, in[i]);
        state_[c] = s;
    }
    output.frames = input.frames;
    output.samplePosition = input.samplePosition;
}

}  // namespace audionode::dsp
