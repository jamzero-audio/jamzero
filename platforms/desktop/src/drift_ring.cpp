#include "jamzero/desktop/drift_ring.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::desktop {

namespace {
constexpr double kSmoothSeconds = 0.5;   // averaging of the measured distance (ASSUMED)
constexpr double kCorrectSeconds = 2.0;  // time constant of the correction, slow enough to stay inaudible (ASSUMED)
constexpr double kMaxCorrection = 0.002; // 3.5 cents, reached only after a stall
constexpr uint64_t kNeighbours = 3;      // frames the interpolation reads around its position
}  // namespace

void DriftRing::prepare(uint32_t channels, uint32_t sampleRate, uint32_t pushFrames, uint32_t pullFrames, uint32_t marginFrames) {
    channels_ = std::max(channels, 1u);
    rate_ = std::max(sampleRate, 1u);
    target_ = static_cast<double>(pushFrames) + pullFrames + marginFrames + kNeighbours;
    maxElapsed_ = 2.0 * pushFrames / rate_;
    capacity_ = 1;
    while (capacity_ < 4 * target_ || capacity_ < 4096) capacity_ <<= 1;
    ring_.assign(static_cast<size_t>(capacity_) * channels_, 0.0f);
    write_ = 0;
    read_ = 0;
    pushedAt_ = 0.0;
    frac_ = error_ = 0.0;
    primed_ = false;
    gaps_ = 0;
}

void DriftRing::push(const float* interleaved, uint32_t frames, double now) noexcept {
    const uint64_t w = write_.load(std::memory_order_relaxed);
    const uint64_t used = w - read_.load(std::memory_order_acquire) + kNeighbours;  // the frame before the reader is still read
    const uint32_t n = used >= capacity_ ? 0 : std::min(frames, static_cast<uint32_t>(capacity_ - used));
    for (uint32_t i = 0; i < n; ++i) {
        std::copy_n(interleaved + static_cast<size_t>(i) * channels_, channels_, &ring_[static_cast<size_t>((w + i) & (capacity_ - 1)) * channels_]);
    }
    pushedAt_.store(now, std::memory_order_relaxed);
    write_.store(w + n, std::memory_order_release);
}

void DriftRing::pull(float* out, uint32_t frames, double now) noexcept {
    const uint64_t w = write_.load(std::memory_order_acquire);
    uint64_t r = read_.load(std::memory_order_relaxed);
    // The frames captured since the last push count too: without them the distance moves in steps of one push
    const double elapsed = std::clamp(now - pushedAt_.load(std::memory_order_relaxed), 0.0, maxElapsed_) * rate_;
    double distance = static_cast<double>(w - r) - frac_ + elapsed;

    // Far too much waiting (the output had stopped): start again from the target rather than play late for seconds
    if (primed_ && error_ > 0.02 * rate_) primed_ = false;
    if (!primed_) {
        const double start = static_cast<double>(w) + elapsed - target_;
        if (distance < target_ || start < static_cast<double>(r)) {
            std::fill_n(out, static_cast<size_t>(frames) * channels_, 0.0f);
            return;
        }
        r = static_cast<uint64_t>(start);
        frac_ = start - static_cast<double>(r);
        distance = target_;
        error_ = 0.0;
        primed_ = true;
    }

    error_ += std::min(1.0, frames / (rate_ * kSmoothSeconds)) * (distance - target_ - error_);
    const double step = 1.0 + std::clamp(error_ / (rate_ * kCorrectSeconds), -kMaxCorrection, kMaxCorrection);
    const double end = frac_ + step * frames;
    if (r + static_cast<uint64_t>(end) + kNeighbours > w) {
        std::fill_n(out, static_cast<size_t>(frames) * channels_, 0.0f);
        gaps_.fetch_add(1, std::memory_order_relaxed);
        primed_ = false;
        return;
    }

    const uint64_t mask = capacity_ - 1;
    for (uint32_t i = 0; i < frames; ++i) {
        const double at = frac_ + step * i;
        const uint64_t whole = static_cast<uint64_t>(at);
        const float t = static_cast<float>(at - static_cast<double>(whole));
        const float* a = &ring_[static_cast<size_t>((r + whole - 1) & mask) * channels_];
        const float* b = &ring_[static_cast<size_t>((r + whole) & mask) * channels_];
        const float* c = &ring_[static_cast<size_t>((r + whole + 1) & mask) * channels_];
        const float* d = &ring_[static_cast<size_t>((r + whole + 2) & mask) * channels_];
        for (uint32_t ch = 0; ch < channels_; ++ch) {
            // Cubic Hermite through the two middle frames
            const float c1 = 0.5f * (c[ch] - a[ch]);
            const float c2 = a[ch] - 2.5f * b[ch] + 2.0f * c[ch] - 0.5f * d[ch];
            const float c3 = 0.5f * (d[ch] - a[ch]) + 1.5f * (b[ch] - c[ch]);
            out[static_cast<size_t>(i) * channels_ + ch] = ((c3 * t + c2) * t + c1) * t + b[ch];
        }
    }
    const uint64_t moved = static_cast<uint64_t>(end);
    frac_ = end - static_cast<double>(moved);
    read_.store(r + moved, std::memory_order_release);
}

}  // namespace jamzero::desktop
