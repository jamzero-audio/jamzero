#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "jamzero/audio_block.hpp"
#include "jamzero/audio_processor.hpp"
#include "jamzero/audiobus/routing.hpp"
#include "jamzero/dsp/limiter.hpp"
#include "jamzero/dsp/smoothed_value.hpp"

namespace jamzero::audiobus {

struct InputStats {
    uint64_t blocksMixed = 0;
    uint64_t blocksMissed = 0;  // blocks absent after the input had been present
    float peak = 0.0f;          // peak of the last processed block (pre-fader)
};

// Real-time mixer: independent inputs, per-input processing and gain, stereo master with safety limiter.
// configure() allocates; everything else called from the audio thread never allocates or blocks.
class AudioBus {
public:
    AudioBus();
    ~AudioBus();

    AudioBus(const AudioBus&) = delete;
    AudioBus& operator=(const AudioBus&) = delete;

    // Validates the spec and allocates all buffers (not real-time safe, call while stopped)
    bool configure(const RoutingSpec& spec, uint32_t sampleRate, uint32_t maxBlockFrames,
                   std::string* error = nullptr, const RoutingLimits& limits = {});

    bool hasInput(StreamId id) const noexcept;
    size_t inputCount() const noexcept { return inputs_.size(); }
    uint32_t sampleRate() const noexcept { return sampleRate_; }
    uint32_t maxBlockFrames() const noexcept { return maxBlock_; }

    // --- Audio thread (real-time safe) ---

    // Hands the bus the audio of one input for the coming process() call; false if unknown/mismatched
    bool submitInput(StreamId id, const ConstAudioBlock& block) noexcept;

    // Mixes all inputs into a stereo master block; out.frames selects the block size
    void process(AudioBlock& out) noexcept;

    // Processed (post-chain, pre-fader) audio of an input submitted in the last block, for network sending
    bool processedInput(StreamId id, ConstAudioBlock& out) const noexcept;
    // Fader gain (linear, mute included, mean of the two sides) an input reached at the end of the last block; audio thread
    bool inputFaderGain(StreamId id, float& gain) const noexcept;

    // --- Control threads (thread-safe, smoothed in the audio thread) ---

    bool setInputGainDb(StreamId id, float db) noexcept;
    bool setInputMuted(StreamId id, bool muted) noexcept;
    bool setInputPan(StreamId id, float pan) noexcept;
    bool setInputMonitor(StreamId id, bool monitor) noexcept;
    void setMasterGainDb(float db) noexcept;
    void setMasterMuted(bool muted) noexcept;

    // Installs a processor chain on a local input; the caller keeps ownership and must keep both the
    // new and the previous processor alive until the audio thread has finished the current block.
    // Network inputs are rejected: guitar DSP is never applied to unrelated network streams.
    bool swapInputProcessor(StreamId id, AudioProcessor* processor, AudioProcessor** previous = nullptr) noexcept;

    // --- Metering ---

    InputStats inputStats(StreamId id) const noexcept;
    float masterPeak() const noexcept { return masterPeak_.load(std::memory_order_relaxed); }
    float limiterMinGain() const noexcept { return limiter_.lastMinGain(); }
    uint64_t blocksProcessed() const noexcept { return blocksProcessed_.load(std::memory_order_relaxed); }

private:
    struct Input;

    Input* find(StreamId id) const noexcept;

    std::vector<std::unique_ptr<Input>> inputs_;
    std::vector<float> mixL_;
    std::vector<float> mixR_;
    uint32_t sampleRate_ = 0;
    uint32_t maxBlock_ = 0;

    std::atomic<float> masterGainDb_{0.0f};
    std::atomic<bool> masterMuted_{false};
    dsp::SmoothedValue masterGain_;
    dsp::Limiter limiter_;
    bool limiterEnabled_ = true;
    std::atomic<float> masterPeak_{0.0f};
    std::atomic<uint64_t> blocksProcessed_{0};
};

}  // namespace jamzero::audiobus
