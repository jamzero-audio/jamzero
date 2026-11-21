#pragma once

#include <array>
#include <memory>
#include <string>

#include "audionode/audio_processor.hpp"
#include "audionode/cost_model.hpp"
#include "audionode/dsp/bypass.hpp"
#include "audionode/dsp/convolver.hpp"
#include "audionode/dsp/eq.hpp"
#include "audionode/dsp/gain.hpp"
#include "audionode/dsp/noise_gate.hpp"
#include "audionode/dsp/stage_effect.hpp"
#include "audionode/dsp/stage_slot.hpp"
#include "audionode/guitar/neural_amp.hpp"

namespace audionode::guitar {

constexpr int kMaxStagesPerZone = 4;

// One effect stage of a preset: a type, a switch and its parameter values in the units of the effect table
struct StageSettings {
    dsp::StageType type = dsp::StageType::None;
    bool enabled = true;
    dsp::StageParams params{};
};

// Ordered stages of one zone of the chain (before the amp or after the EQ)
struct StageList {
    std::array<StageSettings, kMaxStagesPerZone> items{};
    int count = 0;
};

constexpr int kMaxAmpKnobs = dsp::kMaxStageParams;

// Knob values of an amp model that has knobs, in the display units of the amp row of the effect table
struct AmpKnobs {
    int count = 0;                              // 0 = the model has no knobs, or it has not been loaded yet
    std::array<float, kMaxAmpKnobs> values{};
    uint32_t fromPreset = 0;                    // bit i: knob i has its value; the others take the value of the model file when it is loaded
};

// Settings of one guitar preset; the model and cabinet IR are prepared separately and installed by the caller
struct GuitarPreset {
    float inputTrimDb = 0.0f;
    bool gateEnabled = false;
    dsp::NoiseGateParams gate;
    bool ampEnabled = true;
    AmpKnobs amp;
    bool cabEnabled = true;
    bool eqEnabled = false;
    std::array<dsp::EqBand, 3> eq{{{120.0f, 0.0f, 0.707f}, {1000.0f, 0.0f, 0.707f}, {5000.0f, 0.0f, 0.707f}}};
    float outputGainDb = 0.0f;
    StageList pre;   // between the gate and the amp
    StageList post;  // between the EQ and the output gain
};

// Instrument input -> trim -> noise gate -> pre stages -> neural amp -> cabinet IR -> post EQ -> post stages -> output gain.
// Every stage can be bypassed click-free. Presets, models and IRs change while audio runs.
class GuitarChain final : public AudioProcessor {
public:
    // Guitar input is mono, so the default cabinet convolves a single channel
    static dsp::ConvolverConfig defaultCabinetConfig() {
        dsp::ConvolverConfig config;
        config.maxChannels = 1;
        return config;
    }

    explicit GuitarChain(const dsp::ConvolverConfig& convolver = defaultCabinetConfig());

    // Allocates every stage (not real-time safe)
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override;
    uint32_t latencySamples() const noexcept override;

    // --- Control thread ---

    // Applies levels, enable flags, gate, EQ and amp knob settings (smoothed / queued towards the audio thread)
    void applyPreset(const GuitarPreset& preset);

    bool installModel(std::unique_ptr<NeuralModel> model, std::string* error = nullptr) {
        return amp_.installModel(std::move(model), error);
    }

    bool installImpulseResponse(const float* ir, size_t length, uint32_t irSampleRate, std::string* error = nullptr,
                                bool normalize = false) {
        return cab_.setImpulseResponse(ir, length, irSampleRate, error, normalize);
    }

    // Frees replaced models, impulse responses and effects
    void reclaim() {
        amp_.reclaim();
        cab_.reclaim();
        for (auto& slot : slots_) slot.reclaim();
    }

    // Sum of the enabled stages for the last applied preset
    CostEstimate estimateCost() const;

    NeuralAmp& amp() { return amp_; }
    dsp::Convolver& cabinet() { return cab_; }

private:
    dsp::Gain trim_{0.0f};
    dsp::NoiseGate gate_;
    dsp::Bypass gateBypass_{gate_, true};
    NeuralAmp amp_;
    dsp::Bypass ampBypass_{amp_, false};
    dsp::Convolver cab_;
    dsp::Bypass cabBypass_{cab_, false};
    dsp::ParametricEq eq_;
    dsp::Bypass eqBypass_{eq_, true};
    std::array<dsp::StageSlot, 2 * kMaxStagesPerZone> slots_;  // pre stages first, then post stages
    dsp::Gain outputGain_{0.0f};

    void applyStages(const StageList& list, size_t firstSlot);

    uint32_t sampleRate_ = 48000;
    uint32_t maxBlock_ = 64;
    GuitarPreset preset_;  // control thread copy for cost estimation
};

}  // namespace audionode::guitar
