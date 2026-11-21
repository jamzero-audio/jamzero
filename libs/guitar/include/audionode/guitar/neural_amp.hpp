#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "audionode/audio_processor.hpp"
#include "audionode/guitar/neural_model.hpp"
#include "audionode/handoff.hpp"

namespace audionode::guitar {

// Neural amplifier processor: runs the first channel through the active model and repeats the result on
// every output channel. Models are loaded and reset on the control thread and swapped by fading the old one out and
// the new one in (never both running at once); without a model the input passes through unchanged.
class NeuralAmp final : public AudioProcessor {
public:
    NeuralAmp();
    ~NeuralAmp() override;

    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;

    // Clears the recurrent state of the active model
    void reset() noexcept override;

    // Control thread: validates the model against the engine's sample rate, resets it and queues it.
    // The previous model fades out over `fadeMs`, then the new one fades in over `fadeMs`.
    bool installModel(std::unique_ptr<NeuralModel> model, std::string* error = nullptr);

    // Control thread: frees replaced models
    void reclaim() {
        handoff_.reclaim();
        if (controls_) controls_->reclaim();
    }

    // Control thread: the knobs of the last installed model, nullptr when it has none
    const std::shared_ptr<ModelControls>& controls() const noexcept { return controls_; }
    // Control thread: turns the knobs of the last installed model (ignored by a model without knobs); no gap in the sound
    void setKnobs(const float* values, int count) {
        if (controls_) controls_->set(values, count);
    }

    // Duration of each fade, applied at the next prepare()
    void setFadeMs(double ms) noexcept { fadeMs_ = ms; }

    // Thread-safe: true once a model is active
    bool hasModel() const noexcept { return hasModel_.load(std::memory_order_relaxed); }

    // Control thread: estimate for the most recently installed model (zero if none)
    CostEstimate estimateCost() const { return estimate_; }

private:
    Handoff<NeuralModel> handoff_;
    std::shared_ptr<ModelControls> controls_;  // control thread only
    NeuralModel* active_ = nullptr;    // audio thread only
    NeuralModel* incoming_ = nullptr;  // audio thread only
    enum class Phase { Idle, Blending, FadingOut, FadingIn };
    Phase phase_ = Phase::Idle;  // audio thread only
    uint32_t fadeDone_ = 0;
    uint32_t fadeTotal_ = 1;
    std::atomic<bool> hasModel_{false};

    uint32_t sampleRate_ = 0;
    double fadeMs_ = 2.0;
    std::vector<float> scratchOld_;
    std::vector<float> scratchNew_;
    CostEstimate estimate_;
};

}  // namespace audionode::guitar
