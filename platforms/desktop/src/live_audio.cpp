#include "audionode/desktop/live_audio.hpp"

#include <algorithm>
#include <cstring>

namespace audionode::desktop {

namespace {

// Smallest power of two that is at least n
uint32_t ceilPow2(uint32_t n) {
    uint32_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

}  // namespace

LiveInput::LiveInput(uint32_t channels, uint32_t blockFrames, uint32_t marginFrames)
    : channels_(std::min(std::max(channels, 1u), kMaxChannels)),
      blockFrames_(std::max(blockFrames, 1u)),
      prefill_(blockFrames_ + marginFrames),
      highWater_(prefill_ + 2 * blockFrames_),
      capacity_(ceilPow2(std::max(8192u, 4 * highWater_))),
      ring_(static_cast<size_t>(capacity_) * channels_, 0.0f) {}

uint32_t LiveInput::bufferedFrames() const noexcept {
    return static_cast<uint32_t>(write_.load(std::memory_order_acquire) - read_.load(std::memory_order_acquire));
}

LiveInputStats LiveInput::stats() const noexcept {
    return {underruns_.load(std::memory_order_relaxed), dropped_.load(std::memory_order_relaxed),
            overflow_.load(std::memory_order_relaxed)};
}

void LiveInput::reset() noexcept {
    read_.store(write_.load(std::memory_order_acquire), std::memory_order_release);
    primed_ = false;
    underruns_.store(0, std::memory_order_relaxed);
    dropped_.store(0, std::memory_order_relaxed);
    overflow_.store(0, std::memory_order_relaxed);
}

void LiveInput::push(const float* interleaved, uint32_t frames, uint32_t deviceChannels, uint32_t firstChannel) noexcept {
    if (deviceChannels == 0) return;
    const uint64_t w = write_.load(std::memory_order_relaxed);
    const uint64_t r = read_.load(std::memory_order_acquire);
    const uint32_t room = capacity_ - static_cast<uint32_t>(w - r);
    const uint32_t n = std::min(frames, room);
    if (n < frames) overflow_.fetch_add(frames - n, std::memory_order_relaxed);
    const uint32_t mask = capacity_ - 1;
    float peak = 0.0f;
    for (uint32_t i = 0; i < n; ++i) {
        float* dst = &ring_[static_cast<size_t>((w + i) & mask) * channels_];
        for (uint32_t c = 0; c < channels_; ++c) {
            const uint32_t src = std::min(firstChannel + c, deviceChannels - 1);
            dst[c] = interleaved[static_cast<size_t>(i) * deviceChannels + src];
            peak = std::max(peak, std::fabs(dst[c]));
        }
    }
    float seen = peak_.load(std::memory_order_relaxed);
    while (peak > seen && !peak_.compare_exchange_weak(seen, peak, std::memory_order_relaxed)) {
    }
    write_.store(w + n, std::memory_order_release);
}

void LiveInput::read(AudioBlock& out) noexcept {
    const uint32_t frames = out.frames;
    const auto silence = [&] {
        for (uint32_t c = 0; c < out.channelCount; ++c) std::memset(out.channels[c], 0, frames * sizeof(float));
    };
    const uint64_t w = write_.load(std::memory_order_acquire);
    uint64_t r = read_.load(std::memory_order_relaxed);
    uint64_t avail = w - r;

    // Wait for the margin before the first block and after every underrun
    if (!primed_) {
        if (avail < std::max(prefill_, frames)) {
            silence();
            return;
        }
        primed_ = true;
    }
    // The device ran ahead: drop the oldest frames rather than keep a growing delay
    if (avail > highWater_) {
        const uint64_t keep = std::max(prefill_, frames);
        dropped_.fetch_add(avail - keep, std::memory_order_relaxed);
        r = w - keep;
        avail = keep;
    }
    if (avail < frames) {
        underruns_.fetch_add(1, std::memory_order_relaxed);
        primed_ = false;
        silence();
        return;
    }

    const uint32_t mask = capacity_ - 1;
    for (uint32_t i = 0; i < frames; ++i) {
        const float* src = &ring_[static_cast<size_t>((r + i) & mask) * channels_];
        for (uint32_t c = 0; c < out.channelCount; ++c) out.channels[c][i] = src[std::min(c, channels_ - 1)];
    }
    read_.store(r + frames, std::memory_order_release);
}

LiveOutput::LiveOutput(uint32_t channels, uint32_t capacityFrames)
    : channels_(std::min(std::max(channels, 1u), kMaxChannels)),
      capacity_(std::max(capacityFrames, 1u)),
      ring_(channels_, std::vector<float>(capacity_, 0.0f)) {}

void LiveOutput::write(const ConstAudioBlock& in) noexcept {
    const uint32_t room = capacity_ - fill_;
    const uint32_t n = std::min(in.frames, room);
    dropped_ += in.frames - n;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t slot = (head_ + fill_ + i) % capacity_;
        for (uint32_t c = 0; c < channels_; ++c) ring_[c][slot] = in.channels[std::min(c, in.channelCount - 1)][i];
    }
    fill_ += n;
}

void LiveOutput::drain(float* interleaved, uint32_t frames) noexcept {
    const uint32_t n = std::min(frames, fill_);
    for (uint32_t i = 0; i < n; ++i) {
        for (uint32_t c = 0; c < channels_; ++c) {
            interleaved[static_cast<size_t>(i) * channels_ + c] = std::clamp(ring_[c][(head_ + i) % capacity_], -1.0f, 1.0f);
        }
    }
    head_ = (head_ + n) % capacity_;
    fill_ -= n;
    if (n < frames) {
        starved_ += frames - n;
        std::memset(interleaved + static_cast<size_t>(n) * channels_, 0, static_cast<size_t>(frames - n) * channels_ * sizeof(float));
    }
}

void LiveOutput::clear() noexcept {
    head_ = 0;
    fill_ = 0;
    dropped_ = 0;
    starved_ = 0;
}

}  // namespace audionode::desktop
