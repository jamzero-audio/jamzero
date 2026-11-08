#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "audionode/audio_processor.hpp"
#include "audionode/cost_model.hpp"
#include "audionode/dsp/fft.hpp"
#include "audionode/handoff.hpp"

namespace audionode::dsp {

struct ConvolverConfig {
    uint32_t maxImpulseLength = 8192;  // longest accepted IR in samples; bounds all memory
    uint32_t maxChannels = 2;          // channels processed with the same IR
    uint32_t directMaxTaps = 128;      // IRs up to this length use a direct FIR instead of FFT partitions
};

// Cabinet IR convolution: direct FIR for short responses, partitioned FFT convolution for long ones.
// Long responses use two stages: the first 2T taps run with block-sized partitions P (zero latency) and the rest
// with partitions of T = min(8P, 1024) whose FFT work is spread over the following blocks, delayed by 2T.
// Impulse responses are prepared on the control thread and swapped in with a one-partition crossfade.
// Without an impulse response the input passes through unchanged.
class Convolver final : public AudioProcessor {
public:
    explicit Convolver(const ConvolverConfig& config = {});
    ~Convolver() override;

    // The partition size is the largest power-of-two divisor of maxBlockSize (16..256), which keeps the
    // latency at zero. If that divisor is below 16, a 64-sample partition is used and the output is delayed by it.
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override;
    uint32_t latencySamples() const noexcept override { return latency_; }

    // Control thread, after prepare(): validates and prepares an IR, then queues it for the audio thread.
    // The IR sample rate must equal the processing rate; `normalize` scales the IR to unit energy.
    bool setImpulseResponse(const float* ir, size_t length, uint32_t irSampleRate, std::string* error = nullptr,
                            bool normalize = false);

    // Control thread: frees replaced impulse responses
    void reclaim();

    // --- Introspection ---
    uint32_t partitionSize() const noexcept { return partition_; }
    // Partition of the second stage; 0 when the configured maximum length fits in the first stage
    uint32_t tailPartitionSize() const noexcept { return tailPartition_; }
    uint32_t sampleRate() const noexcept { return sampleRate_; }
    uint32_t maxImpulseLength() const noexcept { return config_.maxImpulseLength; }
    uint32_t impulseLength() const noexcept { return activeLength_.load(std::memory_order_relaxed); }
    // Output samples that were unavailable because process() used a size the partitioning does not allow
    uint64_t underflows() const noexcept { return underflows_.load(std::memory_order_relaxed); }

    // Working memory (state and scratch) allocated by prepare(); excludes impulse responses
    uint64_t memoryBytes() const noexcept;

    // Operation and memory estimate for the most recently installed impulse response (active or pending)
    CostEstimate estimateCost() const;

    struct Kernel;

private:
    struct Channel;

    void runPartitionAll() noexcept;
    void wetOutput(Channel& ch, const Kernel& kernel, float* out) noexcept;
    void tailStep(Channel& ch, const Kernel* kernel) noexcept;

    ConvolverConfig config_;
    uint32_t sampleRate_ = 0;
    uint32_t partition_ = 0;
    uint32_t maxBlock_ = 0;
    uint32_t latency_ = 0;
    uint32_t maxHeadPartitions_ = 0;
    uint32_t maxTailPartitions_ = 0;
    uint32_t tailPartition_ = 0;
    uint32_t tailSteps_ = 1;  // head partitions per tail partition
    uint32_t sub_ = 0;        // head partitions processed in the current tail block
    uint32_t channelsAllocated_ = 0;
    uint32_t fill_ = 0;
    uint32_t fifoAvailable_ = 0;
    uint32_t fifoCapacity_ = 0;

    std::unique_ptr<RealFft> fft_;
    std::unique_ptr<RealFft> tailFft_;
    std::vector<std::unique_ptr<Channel>> channels_;
    AlignedFloats work_;       // FFT work area
    AlignedFloats acc_;        // spectral accumulator
    AlignedFloats timeOut_;    // inverse transform output
    AlignedFloats tailWork_;   // second-stage FFT work area
    AlignedFloats tailTime_;   // second-stage inverse transform output
    std::vector<float> wetOld_;
    std::vector<float> wetNew_;

    Handoff<Kernel> handoff_;
    Kernel* active_ = nullptr;  // audio thread only
    std::atomic<uint32_t> activeLength_{0};
    std::atomic<uint32_t> queuedLength_{0};  // length of the most recently installed IR, active or pending
    std::atomic<uint64_t> underflows_{0};
};

// Analytical cost of convolving `channels` channels with an IR of `irLength` samples at the given partition size
CostEstimate estimateConvolverCost(uint32_t partition, uint32_t irLength, uint32_t channels, uint32_t directMaxTaps);

}  // namespace audionode::dsp
