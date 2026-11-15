#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

#include "audionode/audio_io.hpp"

namespace audionode::desktop {

// Counters of the live input ring (read from any thread)
struct LiveInputStats {
    uint64_t underruns = 0;       // blocks answered with silence because the device was late
    uint64_t droppedFrames = 0;   // frames discarded to keep the latency bounded
    uint64_t overflowFrames = 0;  // frames refused because the ring was full
};

// Live capture adapter: a device thread pushes frames, the audio thread reads whole blocks.
// The ring holds only a small margin above one block, so it adds at most about (block + margin) frames of latency;
// when the device runs late the block is silence, and when it runs early the oldest frames are dropped.
class LiveInput final : public IAudioInput {
public:
    LiveInput(uint32_t channels, uint32_t blockFrames, uint32_t marginFrames);

    uint32_t channelCount() const noexcept override { return channels_; }
    // Audio thread: one block of channelCount() channels, silence while priming or starved
    void read(AudioBlock& out) noexcept override;

    // Device thread: interleaved frames of a device with `deviceChannels`, taking channels from `firstChannel` on
    void push(const float* interleaved, uint32_t frames, uint32_t deviceChannels, uint32_t firstChannel) noexcept;

    // Frames the ring tries to hold before a block is read (block + margin)
    uint32_t prefillFrames() const noexcept { return prefill_; }
    uint32_t bufferedFrames() const noexcept;
    LiveInputStats stats() const noexcept;
    // Largest sample magnitude pushed since the last call (any thread); tells whether the device delivers a signal at all
    float takePeak() noexcept { return peak_.exchange(0.0f, std::memory_order_relaxed); }
    // Back to the priming state with the counters at zero (call while no thread uses the ring)
    void reset() noexcept;

private:
    uint32_t channels_;
    uint32_t blockFrames_;
    uint32_t prefill_;
    uint32_t highWater_;
    uint32_t capacity_;  // frames, power of two
    std::vector<float> ring_;
    std::atomic<uint64_t> write_{0};
    std::atomic<uint64_t> read_{0};
    bool primed_ = false;  // audio thread only
    std::atomic<uint64_t> underruns_{0};
    std::atomic<uint64_t> dropped_{0};
    std::atomic<uint64_t> overflow_{0};
    std::atomic<float> peak_{0.0f};
};

// Live playback adapter: the audio thread that runs the node writes blocks, then drains exactly what the device asks for.
// Both sides run on the same thread (the device callback), so there is no locking.
class LiveOutput final : public IAudioOutput {
public:
    explicit LiveOutput(uint32_t channels = 2, uint32_t capacityFrames = 8192);

    uint32_t channelCount() const noexcept override { return channels_; }
    void write(const ConstAudioBlock& in) noexcept override;

    uint32_t availableFrames() const noexcept { return fill_; }
    // Interleaved float output clamped to [-1, 1]; pads with silence (and counts it) when fewer frames are queued
    void drain(float* interleaved, uint32_t frames) noexcept;
    void clear() noexcept;
    uint64_t droppedFrames() const noexcept { return dropped_; }
    uint64_t starvedFrames() const noexcept { return starved_; }

private:
    uint32_t channels_;
    uint32_t capacity_;
    std::vector<std::vector<float>> ring_;
    uint32_t head_ = 0;
    uint32_t fill_ = 0;
    uint64_t dropped_ = 0;
    uint64_t starved_ = 0;
};

}  // namespace audionode::desktop
