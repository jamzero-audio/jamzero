#pragma once

#include <array>
#include <vector>

#include "audionode/dsp/biquad.hpp"
#include "audionode/dsp/stage_effect.hpp"

namespace audionode::dsp {

// Spring reverb after Valimaki, Parker and Abel (parametric spring reverberation, JAES 2010) in the efficient form of
// J. Parker, "Efficient dispersion generation structures for spring reverb emulation" (EURASIP JASP 2011, 646134):
// - Clf, the loud chirps below the transition frequency fC: a feedback loop run at fs/4 whose band above fC/2 goes through a chain
//   of stretched allpasses A(z^k) with the coefficient negated ("chirp straightening", Linkwitz-Riley 8 crossover, the band below
//   delayed to match at the crossover), decimated through a Butterworth low-pass and brought back through another (Hlow).
// - Chf, the quiet wide-band chirps: a full-rate loop whose band below fs/4 goes through A(z^2) stages (Linkwitz-Riley 4 crossover).
// Two Clf springs of different lengths make the two sides (a two-spring tank; Width 0 sums them), Chf is shared.
// The paper gives the structure; the constants (fC, chain lengths, coefficients, loop lengths, levels) are ours and ASSUMED.
class SpringReverbEffect final : public StageEffect {
public:
    // Mix in percent, decay in seconds, dwell 0..10, size, dispersion and width in percent, low cut in Hz
    enum Param { kMix, kDecay, kDwell, kSize, kDispersion, kWidth, kLowCut, kParamCount };

    static constexpr int kLowStages = 50;      // Clf chain after straightening (M_low / 2 with the paper's M_low = 100)
    static constexpr int kLowStretch = 3;      // k / 2 at fs / 4: fC = (fs / 4) / 3, 4 kHz at 48 kHz
    static constexpr int kHighStages = 24;     // Chf chain at stretch 2 (the paper has 100; it is 30 dB below Clf)
    static constexpr int kSprings = 2;
    static constexpr int kCrossoverSections = 4;  // biquads per band of the Clf Linkwitz-Riley 8 crossover
    static constexpr int kLowPassSections = 4;    // Butterworth order 8 for decimation and reconstruction

    StageType type() const noexcept override { return StageType::Spring; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;
    bool stereoOutput() const noexcept override { return true; }

    // Transition frequency of the springs at a sample rate (Hz)
    static float transitionHz(uint32_t sampleRate) noexcept;

private:
    // A ring of samples read an integer or a fractional distance behind the newest one
    struct Ring {
        std::vector<float> data;
        int write = 0;
        void push(float x) noexcept;
        float at(int delay) const noexcept;        // delay 0 = the newest sample
        float lagrange(float delay) const noexcept; // cubic Lagrange interpolation, delay >= 1
    };
    // Integer delay then a first-order allpass: a fractional delay exact at one frequency (Parker 2011, eq. 6)
    struct AlignDelay {
        Ring ring;
        int samples = 0;
        float coeff = 0.0f, state = 0.0f;
        float process(float x) noexcept;
    };
    struct Biquads {
        std::array<BiquadCoeffs, kCrossoverSections> k{};
        std::array<BiquadState, kCrossoverSections> s{};
        int count = 0;
        float process(float x) noexcept;
        void clear() noexcept { s = {}; }
    };
    // One Clf spring at the decimated rate
    struct Spring {
        Biquads low, high;                                       // crossover bands
        std::array<std::array<float, kLowStretch>, kLowStages> chain{};
        AlignDelay align;
        Ring loop;
        Biquads reconstruct;                                     // Hlow at the full rate
        float loopSamples = 0.0f, gain = 0.0f, out = 0.0f, coeff = 0.0f;
        float noise = 0.0f, wobble = 0.0f;
        uint32_t seed = 1;
    };

    void updateLoops(float decay, float size, float dispersion) noexcept;
    float springStep(Spring& s, float x) noexcept;
    float highStep(float x) noexcept;

    uint32_t sampleRate_ = 48000;
    int factor_ = 4;               // decimation
    float decimatedRate_ = 12000.0f;
    int phase_ = 0, chainPos_ = 0, highPos_ = 0;
    Biquads antiAlias_;
    std::array<Spring, kSprings> springs_;
    // Chf
    Biquads highLow_, highHigh_;
    std::array<std::array<float, 2>, kHighStages> highChain_{};
    AlignDelay highAlign_;
    Ring highLoop_;
    float highLoopSamples_ = 0.0f, highGain_ = 0.0f;
    // Smoothed controls and output state
    float mix_ = 0.0f, width_ = 1.0f, drive_ = 1.0f, decay_ = 2.5f, size_ = 0.5f, dispersion_ = 0.5f;
    float lowCutMid_ = 0.0f, lowCutSide_ = 0.0f, wetGain_ = 1.0f;
    bool first_ = true;
};

}  // namespace audionode::dsp
