#pragma once

#include <array>

#include "audionode/audio_processor.hpp"
#include "audionode/spsc_queue.hpp"

namespace audionode::dsp {

enum class FilterType : uint8_t { LowPass, HighPass, BandPass, Notch, Peaking, LowShelf, HighShelf };

// Normalized biquad coefficients (a0 == 1); identity by default
struct BiquadCoeffs {
    float b0 = 1.0f;
    float b1 = 0.0f;
    float b2 = 0.0f;
    float a1 = 0.0f;
    float a2 = 0.0f;
};

// RBJ cookbook design; gainDb is only used by Peaking/LowShelf/HighShelf
BiquadCoeffs designBiquad(FilterType type, double sampleRate, double freqHz, double q, double gainDb) noexcept;

// Transposed direct form II state of one channel
struct BiquadState {
    float z1 = 0.0f;
    float z2 = 0.0f;
};

inline float processBiquad(const BiquadCoeffs& k, BiquadState& s, float x) noexcept {
    const float y = k.b0 * x + s.z1;
    s.z1 = k.b1 * x - k.a1 * y + s.z2;
    s.z2 = k.b2 * x - k.a2 * y;
    return y;
}

// Multichannel biquad filter; coefficient changes are queued from the control thread
class BiquadFilter final : public AudioProcessor {
public:
    BiquadFilter() = default;

    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override;

    // Single producer (control thread); designs coefficients and queues them
    void setParams(FilterType type, double freqHz, double q, double gainDb = 0.0);

    // Queues precomputed coefficients
    void setCoeffs(const BiquadCoeffs& coeffs);

private:
    SpscQueue<BiquadCoeffs> pending_{8};
    BiquadCoeffs coeffs_;
    std::array<BiquadState, kMaxChannels> state_{};
    double sampleRate_ = 48000.0;
};

}  // namespace audionode::dsp
