#pragma once

#include <atomic>

#include "audionode/audio_processor.hpp"

namespace audionode::dsp {

// Zero-latency safety limiter: instant attack, smooth release, stereo-linked, hard ceiling
class Limiter final : public AudioProcessor {
public:
    explicit Limiter(float ceilingDb = -0.5f, float releaseMs = 80.0f);

    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override { gain_ = 1.0f; }

    // Thread-safe
    void setCeilingDb(float db) noexcept { ceilingDb_.store(db, std::memory_order_relaxed); }

    // Lowest gain applied during the last block (1.0 = no reduction); used for metering
    float lastMinGain() const noexcept { return lastMinGain_.load(std::memory_order_relaxed); }

private:
    std::atomic<float> ceilingDb_;
    std::atomic<float> lastMinGain_{1.0f};
    float releaseMs_;
    float releaseCoeff_ = 0.0f;
    float gain_ = 1.0f;
};

}  // namespace audionode::dsp
