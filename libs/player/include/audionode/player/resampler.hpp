#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace audionode::player {

// Taps of the polyphase filter; one dot product of this length per output sample and channel
constexpr int kResampleTaps = 32;

// Dot product of kResampleTaps int16 samples with Q15 taps, accumulated in 32 bits (result is not shifted).
// `taps` is 16-byte aligned and 16 bytes past the end of `x` stay readable; `x` has any 2-byte alignment
using ResampleDotFn = int32_t (*)(const int16_t* x, const int16_t* taps);

// Portable reference kernel; platform kernels must return the same value for every input
int32_t resampleDotPortable(const int16_t* x, const int16_t* taps);

// Replaces the kernel used by every resampler (nullptr restores the portable one); call before audio starts
void setResampleKernel(ResampleDotFn fn);
ResampleDotFn resampleKernel();

// Exact rational resampler (in/out rate ratio reduced by their gcd): Kaiser-windowed sinc polyphase, Q15 taps, int16 in and out
class Resampler {
public:
    // Builds the filter bank; false when a rate is zero, the channel count is not 1 or 2, or the ratio needs too many phases
    bool configure(uint32_t inRate, uint32_t outRate, uint32_t channels, uint32_t maxInFrames);
    void reset();
    bool bypass() const { return bypass_; }
    uint32_t channels() const { return channels_; }

    // Largest output size for an input of inFrames frames (call-site buffer size)
    size_t maxOutFrames(size_t inFrames) const;

    // Converts interleaved input into interleaved output; inFrames must not exceed maxInFrames
    size_t process(const int16_t* in, size_t inFrames, int16_t* out);

    // Pushes the filter tail (silence) through at the end of a stream
    size_t flush(int16_t* out);

private:
    size_t run(size_t inFrames, int16_t* out);
    // First filter row, 16-byte aligned
    int16_t* tapsBase();

    uint32_t channels_ = 0;
    uint32_t in_ = 1;      // reduced ratio: advance of `in_` phase units per output sample
    uint32_t phases_ = 1;  // reduced ratio: `phases_` filter phases
    uint32_t maxIn_ = 0;
    bool bypass_ = true;
    uint32_t base_ = 0;   // buffer index of the first tap window of the next output
    uint32_t phase_ = 0;  // phase of the next output
    uint32_t len_ = 0;    // valid samples per channel in the history buffer
    std::vector<int16_t> taps_;  // phases_ rows of kResampleTaps
    std::vector<int16_t> buf_[2];
};

}  // namespace audionode::player
