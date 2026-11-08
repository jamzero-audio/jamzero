#pragma once

#include "audionode/audio_processor.hpp"
#include "audionode/spsc_queue.hpp"

namespace audionode::dsp {

struct NoiseGateParams {
    float thresholdDb = -60.0f;
    float hysteresisDb = 3.0f;
    float attackMs = 1.0f;
    float holdMs = 20.0f;
    float releaseMs = 60.0f;
    float floorDb = -80.0f;  // attenuation applied while closed
};

// Peak-detecting noise gate with hysteresis, hold and smoothed gain; detection is linked across channels
class NoiseGate final : public AudioProcessor {
public:
    explicit NoiseGate(const NoiseGateParams& params = {});

    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override;

    // Single producer (control thread); applied at the next block boundary
    void setParams(const NoiseGateParams& params);

    bool isOpen() const noexcept { return open_; }

private:
    void applyParams(const NoiseGateParams& p) noexcept;

    SpscQueue<NoiseGateParams> pending_{4};
    double sampleRate_ = 48000.0;
    // Derived coefficients
    float openThreshold_ = 0.0f;
    float closeThreshold_ = 0.0f;
    float floorGain_ = 0.0f;
    float envRelease_ = 0.0f;
    float gainAttack_ = 0.0f;
    float gainRelease_ = 0.0f;
    uint32_t holdSamples_ = 0;
    // State
    float envelope_ = 0.0f;
    float gain_ = 0.0f;
    uint32_t holdCounter_ = 0;
    bool open_ = false;
    NoiseGateParams params_;
};

}  // namespace audionode::dsp
