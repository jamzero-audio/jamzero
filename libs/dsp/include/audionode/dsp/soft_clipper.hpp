#pragma once

#include <atomic>

#include "audionode/audio_processor.hpp"

namespace audionode::dsp {

// Rational tanh approximation; exactly +-1 for |x| >= 3 and continuous everywhere
inline float fastTanh(float x) noexcept {
    if (x >= 3.0f) return 1.0f;
    if (x <= -3.0f) return -1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

// Soft clipper with input drive; output is bounded to [-1, 1]
class SoftClipper final : public AudioProcessor {
public:
    explicit SoftClipper(float driveDb = 0.0f);

    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override {}

    // Thread-safe
    void setDriveDb(float db) noexcept { driveDb_.store(db, std::memory_order_relaxed); }

private:
    std::atomic<float> driveDb_;
};

}  // namespace audionode::dsp
