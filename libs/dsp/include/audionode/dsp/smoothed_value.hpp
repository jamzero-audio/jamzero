#pragma once

#include <cstdint>

namespace audionode::dsp {

// Linear parameter ramp used to avoid zipper noise and clicks
class SmoothedValue {
public:
    // Sets the ramp duration; call outside the audio thread
    void prepare(double sampleRate, double rampSeconds) noexcept {
        rampSamples_ = static_cast<int32_t>(sampleRate * rampSeconds);
        if (rampSamples_ < 1) rampSamples_ = 1;
    }

    // Jumps to a value without ramping
    void setCurrentAndTarget(float value) noexcept {
        current_ = target_ = value;
        remaining_ = 0;
        step_ = 0.0f;
    }

    // Starts a ramp towards a new target
    void setTarget(float target) noexcept {
        if (target == target_) return;
        target_ = target;
        remaining_ = rampSamples_;
        step_ = (target_ - current_) / static_cast<float>(rampSamples_);
    }

    bool isSmoothing() const noexcept { return remaining_ > 0; }
    float current() const noexcept { return current_; }
    float target() const noexcept { return target_; }

    // Advances one sample and returns the new value
    float next() noexcept {
        if (remaining_ <= 0) return current_;
        --remaining_;
        current_ = remaining_ == 0 ? target_ : current_ + step_;
        return current_;
    }

    // Advances n samples at once
    void skip(int32_t n) noexcept {
        if (n >= remaining_) {
            current_ = target_;
            remaining_ = 0;
        } else if (n > 0) {
            current_ += step_ * static_cast<float>(n);
            remaining_ -= n;
        }
    }

private:
    float current_ = 0.0f;
    float target_ = 0.0f;
    float step_ = 0.0f;
    int32_t remaining_ = 0;
    int32_t rampSamples_ = 1;
};

}  // namespace audionode::dsp
