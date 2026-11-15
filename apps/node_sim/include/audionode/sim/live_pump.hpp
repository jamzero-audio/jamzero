#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "audionode/desktop/live_audio.hpp"
#include "audionode/sim/simulator.hpp"

namespace audionode::sim {

// Timing of the render callbacks, measured on the wall clock
struct LivePumpStats {
    uint64_t callbacks = 0;
    uint64_t lateCallbacks = 0;  // callbacks that took longer than the audio they produced
    double meanMicros = 0.0;
    double worstMicros = 0.0;
    uint64_t starvedFrames = 0;  // frames the device asked for that the node did not produce
};

// Runs one node of a Simulator from a real audio clock. The device output callback calls render(): it advances the
// simulation by exactly the blocks that callback needs and returns them, so the node adds no buffering beyond the device's own.
// The input is the device capture (LiveInput) or, without it, the scenario's capture.
class LivePump {
public:
    // Hooks the node's audio in: call before Simulator::build()
    LivePump(Simulator& simulator, std::string node, bool liveInput, uint32_t marginFrames);

    // Device capture thread: interleaved frames (only with liveInput)
    void pushInput(const float* interleaved, uint32_t frames, uint32_t deviceChannels, uint32_t firstChannel) noexcept;

    // Device output thread: fills `frames` stereo frames, interleaved
    void render(float* interleaved, uint32_t frames) noexcept;

    // Service thread of the node (card player, tuner); call from its own thread every few ms (the simulator no longer does it per block)
    void service() { simulator_.service(node_); }

    // Forgets the audio produced and the counters, e.g. after warming the simulation up before the device starts
    void resetCounters();

    bool hasLiveInput() const { return input_ != nullptr; }
    uint32_t inputChannels() const { return inputChannels_; }
    uint32_t blockFrames() const { return blockFrames_; }
    uint32_t sampleRate() const { return sampleRate_; }
    desktop::LiveInputStats inputStats() const { return input_ ? input_->stats() : desktop::LiveInputStats{}; }
    uint32_t inputPrefillFrames() const { return input_ ? input_->prefillFrames() : 0; }
    LivePumpStats stats() const;
    // Peaks (linear) since the last call: the device capture and what was sent to the device output
    float takeInputPeak() { return input_ ? input_->takePeak() : 0.0f; }
    float takeOutputPeak() { return outputPeak_.exchange(0.0f, std::memory_order_relaxed); }

private:
    Simulator& simulator_;
    std::string node_;
    uint32_t blockFrames_;
    uint32_t sampleRate_;
    uint32_t inputChannels_ = 1;
    std::unique_ptr<desktop::LiveInput> input_;
    desktop::LiveOutput output_;
    std::atomic<uint64_t> callbacks_{0};
    std::atomic<uint64_t> late_{0};
    std::atomic<uint64_t> totalNs_{0};
    std::atomic<uint64_t> worstNs_{0};
    std::atomic<uint64_t> starved_{0};
    std::atomic<float> outputPeak_{0.0f};
};

}  // namespace audionode::sim
