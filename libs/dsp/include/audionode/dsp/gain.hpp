#pragma once

#include <atomic>
#include <vector>

#include "audionode/audio_processor.hpp"
#include "audionode/dsp/smoothed_value.hpp"

namespace audionode::dsp {

// Gain stage with click-free smoothing; the target can be set from any thread
class Gain final : public AudioProcessor {
public:
    explicit Gain(float gainDb = 0.0f, double rampSeconds = 0.02);

    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override;

    // Thread-safe; the change is smoothed in the audio thread
    void setGainDb(float db) noexcept { targetDb_.store(db, std::memory_order_relaxed); }
    float gainDb() const noexcept { return targetDb_.load(std::memory_order_relaxed); }

private:
    std::atomic<float> targetDb_;
    double rampSeconds_;
    SmoothedValue smoothed_;
    std::vector<float> ramp_;
    float lastAppliedDb_;
};

}  // namespace audionode::dsp
