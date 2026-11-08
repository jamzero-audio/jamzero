#pragma once

#include <vector>

#include "audionode/audio_io.hpp"

namespace audionode::node {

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

private:
    IAudioOutput& target_;
    uint32_t maxFrames_;
    float gain_ = 1.0f;
    float targetGain_ = 1.0f;
    float step_ = 0.0f;
    uint32_t remaining_ = 0;
    std::vector<float> storage_;
    std::vector<const float*> ptrs_;
};

}  // namespace audionode::node
