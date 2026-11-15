#include "audionode/player/resampler.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace audionode::player {

namespace {

ResampleDotFn g_kernel = resampleDotPortable;

constexpr uint32_t kMaxPhases = 2048;
constexpr float kKaiserBeta = 6.0f;  // about 63 dB stopband with 32 taps
constexpr float kPassEdge = 0.438f;  // cutoff in cycles per input sample (transition band centred below Nyquist)
constexpr int kCenter = kResampleTaps / 2 - 1;

// The filter bank is designed in single precision: the ESP32-P4 has a float FPU but no double one (double design took over a second there)
// Zeroth-order modified Bessel function of the first kind (the series converges well before 24 terms for the Kaiser argument range)
float besselI0(float x) {
    float sum = 1.0f;
    float term = 1.0f;
    for (int k = 1; k < 24; ++k) {
        const float half = x / (2.0f * static_cast<float>(k));
        term *= half * half;
        sum += term;
    }
    return sum;
}

float sinc(float x) {
    if (std::fabs(x) < 1e-9f) return 1.0f;
    const float a = static_cast<float>(M_PI) * x;
    return std::sin(a) / a;
}

int16_t clamp16(int32_t v) { return static_cast<int16_t>(std::min<int32_t>(32767, std::max<int32_t>(-32768, v))); }

}  // namespace

int32_t resampleDotPortable(const int16_t* x, const int16_t* taps) {
    int32_t acc = 0;
    for (int k = 0; k < kResampleTaps; ++k) acc += static_cast<int32_t>(x[k]) * taps[k];
    return acc;
}

void setResampleKernel(ResampleDotFn fn) { g_kernel = fn ? fn : resampleDotPortable; }

ResampleDotFn resampleKernel() { return g_kernel; }

bool Resampler::configure(uint32_t inRate, uint32_t outRate, uint32_t channels, uint32_t maxInFrames) {
    if (inRate == 0 || outRate == 0 || channels < 1 || channels > 2 || maxInFrames == 0) return false;
    const uint32_t g = std::gcd(inRate, outRate);
    in_ = inRate / g;
    phases_ = outRate / g;
    if (phases_ > kMaxPhases) return false;
    channels_ = channels;
    maxIn_ = std::max<uint32_t>(maxInFrames, kResampleTaps);
    bypass_ = inRate == outRate;
    taps_.clear();
    for (auto& b : buf_) b.clear();
    if (!bypass_) {
        taps_.assign(static_cast<size_t>(phases_) * kResampleTaps + 8, 0);  // 8 spare samples to align the first row
        // A downsampling ratio lowers the cutoff so that the output rate is respected
        const float fc = kPassEdge * std::min(1.0f, static_cast<float>(outRate) / static_cast<float>(inRate));
        const float besselBeta = besselI0(kKaiserBeta);
        for (uint32_t p = 0; p < phases_; ++p) {
            const float frac = static_cast<float>(p) / static_cast<float>(phases_);
            float h[kResampleTaps];
            float sum = 0.0f;
            for (int k = 0; k < kResampleTaps; ++k) {
                const float d = static_cast<float>(k - kCenter) - frac;
                const float r = d / static_cast<float>(kResampleTaps / 2);
                const float w = std::fabs(r) < 1.0f ? besselI0(kKaiserBeta * std::sqrt(1.0f - r * r)) / besselBeta : 0.0f;
                h[k] = sinc(2.0f * fc * d) * w;
                sum += h[k];
            }
            int16_t* row = tapsBase() + static_cast<size_t>(p) * kResampleTaps;
            int32_t qsum = 0;
            int32_t absSum = 0;
            int big = 0;
            for (int k = 0; k < kResampleTaps; ++k) {
                row[k] = static_cast<int16_t>(std::lround(h[k] / sum * 32768.0f));
                qsum += row[k];
                absSum += std::abs(row[k]);
                if (std::abs(row[k]) > std::abs(row[big])) big = k;
            }
            // Unity gain at DC for every phase
            row[big] = static_cast<int16_t>(row[big] + (32768 - qsum));
            if (absSum > 65535) return false;  // the 32-bit accumulator could overflow
        }
        for (uint32_t c = 0; c < channels_; ++c) buf_[c].assign(kResampleTaps + maxIn_ + 16, 0);  // slack: vector kernels may read 16 bytes past a window
    }
    reset();
    return true;
}

int16_t* Resampler::tapsBase() {
    const uintptr_t address = reinterpret_cast<uintptr_t>(taps_.data());
    return taps_.data() + ((16 - (address & 15)) & 15) / sizeof(int16_t);
}

void Resampler::reset() {
    base_ = 0;
    phase_ = 0;
    len_ = kCenter;  // zero history before the first sample
    for (uint32_t c = 0; c < channels_; ++c) std::fill(buf_[c].begin(), buf_[c].end(), int16_t{0});
}

size_t Resampler::maxOutFrames(size_t inFrames) const {
    if (bypass_) return inFrames;
    return inFrames * phases_ / in_ + 2;
}

size_t Resampler::process(const int16_t* in, size_t inFrames, int16_t* out) {
    if (inFrames == 0) return 0;
    if (bypass_) {
        std::copy(in, in + inFrames * channels_, out);
        return inFrames;
    }
    if (inFrames > maxIn_) inFrames = maxIn_;
    for (uint32_t c = 0; c < channels_; ++c) {
        int16_t* dst = buf_[c].data() + len_;
        for (size_t i = 0; i < inFrames; ++i) dst[i] = in[i * channels_ + c];
    }
    len_ += static_cast<uint32_t>(inFrames);
    return run(inFrames, out);
}

size_t Resampler::flush(int16_t* out) {
    if (bypass_) return 0;
    const uint32_t tail = kResampleTaps / 2;
    for (uint32_t c = 0; c < channels_; ++c) std::fill_n(buf_[c].data() + len_, tail, int16_t{0});
    len_ += tail;
    return run(tail, out);
}

size_t Resampler::run(size_t, int16_t* out) {
    const ResampleDotFn dot = g_kernel;
    const int16_t* const taps = tapsBase();
    size_t produced = 0;
    while (base_ + kResampleTaps <= len_) {
        const int16_t* row = taps + static_cast<size_t>(phase_) * kResampleTaps;
        for (uint32_t c = 0; c < channels_; ++c) {
            const int32_t acc = dot(buf_[c].data() + base_, row);
            out[produced * channels_ + c] = clamp16((acc + 16384) >> 15);
        }
        ++produced;
        phase_ += in_;
        base_ += phase_ / phases_;
        phase_ %= phases_;
    }
    // Drop the consumed samples; the next window still needs the last ones
    const uint32_t keep = len_ - base_;
    for (uint32_t c = 0; c < channels_; ++c) std::move(buf_[c].begin() + base_, buf_[c].begin() + len_, buf_[c].begin());
    len_ = keep;
    base_ = 0;
    return produced;
}

}  // namespace audionode::player
