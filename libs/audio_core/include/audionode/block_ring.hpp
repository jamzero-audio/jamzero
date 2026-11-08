#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

#include "audionode/audio_block.hpp"

namespace audionode {

// Bounded lock-free SPSC queue of fixed-size multichannel audio blocks (the "bounded audio queue")
class BlockRing {
public:
    BlockRing() = default;
    BlockRing(const BlockRing&) = delete;
    BlockRing& operator=(const BlockRing&) = delete;

    // Allocates storage (not real-time safe); must be called before use and while idle
    void configure(uint32_t slots, uint32_t channels, uint32_t blockFrames) {
        slots_ = slots < 2 ? 2 : slots;
        channels_ = channels;
        blockFrames_ = blockFrames;
        data_.assign(static_cast<size_t>(slots_) * channels_ * blockFrames_, 0.0f);
        frames_.assign(slots_, 0);
        valid_.assign(slots_, 0);
        head_.store(0, std::memory_order_relaxed);
        tail_.store(0, std::memory_order_relaxed);
    }

    uint32_t slots() const noexcept { return slots_; }
    uint32_t channels() const noexcept { return channels_; }
    uint32_t blockFrames() const noexcept { return blockFrames_; }

    // Number of queued blocks
    uint32_t size() const noexcept {
        return static_cast<uint32_t>(head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire));
    }

    // Producer: copies a block in; returns false when full or the block does not fit
    bool tryWrite(const ConstAudioBlock& in, bool valid = true) noexcept {
        if (in.frames > blockFrames_ || in.channelCount != channels_) return false;
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t tail = tail_.load(std::memory_order_acquire);
        if (head - tail >= slots_) return false;
        const size_t slot = head % slots_;
        float* base = slotData(slot);
        for (uint32_t c = 0; c < channels_; ++c) {
            std::memcpy(base + static_cast<size_t>(c) * blockFrames_, in.channels[c], in.frames * sizeof(float));
        }
        frames_[slot] = in.frames;
        valid_[slot] = valid ? 1 : 0;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    // Producer: queues a silent block, optionally flagged as "no audio available"
    bool tryWriteSilence(uint32_t frames, bool valid) noexcept {
        if (frames > blockFrames_) return false;
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t tail = tail_.load(std::memory_order_acquire);
        if (head - tail >= slots_) return false;
        const size_t slot = head % slots_;
        std::memset(slotData(slot), 0, static_cast<size_t>(channels_) * blockFrames_ * sizeof(float));
        frames_[slot] = frames;
        valid_[slot] = valid ? 1 : 0;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    // Consumer: copies the oldest block out and sets out.frames; returns false when empty
    bool tryRead(AudioBlock& out, bool& valid) noexcept {
        if (out.channelCount != channels_) return false;
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t head = head_.load(std::memory_order_acquire);
        if (head == tail) return false;
        const size_t slot = tail % slots_;
        const float* base = slotData(slot);
        const uint32_t frames = frames_[slot];
        for (uint32_t c = 0; c < channels_; ++c) {
            std::memcpy(out.channels[c], base + static_cast<size_t>(c) * blockFrames_, frames * sizeof(float));
        }
        out.frames = frames;
        valid = valid_[slot] != 0;
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    // Consumer: discards the oldest block; returns false when empty
    bool tryDrop() noexcept {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t head = head_.load(std::memory_order_acquire);
        if (head == tail) return false;
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

private:
    float* slotData(size_t slot) noexcept {
        return data_.data() + slot * channels_ * blockFrames_;
    }

    uint32_t slots_ = 0;
    uint32_t channels_ = 0;
    uint32_t blockFrames_ = 0;
    std::vector<float> data_;
    std::vector<uint32_t> frames_;
    std::vector<uint8_t> valid_;
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

}  // namespace audionode
