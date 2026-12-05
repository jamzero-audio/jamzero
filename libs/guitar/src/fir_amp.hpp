#pragma once

#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "jamzero/dsp/biquad.hpp"
#include "jamzero/guitar/neural_model.hpp"
#include "fir_amp_design.hpp"

namespace jamzero::guitar {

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

// The knobs a control surface can turn, in display order: the first kFirAmpMainKnobs are the everyday ones.
// Values are in display units (0..10, -5..5 or dB); clean_gain stays as the profile file sets it.
constexpr int kFirAmpMainKnobs = 6;
int firAmpKnobCount() noexcept;
const ModelParamInfo& firAmpKnobInfo(int index) noexcept;

// FIR amp: input filter -> tube stage (oversampled saturation curve with a gain computer) -> output filter (amp x cab).
// Every filter is designed on the control thread; process() and apply() never allocate. The output is 3 samples late:
// the envelopes of the tube stage, compressor and pick stage look at the last sample of each group of four.
class FirAmp {
public:
    // y = b0 x + b1 x[-1] + a1 y[-1]
    struct OnePoleK {
        float b0 = 1.0f, b1 = 0.0f, a1 = 0.0f;
    };

    // Every coefficient that follows from a profile, its knobs and the sample rate (no filter state, no taps)
    struct Settings {
        OnePoleK inputShelf, highPass, tilt, lowCut1, cabShelf, clarityDry;
        std::array<OnePoleK, 3> eq;
        dsp::BiquadCoeffs lowCut2, clarityLow, clarityHigh, pickHigh;
        std::array<dsp::BiquadCoeffs, 2> lowPass;  // after the curve, at the oversampled rate
        bool eqBeforeAmp = false;
        float preGain = 1.0f, postGain = 1.0f;

        bool gateOn = false;
        float gateLevel = 0.0f, gateDiff = 0.0f;  // scales of what the two detectors of the gate see
        float gateRate = 1.0f;                    // 44100 / sample rate: the gate constants are per sample at 44.1 kHz
        uint32_t gateBlock = 64;

        int over = 16;                            // oversampling of the curve
        float knee = 0.0f, kneeSpan = 0.0f, kneeCurve = 0.0f;
        bool hardClip = false;
        float clipUp = 1.0f, clipDown = 1.0f, invClipUp = 1.0f, invClipDown = 1.0f;
        float boost = 1.0f, invBoost = 1.0f;      // extra drive of the two curves of Clarity, taken back after them
        float envCoef = 0.0f, invFullDrive = 1.0f;
        bool clarityOn = false;
        float clarityNear = 0.5f, clarityFar = 0.5f;  // share of its own band and of the other band in each curve input
        float direct = 0.0f;

        bool compOn = false;
        float compLevel = 1.0f, compInvLevel = 1.0f, compDrive = 1.0f, compTarget = 1.0f, compCeiling = 1.0f, compCoef = 0.0f;

        bool pickOn = false;
        float pickScale = 1.0f, pickCoefA = 0.0f, pickCoefB = 0.0f, pickRelease = 0.0f;
    };

    // What the control thread hands over when a knob moves: complete, so the newest one is all the audio thread needs
    struct Update {
        Settings settings;
        std::vector<float> postTaps;  // output filter, last tap first
    };

    // `design` false: filters of the right length but silent (a package check, never played)
    FirAmp(const FirAmpProfile& profile, uint32_t sampleRate, bool design = true);

    // Control thread: the coefficients and the output filter (last tap first) of a profile
    static Settings computeSettings(const FirAmpProfile& profile, uint32_t sampleRate);
    static std::vector<float> designPost(const FirAmpProfile& profile, uint32_t sampleRate);
    // The same design, computed (designPost takes it from the design cache when it was made before)
    static std::vector<float> designPostUncached(const FirAmpProfile& profile, uint32_t sampleRate);

    void reset() noexcept;
    void process(const float* in, float* out, uint32_t n) noexcept;
    // Audio thread, between two process() calls: takes new settings. The taps are swapped into `update`, the two gains
    // glide over 10 ms, a stage that switches on starts from a cleared state.
    void apply(Update& update) noexcept;

    static constexpr uint32_t kLatencySamples = 3;
    size_t preTaps() const noexcept { return pre_.size(); }
    size_t postTaps() const noexcept { return post_.size(); }
    const std::vector<float>& postCoefficients() const noexcept { return post_.coefficients(); }
    int oversampling() const noexcept { return s_.over; }
    CostEstimate estimateCost() const;

private:
    struct OnePole {
        float x1 = 0.0f, y1 = 0.0f;
        float run(const OnePoleK& k, float x) noexcept {
            const float y = k.b0 * x + k.b1 * x1 + k.a1 * y1;
            x1 = x;
            y1 = y;
            return y;
        }
        void clear() noexcept { x1 = y1 = 0.0f; }
    };

    struct Biquad {
        dsp::BiquadState s;
        float run(const dsp::BiquadCoeffs& k, float x) noexcept { return dsp::processBiquad(k, s, x); }
        void clear() noexcept { s = dsp::BiquadState{}; }
    };

    static constexpr int kGroup = 4;  // the envelopes run on every 4th sample

    // Direct-form FIR run on a group of samples at once over a linear history, so the four outputs share every tap load
    class Fir {
    public:
        // Taps last first, their count a multiple of kGroup (see padTaps)
        void set(const std::vector<float>& reversed);
        // Exchanges the taps (last first) with another set of the same length; the history stays
        void swapTaps(std::vector<float>& reversed) noexcept;
        // Filters kGroup samples in place
        void run(float* x) noexcept;
        void clear() noexcept;
        size_t size() const noexcept { return count_; }
        const std::vector<float>& coefficients() const noexcept { return reversed_; }

    private:
        static constexpr size_t kSpan = 256;  // samples written between two moves of the history to its start
        std::vector<float> reversed_;  // taps, last first
        std::vector<float> history_;   // count_ - 1 past samples, then up to kSpan new ones
        size_t count_ = 0;
        size_t end_ = 0;  // first free place in history_
    };
    // Prepends zero taps (on the oldest samples) up to a multiple of kGroup
    static void padTaps(std::vector<float>& reversed);

    void processGroup() noexcept;
    float gate(float x) noexcept;
    float curve(float x) const noexcept;
    float stageSample(float v, float drive, float undo) noexcept;
    float pickRatio() noexcept;
    void compress(float* y) noexcept;
    void clearStage() noexcept;
    void clearGate() noexcept;
    void clearCompressor() noexcept;
    void clearPick() noexcept;

    Settings s_;
    Fir pre_, post_;
    uint32_t rampGroups_ = 1;  // groups of four samples a gain change takes

    // --- State ---
    std::array<float, kGroup> in_{}, out_{};
    uint32_t fill_ = 0;

    OnePole inputShelf_, highPass_, tilt_, lowCut1_, cabShelf_, clarityDry_;
    std::array<OnePole, 3> eq_;
    Biquad lowCut2_, clarityLow_, clarityHigh_;
    std::array<Biquad, 2> lowPass_;

    float preGain_ = 1.0f, postGain_ = 1.0f, direct_ = 0.0f;  // the three gains as they are now, gliding to their settings
    float preStep_ = 0.0f, postStep_ = 0.0f, directStep_ = 0.0f;
    uint32_t rampLeft_ = 0;
    bool played_ = false;  // a sample went through since the last reset: only then a gain change has something to glide from

    std::vector<float> hum_;  // copy of the gate input 20 ms earlier
    size_t humPos_ = 0;
    uint32_t gateCount_ = 0;
    float gateDetector_ = 0.0f, gateHeld_ = 0.0f, gatePrev_ = 0.0f, gateCoef_ = 0.0f, gateLow1_ = 0.0f, gateLow2_ = 0.0f;

    float envelope_ = 0.0f;
    float groupDrive_ = 0.0f, groupUndo_ = 0.0f;    // drive factor and its inverse at the end of the previous group
    float sampleDrive_ = 0.0f, sampleUndo_ = 0.0f;  // same at the previous sample
    std::array<float, 2> curveIn_{};                // previous input of each curve (one without Clarity)

    float compUp_ = 0.0f, compDown_ = 0.0f, compRatio_ = 1.0f;

    std::array<Biquad, 2> pickHigh_;
    float pickEnvA_ = 0.0f, pickEnvB_ = 0.0f;
    std::array<float, 4> pickPeak_{};  // two peak followers in series per envelope
    std::array<float, 2> pickHold_{};
    float pickGain_ = 1.0f;
};

// Loads a profile document as a model that runs at `sampleRate`; returns nullptr and sets `error` otherwise
std::unique_ptr<NeuralModel> makeFirAmpModel(std::string_view text, uint32_t sampleRate, std::string* error, ModelLoad load = ModelLoad::Run);

}  // namespace jamzero::guitar
