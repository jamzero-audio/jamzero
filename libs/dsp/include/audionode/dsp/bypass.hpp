#pragma once

#include <atomic>
#include <vector>

#include "audionode/audio_processor.hpp"
#include "audionode/dsp/smoothed_value.hpp"

namespace audionode::dsp {

// Wraps a processor with a click-free (crossfaded) bypass switch; the inner processor is not owned
class Bypass final : public AudioProcessor {
public:
    explicit Bypass(AudioProcessor& inner, bool bypassed = false, double fadeSeconds = 0.005);

    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override;
    uint32_t latencySamples() const noexcept override { return inner_.latencySamples(); }

    // Thread-safe
    void setBypassed(bool bypassed) noexcept { bypassed_.store(bypassed, std::memory_order_relaxed); }
    bool isBypassed() const noexcept { return bypassed_.load(std::memory_order_relaxed); }

private:
    AudioProcessor& inner_;
    std::atomic<bool> bypassed_;
    double fadeSeconds_;
    SmoothedValue mix_;  // 0 = dry (bypassed), 1 = processed
    bool innerActive_;
    uint32_t maxBlock_ = 0;
    std::vector<float> scratch_;
    std::vector<float> ramp_;
};

}  // namespace audionode::dsp
