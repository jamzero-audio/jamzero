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
#include "audionode/dsp/whammy.hpp"
#include "audionode/guitar/neural_amp.hpp"

namespace audionode::guitar {

// Settings of one guitar preset; the model and cabinet IR are prepared separately and installed by the caller
struct GuitarPreset {
    float inputTrimDb = 0.0f;
    bool gateEnabled = false;
    dsp::NoiseGateParams gate;
    bool whammyEnabled = false;
    dsp::WhammyParams whammy;
    bool ampEnabled = true;
    bool cabEnabled = true;
    bool eqEnabled = false;
    std::array<dsp::EqBand, 3> eq{{{120.0f, 0.0f, 0.707f}, {1000.0f, 0.0f, 0.707f}, {5000.0f, 0.0f, 0.707f}}};
    float outputGainDb = 0.0f;
};

// Instrument input -> trim -> noise gate -> whammy -> neural amp -> cabinet IR -> post EQ -> output gain.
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

    // Applies levels, enable flags, gate and EQ settings (smoothed / queued towards the audio thread)
    void applyPreset(const GuitarPreset& preset);

    bool installModel(std::unique_ptr<NeuralModel> model, std::string* error = nullptr) {
        return amp_.installModel(std::move(model), error);
    }

    bool installImpulseResponse(const float* ir, size_t length, uint32_t irSampleRate, std::string* error = nullptr,
                                bool normalize = false) {
        return cab_.setImpulseResponse(ir, length, irSampleRate, error, normalize);
    }

    // Frees replaced models and impulse responses
    void reclaim() {
        amp_.reclaim();
        cab_.reclaim();
    }

    // Sum of the enabled stages for the last applied preset
    CostEstimate estimateCost() const;

    NeuralAmp& amp() { return amp_; }
    dsp::Convolver& cabinet() { return cab_; }

private:
    dsp::Gain trim_{0.0f};
    dsp::NoiseGate gate_;
    dsp::Bypass gateBypass_{gate_, true};
    dsp::Whammy whammy_;
    dsp::Bypass whammyBypass_{whammy_, true};
    NeuralAmp amp_;
    dsp::Bypass ampBypass_{amp_, false};
    dsp::Convolver cab_;
    dsp::Bypass cabBypass_{cab_, false};
    dsp::ParametricEq eq_;
    dsp::Bypass eqBypass_{eq_, true};
    dsp::Gain outputGain_{0.0f};

    GuitarPreset preset_;  // control thread copy for cost estimation
};

}  // namespace audionode::guitar
