#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

namespace jamzero::desktop {

// Groups the calls of one device thread that follow each other at once (a packet), and tells the usual size of one.
// One thread only.
struct PacketMeter {
    static constexpr uint32_t kRecent = 32;
    uint32_t recent[kRecent] = {};
    uint32_t count = 0;  // packets complete
    uint32_t current = 0;
    uint32_t lastFrames = 0;
    double lastAt = 0.0;
    // True when this call starts a new packet; `now` in seconds
    bool add(uint32_t frames, double now, double rate) noexcept;
    // Frames of the usual packet (the third largest of the recent ones once 8 are complete)
    uint32_t usual() const noexcept;
};

// Joins a capture device to an output device that runs on another clock: the capture thread pushes, the output thread pulls.
// The reader moves a little faster or slower than one frame per frame (cubic interpolation, at most 0.2%) so that the
// distance between the two stays at its target: no block is ever dropped or repeated because of the drift.
// A device may work in packets larger than a callback (WASAPI: 10 ms, cut by RtAudio into several callbacks in a row): the
// target follows the packets seen on each side, and grows a little each time the capture comes too late.
class DriftRing {
public:
    // Frames per call of each side, both at `sampleRate`; `marginFrames` covers the lateness of the threads. Allocates.
    void prepare(uint32_t channels, uint32_t sampleRate, uint32_t pushFrames, uint32_t pullFrames, uint32_t marginFrames);

    // Capture thread: interleaved frames, `now` in seconds (one monotonic clock for both sides)
    void push(const float* interleaved, uint32_t frames, double now) noexcept;
    // Output thread: always fills `out`, with silence until the target is reached and when the capture stopped
    void pull(float* out, uint32_t frames, double now) noexcept;

    // Distance kept between the two sides just before a pull (any thread)
    double targetFrames() const noexcept { return target_.load(std::memory_order_relaxed); }
    // Times the capture was too late after it had started (each is heard as a gap)
    uint64_t gaps() const noexcept { return gaps_.load(std::memory_order_relaxed); }
    // Usual packet of the capture, in frames of `sampleRate`; 0 until 8 packets were seen (any thread)
    uint32_t capturePacketFrames() const noexcept { return measuredPush_.load(std::memory_order_relaxed); }

private:
    uint32_t channels_ = 1;
    uint32_t capacity_ = 0;  // frames, power of two
    double rate_ = 48000.0;
    std::vector<float> ring_;
    std::atomic<uint64_t> write_{0};
    std::atomic<uint64_t> read_{0};
    std::atomic<double> target_{0.0};
    // The packet being captured: when it started, the frames written before it, the usual size of one
    std::atomic<double> packetAt_{0.0};
    std::atomic<uint64_t> packetBase_{0};
    std::atomic<uint32_t> pushPacket_{0};
    std::atomic<uint32_t> measuredPush_{0};
    PacketMeter pushes_;  // capture thread only
    // Output thread only
    double frac_ = 0.0;   // read position after read_, 0..1
    double error_ = 0.0;  // smoothed distance less the target, frames
    double margin_ = 0.0;
    double firstPull_ = -1.0;
    PacketMeter pulls_;
    bool primed_ = false;
    std::atomic<uint64_t> gaps_{0};
};

}  // namespace jamzero::desktop
