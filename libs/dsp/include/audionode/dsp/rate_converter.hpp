#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace audionode::dsp {

// Exact rational sample rate converter in float (in/out ratio reduced by their gcd): polyphase Kaiser-windowed sinc, linear
// phase. It lets a chain that runs at one rate (48 kHz, the rate of the models and the measurements) sit behind a device or a
// host at another one. prepare() designs the filter and allocates (control thread); process() never allocates, never blocks and
// takes any number of frames. Equal rates are a bypass with no latency.
class RateConverter {
public:
    // Taps of one polyphase branch when the rate goes up; a rate that goes down by r uses r times more so the delay stays the same
    static constexpr uint32_t kDefaultTaps = 48;

    // Designs the filter for `inRate` -> `outRate` with `channels` planar channels; `taps` sets quality against latency.
    // The pass band ends at 91% of the lower Nyquist frequency (20 kHz at 44.1 kHz), the stop band is about 70 dB down. Rates
    // must be 8 kHz to 384 kHz and their reduced ratio at most 1024 phases. False when the rates are not supported.
    bool prepare(uint32_t inRate, uint32_t outRate, uint32_t channels, uint32_t taps = kDefaultTaps);

    // Converts `inFrames` frames of every channel and writes the produced frames; returns how many were written. `out` needs room
    // for maxOutFrames(inFrames). Real-time safe.
    size_t process(const float* const* in, size_t inFrames, float* const* out) noexcept;

    // Upper bound of the frames one process() call produces from `inFrames`
    size_t maxOutFrames(size_t inFrames) const noexcept;
    // Clears the history (silence in, as after prepare())
    void reset() noexcept;

    bool bypass() const noexcept { return up_ == down_; }
    uint32_t inRate() const noexcept { return inRate_; }
    uint32_t outRate() const noexcept { return outRate_; }
    uint32_t channels() const noexcept { return channels_; }
    // Delay of the filter in seconds (linear phase: the same at every frequency); 0 for a bypass
    double latencySeconds() const noexcept;
    // Taps of one branch (the dot product length per output frame)
    uint32_t branchTaps() const noexcept { return taps_; }

private:
    void convertChunk(const float* const* in, size_t frames, float* const* out, size_t offset, size_t& produced) noexcept;

    static constexpr size_t kChunk = 256;  // input frames copied into the history per step

    uint32_t inRate_ = 0, outRate_ = 0, channels_ = 0;
    uint32_t up_ = 1, down_ = 1;  // reduced ratio: out/in = up/down
    uint32_t taps_ = 0;           // per branch
    std::vector<float> coeffs_;   // up_ branches of taps_, each in the order of the history (oldest first)
    std::vector<std::vector<float>> history_;  // taps_ - 1 old frames then the new ones
    size_t filled_ = 0;    // valid frames in each history
    size_t next_ = 0;      // history index of the newest input frame the next output needs
    uint32_t phase_ = 0;   // branch of the next output
};

}  // namespace audionode::dsp
