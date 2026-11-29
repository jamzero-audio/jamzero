#pragma once

#include <atomic>
#include <vector>

#include "jamzero/audio_io.hpp"

namespace jamzero::node {

// Output wrapper with a linear gain ramp, used to hide the switch between two audio graphs.
// Audio thread only; steady state at unity gain forwards blocks untouched.
class FadingOutput final : public IAudioOutput {
public:
    FadingOutput(IAudioOutput& target, uint32_t maxFrames);

    uint32_t channelCount() const noexcept override { return target_.channelCount(); }
    void write(const ConstAudioBlock& in) noexcept override;

    // Starts a linear ramp to `gain` lasting `frames` samples (0 = immediate)
    void fadeTo(float gain, uint32_t frames) noexcept;
    // True when the ramp has finished
    bool settled() const noexcept { return remaining_ == 0; }
    float gain() const noexcept { return gain_; }
    // Also hands every block, as it leaves, to `tap` (the recorder; nullptr = none); it must outlive the output
    void setTap(IAudioOutput* tap) noexcept { tap_.store(tap, std::memory_order_release); }

private:
    // Writes to the target and the tap
    void forward(const ConstAudioBlock& block) noexcept;

    IAudioOutput& target_;
    std::atomic<IAudioOutput*> tap_{nullptr};
    uint32_t maxFrames_;
    float gain_ = 1.0f;
    float targetGain_ = 1.0f;
    float step_ = 0.0f;
    uint32_t remaining_ = 0;
    std::vector<float> storage_;
    std::vector<const float*> ptrs_;
};

}  // namespace jamzero::node
