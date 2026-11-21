#pragma once

#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "audionode/dsp/biquad.hpp"
#include "audionode/guitar/neural_model.hpp"
#include "fir_amp_design.hpp"

namespace audionode::guitar {

constexpr const char* kFirAmpFormat = "fir-amp-profile";

// Knobs of a profile as positions: 0 = fully left, 1 = fully right, 0.5 = noon
struct FirAmpKnobs {
    float gain = 0.5f;            // drive of the tube stage
    float definition = 0.5f;      // tilt before the tube stage (0 = none)
    float volume = 0.5f;          // output level, 24 dB over the travel
    float cleanGain = 1.0f;       // how much level a clean setting gets back after the tube stage
    float cleanSense = 0.5f;      // input sensitivity for clean sounds
    float distortedSense = 0.5f;  // input sensitivity for distorted sounds
    float noiseGate = 0.0f;       // 0 = off
    float tubeShape = 0.328125f;  // knee of the saturation curve (1 = hard clip)
    float tubeBias = 0.0f;        // asymmetry of the curve
    float powerSagging = 0.0f;    // how much louder a note must be to reach full drive
    float clarity = 0.0f;         // two bands through their own curves (0 = off)
    float directMix = 0.0f;       // undistorted signal added to the tube stage output
    float compressor = 0.0f;      // 0 = off
    float pick = 0.5f;            // attack emphasis (below noon: softer, above: stronger)
    float bass = 0.5f;
    float middle = 0.5f;
    float treble = 0.5f;
    float presence = 0.5f;
    float cabHighShift = 0.5f;
    float cabLowShift = 0.5f;
    float cabCharacter = 0.5f;
};

// An amp + cab profile: gain tables (1.0 = unity, 256 bins 86.13 Hz apart) and knobs
struct FirAmpProfile {
    std::string name;
    firamp::Table ampInput{};   // filter in front of the tube stage
    firamp::Table ampOutput{};  // filter after the tube stage
    firamp::Table cab{};        // cabinet, multiplied into the filter after the tube stage
    bool hasCab = false;
    float cabShelfDb = 0.0f;    // low shelf that goes with the cab: gain at DC, corner 40 Hz
    float levelDb = 0.0f;       // output level
    bool eqBeforeAmp = false;   // the EQ sits before the tube stage instead of after it
    FirAmpKnobs knobs;
};

// Validates a "fir-amp-profile" JSON document (every key and range is checked) and fills `profile`
bool parseFirAmpProfile(std::string_view text, FirAmpProfile& profile, std::string* error);

// True for the sample rates the engine is built for (44100 and 48000)
bool isFirAmpSampleRate(uint32_t sampleRate);

// FIR amp: input filter -> tube stage (oversampled saturation curve with a gain computer) -> output filter (amp x cab).
// Every filter is designed in the constructor (control thread); process() never allocates. The output is 3 samples late:
// the envelopes of the tube stage, compressor and pick stage look at the last sample of each group of four.
class FirAmp {
public:
    FirAmp(const FirAmpProfile& profile, uint32_t sampleRate);

    void reset() noexcept;
    void process(const float* in, float* out, uint32_t n) noexcept;

    static constexpr uint32_t kLatencySamples = 3;
    size_t preTaps() const noexcept { return pre_.size(); }
    size_t postTaps() const noexcept { return post_.size(); }
    int oversampling() const noexcept { return over_; }
    CostEstimate estimateCost() const;

private:
    // y = b0 x + b1 x[-1] + a1 y[-1]
    struct OnePole {
        float b0 = 1.0f, b1 = 0.0f, a1 = 0.0f;
        float x1 = 0.0f, y1 = 0.0f;
        float run(float x) noexcept {
            const float y = b0 * x + b1 * x1 + a1 * y1;
            x1 = x;
            y1 = y;
            return y;
        }
        void clear() noexcept { x1 = y1 = 0.0f; }
    };

    struct Biquad {
        dsp::BiquadCoeffs k;
        dsp::BiquadState s;
        float run(float x) noexcept { return dsp::processBiquad(k, s, x); }
        void clear() noexcept { s = dsp::BiquadState{}; }
    };

    // Direct-form FIR over a doubled history, so every output is one contiguous dot product
    class Fir {
    public:
        void set(const std::vector<float>& taps);
        float run(float x) noexcept;
        void clear() noexcept;
        size_t size() const noexcept { return count_; }

    private:
        std::vector<float> reversed_;  // taps, last first
        std::vector<float> history_;   // 2 x count_ samples
        size_t count_ = 0;
        size_t pos_ = 0;
    };

    static constexpr int kGroup = 4;  // the envelopes run on every 4th sample

    void processGroup() noexcept;
    float gate(float x) noexcept;
    float curve(float x) const noexcept;
    float stageSample(float v, float drive, float undo) noexcept;
    float pickRatio() noexcept;
    void compress(float* y) noexcept;

    // --- Settings, fixed after the constructor ---
    OnePole inputShelf_, highPass_, tilt_, lowCut1_, cabShelf_;
    std::array<OnePole, 3> eq_;
    Biquad lowCut2_;
    Fir pre_, post_;
    bool eqBeforeAmp_ = false;
    float preGain_ = 1.0f, postGain_ = 1.0f;

    bool gateOn_ = false;
    float gateLevel_ = 0.0f, gateDiff_ = 0.0f;  // scales of what the two detectors of the gate see
    float gateRate_ = 1.0f;                     // 44100 / sample rate: the gate constants are per sample at 44.1 kHz
    uint32_t gateBlock_ = 64;

    int over_ = 16;                             // oversampling of the curve
    float knee_ = 0.0f, kneeSpan_ = 0.0f, kneeCurve_ = 0.0f;
    bool hardClip_ = false;
    float clipUp_ = 1.0f, clipDown_ = 1.0f, invClipUp_ = 1.0f, invClipDown_ = 1.0f;
    float boost_ = 1.0f, invBoost_ = 1.0f;      // extra drive of the two curves of Clarity, taken back after them
    float envCoef_ = 0.0f, invFullDrive_ = 1.0f;
    bool clarityOn_ = false;
    float clarityNear_ = 0.5f, clarityFar_ = 0.5f;  // share of its own band and of the other band in each curve input
    float direct_ = 0.0f;

    bool compOn_ = false;
    float compLevel_ = 1.0f, compInvLevel_ = 1.0f, compDrive_ = 1.0f, compTarget_ = 1.0f, compCeiling_ = 1.0f, compCoef_ = 0.0f;

    bool pickOn_ = false;
    float pickScale_ = 1.0f, pickCoefA_ = 0.0f, pickCoefB_ = 0.0f, pickRelease_ = 0.0f;

    // --- State ---
    std::array<float, kGroup> in_{}, out_{};
    uint32_t fill_ = 0;

    std::vector<float> hum_;  // copy of the gate input 20 ms earlier
    size_t humPos_ = 0;
    uint32_t gateCount_ = 0;
    float gateDetector_ = 0.0f, gateHeld_ = 0.0f, gatePrev_ = 0.0f, gateCoef_ = 0.0f, gateLow1_ = 0.0f, gateLow2_ = 0.0f;

    float envelope_ = 0.0f;
    float groupDrive_ = 0.0f, groupUndo_ = 0.0f;    // drive factor and its inverse at the end of the previous group
    float sampleDrive_ = 0.0f, sampleUndo_ = 0.0f;  // same at the previous sample
    std::array<float, 2> curveIn_{};                // previous input of each curve (one without Clarity)
    std::array<Biquad, 2> lowPass_;                 // after the curve, at the oversampled rate
    Biquad clarityLow_, clarityHigh_;
    OnePole clarityDry_;

    float compUp_ = 0.0f, compDown_ = 0.0f, compRatio_ = 1.0f;

    std::array<Biquad, 2> pickHigh_;
    float pickEnvA_ = 0.0f, pickEnvB_ = 0.0f;
    std::array<float, 4> pickPeak_{};  // two peak followers in series per envelope
    std::array<float, 2> pickHold_{};
    float pickGain_ = 1.0f;
};

// Loads a profile document as a model that runs at `sampleRate`; returns nullptr and sets `error` otherwise
std::unique_ptr<NeuralModel> makeFirAmpModel(std::string_view text, uint32_t sampleRate, std::string* error);

}  // namespace audionode::guitar
