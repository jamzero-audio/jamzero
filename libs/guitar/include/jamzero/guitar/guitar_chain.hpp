#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <string>

#include "jamzero/audio_processor.hpp"
#include "jamzero/cost_model.hpp"
#include "jamzero/dsp/bypass.hpp"
#include "jamzero/dsp/convolver.hpp"
#include "jamzero/dsp/eq.hpp"
#include "jamzero/dsp/gain.hpp"
#include "jamzero/dsp/noise_gate.hpp"
#include "jamzero/dsp/noise_reducer.hpp"
#include "jamzero/dsp/stage_effect.hpp"
#include "jamzero/dsp/stage_slot.hpp"
#include "jamzero/guitar/neural_amp.hpp"
#include "jamzero/handoff.hpp"
#include "jamzero/playhead.hpp"

namespace jamzero::guitar {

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
    bool noiseEnabled = true;          // the noise block: noise reduction, then the hard gate when it is on
    dsp::NoiseReducerParams noise;
    bool gateEnabled = false;          // the hard gate (only within the noise block)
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

// Instrument input -> trim -> noise reduction -> hard noise gate -> pre stages -> neural amp -> cabinet IR -> post EQ -> post stages -> output gain.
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
    ~GuitarChain() override;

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

    // The player whose place the sequencers follow; set before audio starts, outlives the chain
    void setPlayhead(const IPlayhead* playhead) noexcept { playhead_ = playhead; }
    // The song the sequencers follow while its file plays (nullptr: none)
    bool installSong(std::unique_ptr<dsp::SongMap> song) { return songs_.publish(song ? std::move(song) : std::make_unique<dsp::SongMap>()); }
    // Whether the file the player has is that song's
    void setSongPlaying(bool playing) noexcept { songPlaying_.store(playing, std::memory_order_relaxed); }

    // Frees replaced models, impulse responses, effects and songs
    void reclaim() {
        songs_.reclaim();
        amp_.reclaim();
        cab_.reclaim();
        for (auto& slot : slots_) slot.reclaim();
    }

    // Sum of the enabled stages for the last applied preset
    CostEstimate estimateCost() const;

    // Any thread: the gain measured from the noise block to the amp's output for quiet signals (dB), which the noise
    // reduction follows
    float followingGainDb() const noexcept { return followingDb_.load(std::memory_order_relaxed); }

    NeuralAmp& amp() { return amp_; }
    dsp::Convolver& cabinet() { return cab_; }

private:
    dsp::Gain trim_{0.0f};
    dsp::NoiseReducer reducer_;
    dsp::Bypass reducerBypass_{reducer_, false};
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

    // Audio thread: the cue of this block, nullptr when no song plays
    const dsp::SongCue* songCue() noexcept;
    void applyStages(const StageList& list, size_t firstSlot);
    // Audio thread: updates the following gain from the power of a block before the stages and after the amp
    void measureFollowingGain(const float* x, float before, uint32_t frames) noexcept;

    Handoff<dsp::SongMap> songs_;
    dsp::SongMap* song_ = nullptr;  // audio thread only; owned
    dsp::SongCue cue_;                    // audio thread only
    const IPlayhead* playhead_ = nullptr;
    std::atomic<bool> songPlaying_{false};

    uint32_t sampleRate_ = 48000;
    uint32_t maxBlock_ = 64;
    GuitarPreset preset_;  // control thread copy for cost estimation
    // Gain of the stages after the noise block, measured on quiet blocks (audio thread; published for reading)
    float following_ = dsp::NoiseReducer::kReferenceGainDb;
    std::atomic<float> followingDb_{dsp::NoiseReducer::kReferenceGainDb};
};

}  // namespace jamzero::guitar
