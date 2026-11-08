#include "audionode/dsp/convolver.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace audionode::dsp {

namespace {

constexpr uint32_t kMinPartition = 16;
constexpr uint32_t kMaxPartition = 256;
constexpr uint32_t kFallbackPartition = 64;
constexpr uint32_t kMaxTailPartition = 1024;
constexpr uint32_t kTailRatio = 8;  // tail partition = 8 head partitions, capped

uint32_t largestPowerOfTwoDivisor(uint32_t v) { return v & (~v + 1u); }

uint32_t ceilPow2(uint32_t v) {
    uint32_t p = 1;
    while (p < v) p <<= 1;
    return p;
}

uint32_t tailPartitionFor(uint32_t head) { return std::min(kTailRatio * head, kMaxTailPartition); }

uint32_t ceilDiv(size_t a, uint32_t b) { return static_cast<uint32_t>((a + b - 1) / b); }

}  // namespace

// Immutable prepared impulse response, shared read-only with the audio thread
struct Convolver::Kernel {
    uint32_t partition = 0;
    uint32_t length = 0;
    uint32_t headPartitions = 0;  // FFT mode: first-stage partitions
    uint32_t tailPartitions = 0;  // FFT mode: second-stage partitions (taps beyond 2T)
    bool direct = false;
    std::vector<float> taps;      // direct mode
    AlignedFloats spectra;        // first stage: headPartitions * 2P floats
    AlignedFloats tailSpectra;    // second stage: tailPartitions * 2T floats
};

struct Convolver::Channel {
    AlignedFloats frame;         // [previous partition | newest partition] time-domain input
    AlignedFloats fdl;           // first-stage frequency-domain delay line, newest at `head`
    std::vector<float> direct;   // [directMaxTaps - 1 history | partition new samples]
    std::vector<float> fifo;     // output ring
    uint32_t head = 0;
    uint32_t readPos = 0;
    uint32_t writePos = 0;

    AlignedFloats tailFrame;     // [previous tail block | newest tail block]
    AlignedFloats tailFdl;       // second-stage delay line, newest at `tailHead`
    AlignedFloats tailAcc;       // second-stage spectral accumulator, kept across the blocks of one tail step
    std::vector<float> tailCurrent;  // second-stage output being consumed
    std::vector<float> tailPending;  // second-stage output being prepared
    uint32_t tailHead = 0;
};

Convolver::Convolver(const ConvolverConfig& config) : config_(config) {
    config_.maxChannels = std::clamp<uint32_t>(config_.maxChannels, 1, kMaxChannels);
    config_.directMaxTaps = std::max<uint32_t>(config_.directMaxTaps, 1);
}

void Convolver::reclaim() { handoff_.reclaim(); }

Convolver::~Convolver() {
    delete active_;
    handoff_.reclaim();
}

void Convolver::prepare(uint32_t sampleRate, uint32_t maxBlockSize) {
    delete active_;
    active_ = nullptr;
    activeLength_.store(0, std::memory_order_relaxed);
    queuedLength_.store(0, std::memory_order_relaxed);
    handoff_.reclaim();

    sampleRate_ = sampleRate;
    const uint32_t divisor = std::min(largestPowerOfTwoDivisor(std::max<uint32_t>(maxBlockSize, 1)), kMaxPartition);
    if (divisor >= kMinPartition) {
        partition_ = divisor;
        latency_ = 0;
    } else {
        partition_ = kFallbackPartition;
        latency_ = kFallbackPartition;
    }
    maxBlock_ = std::max<uint32_t>(maxBlockSize, 1);

    const size_t n = 2u * partition_;
    fft_ = std::make_unique<RealFft>(n);

    // The second stage only exists when the longest accepted IR exceeds the first stage (2T taps)
    const uint32_t t = tailPartitionFor(partition_);
    const bool tail = config_.maxImpulseLength > 2u * t;
    if (tail) {
        tailPartition_ = t;
        tailSteps_ = t / partition_;
        maxHeadPartitions_ = 2u * t / partition_;
        maxTailPartitions_ = ceilDiv(config_.maxImpulseLength - 2u * t, t);
        tailFft_ = std::make_unique<RealFft>(2u * t);
        tailWork_.resize(2u * t);
        tailTime_.resize(2u * t);
    } else {
        tailPartition_ = 0;
        tailSteps_ = 1;
        maxHeadPartitions_ = std::max<uint32_t>(ceilDiv(config_.maxImpulseLength, partition_), 1);
        maxTailPartitions_ = 0;
        tailFft_.reset();
        tailWork_.resize(0);
        tailTime_.resize(0);
    }
    fifoCapacity_ = ceilPow2(maxBlock_ + 3u * partition_);
    channelsAllocated_ = config_.maxChannels;

    work_.resize(n);
    acc_.resize(n);
    timeOut_.resize(n);
    wetOld_.assign(partition_, 0.0f);
    wetNew_.assign(partition_, 0.0f);

    channels_.clear();
    for (uint32_t c = 0; c < channelsAllocated_; ++c) {
        auto ch = std::make_unique<Channel>();
        ch->frame.resize(n);
        ch->fdl.resize(static_cast<size_t>(maxHeadPartitions_) * n);
        ch->direct.assign(config_.directMaxTaps - 1 + partition_, 0.0f);
        ch->fifo.assign(fifoCapacity_, 0.0f);
        if (tail) {
            ch->tailFrame.resize(2u * t);
            ch->tailFdl.resize(static_cast<size_t>(maxTailPartitions_) * 2u * t);
            ch->tailAcc.resize(2u * t);
            ch->tailCurrent.assign(t, 0.0f);
            ch->tailPending.assign(t, 0.0f);
        }
        channels_.push_back(std::move(ch));
    }
    reset();
}

void Convolver::reset() noexcept {
    fill_ = 0;
    sub_ = 0;
    fifoAvailable_ = latency_;
    for (auto& ch : channels_) {
        std::fill(ch->frame.data(), ch->frame.data() + ch->frame.size(), 0.0f);
        std::fill(ch->fdl.data(), ch->fdl.data() + ch->fdl.size(), 0.0f);
        std::fill(ch->direct.begin(), ch->direct.end(), 0.0f);
        std::fill(ch->fifo.begin(), ch->fifo.end(), 0.0f);
        ch->head = 0;
        ch->readPos = 0;
        ch->writePos = latency_;

        std::fill(ch->tailFrame.data(), ch->tailFrame.data() + ch->tailFrame.size(), 0.0f);
        std::fill(ch->tailFdl.data(), ch->tailFdl.data() + ch->tailFdl.size(), 0.0f);
        std::fill(ch->tailAcc.data(), ch->tailAcc.data() + ch->tailAcc.size(), 0.0f);
        std::fill(ch->tailCurrent.begin(), ch->tailCurrent.end(), 0.0f);
        std::fill(ch->tailPending.begin(), ch->tailPending.end(), 0.0f);
        ch->tailHead = 0;
    }
}

bool Convolver::setImpulseResponse(const float* ir, size_t length, uint32_t irSampleRate, std::string* error,
                                   bool normalize) {
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    if (!fft_) return fail("convolver is not prepared");
    if (ir == nullptr || length == 0) return fail("empty impulse response");
    if (length > config_.maxImpulseLength) return fail("impulse response is longer than the configured maximum");
    if (irSampleRate != sampleRate_) return fail("impulse response sample rate differs from the processing rate");

    double energy = 0.0;
    for (size_t i = 0; i < length; ++i) {
        if (!std::isfinite(ir[i])) return fail("impulse response contains non-finite samples");
        energy += static_cast<double>(ir[i]) * ir[i];
    }
    float scale = 1.0f;
    if (normalize) {
        if (energy <= 0.0) return fail("cannot normalize a silent impulse response");
        scale = static_cast<float>(1.0 / std::sqrt(energy));
    }

    auto kernel = std::make_unique<Kernel>();
    kernel->partition = partition_;
    kernel->length = static_cast<uint32_t>(length);
    kernel->direct = length <= config_.directMaxTaps;
    if (kernel->direct) {
        kernel->taps.resize(length);
        for (size_t i = 0; i < length; ++i) kernel->taps[i] = ir[i] * scale;
    } else {
        const size_t n = 2u * partition_;
        const size_t headTaps = tailPartition_ != 0 ? std::min<size_t>(length, 2u * tailPartition_) : length;
        kernel->headPartitions = ceilDiv(headTaps, partition_);
        kernel->spectra.resize(static_cast<size_t>(kernel->headPartitions) * n);
        AlignedFloats block(n), work(n);
        for (uint32_t j = 0; j < kernel->headPartitions; ++j) {
            std::fill(block.data(), block.data() + n, 0.0f);
            const size_t begin = static_cast<size_t>(j) * partition_;
            const size_t count = std::min<size_t>(partition_, headTaps - begin);
            for (size_t i = 0; i < count; ++i) block[i] = ir[begin + i] * scale;
            fft_->forward(block.data(), kernel->spectra.data() + static_cast<size_t>(j) * n, work.data());
        }

        if (length > headTaps) {
            const uint32_t t = tailPartition_;
            const size_t nt = 2u * t;
            kernel->tailPartitions = ceilDiv(length - headTaps, t);
            kernel->tailSpectra.resize(static_cast<size_t>(kernel->tailPartitions) * nt);
            AlignedFloats tblock(nt), twork(nt);
            for (uint32_t j = 0; j < kernel->tailPartitions; ++j) {
                std::fill(tblock.data(), tblock.data() + nt, 0.0f);
                const size_t begin = headTaps + static_cast<size_t>(j) * t;
                const size_t count = std::min<size_t>(t, length - begin);
                for (size_t i = 0; i < count; ++i) tblock[i] = ir[begin + i] * scale;
                tailFft_->forward(tblock.data(), kernel->tailSpectra.data() + static_cast<size_t>(j) * nt, twork.data());
            }
        }
    }
    if (!handoff_.publish(std::move(kernel))) return fail("too many pending impulse responses");
    queuedLength_.store(static_cast<uint32_t>(length), std::memory_order_relaxed);
    return true;
}

void Convolver::wetOutput(Channel& ch, const Kernel& kernel, float* out) noexcept {
    const uint32_t p = partition_;
    if (kernel.direct) {
        const float* x = ch.direct.data() + (config_.directMaxTaps - 1);
        const uint32_t taps = kernel.length;
        for (uint32_t n = 0; n < p; ++n) {
            float sum = 0.0f;
            for (uint32_t t = 0; t < taps; ++t) sum += kernel.taps[t] * x[static_cast<int64_t>(n) - t];
            out[n] = sum;
        }
        return;
    }

    const size_t n2 = 2u * p;
    std::fill(acc_.data(), acc_.data() + n2, 0.0f);
    for (uint32_t j = 0; j < kernel.headPartitions; ++j) {
        const uint32_t slot = (ch.head + j) % maxHeadPartitions_;
        fft_->multiplyAccumulate(ch.fdl.data() + static_cast<size_t>(slot) * n2,
                                 kernel.spectra.data() + static_cast<size_t>(j) * n2, acc_.data());
    }
    fft_->inverse(acc_.data(), timeOut_.data(), work_.data());
    // Overlap-save: only the last partition of the circular result is free of wrap-around
    std::memcpy(out, timeOut_.data() + p, p * sizeof(float));
}

// One slice of second-stage work for the current head partition (index sub_ within the tail block).
// Slices 0..S-3 multiply-accumulate a share of the partitions, S-2 inverts the result, S-1 transforms the new input.
void Convolver::tailStep(Channel& ch, const Kernel* kernel) noexcept {
    const uint32_t t = tailPartition_;
    const size_t nt = 2u * t;
    const uint32_t steps = tailSteps_;
    const uint32_t partsTotal = kernel != nullptr ? kernel->tailPartitions : 0;

    if (sub_ + 2 < steps) {
        if (partsTotal == 0) return;
        if (sub_ == 0) std::fill(ch.tailAcc.data(), ch.tailAcc.data() + nt, 0.0f);
        const uint32_t slices = steps - 2;
        const uint32_t lo = static_cast<uint32_t>(static_cast<uint64_t>(sub_) * partsTotal / slices);
        const uint32_t hi = static_cast<uint32_t>(static_cast<uint64_t>(sub_ + 1) * partsTotal / slices);
        for (uint32_t j = lo; j < hi; ++j) {
            const uint32_t slot = (ch.tailHead + j) % maxTailPartitions_;
            tailFft_->multiplyAccumulate(ch.tailFdl.data() + static_cast<size_t>(slot) * nt,
                                         kernel->tailSpectra.data() + static_cast<size_t>(j) * nt, ch.tailAcc.data());
        }
    } else if (sub_ + 2 == steps) {
        if (partsTotal == 0) {
            std::fill(ch.tailPending.begin(), ch.tailPending.end(), 0.0f);
        } else {
            tailFft_->inverse(ch.tailAcc.data(), tailTime_.data(), tailWork_.data());
            std::memcpy(ch.tailPending.data(), tailTime_.data() + t, t * sizeof(float));
        }
    } else {
        ch.tailHead = (ch.tailHead + maxTailPartitions_ - 1) % maxTailPartitions_;
        tailFft_->forward(ch.tailFrame.data(), ch.tailFdl.data() + static_cast<size_t>(ch.tailHead) * nt, tailWork_.data());
        std::memcpy(ch.tailFrame.data(), ch.tailFrame.data() + t, t * sizeof(float));
    }
}

void Convolver::runPartitionAll() noexcept {
    const uint32_t p = partition_;
    const size_t n2 = 2u * p;
    const uint32_t mask = fifoCapacity_ - 1;
    const bool tail = tailPartition_ != 0;

    // A new IR is adopted at the start of a tail block so the second stage never mixes two responses
    Kernel* incoming = nullptr;
    if (sub_ == 0) {
        incoming = handoff_.takeNewest();
        if (incoming != nullptr && incoming->partition != p) {
            handoff_.retire(incoming);
            incoming = nullptr;
        }
    }
    const Kernel* tailKernel = incoming != nullptr ? incoming : active_;

    for (uint32_t c = 0; c < channelsAllocated_; ++c) {
        Channel& ch = *channels_[c];
        ch.head = (ch.head + maxHeadPartitions_ - 1) % maxHeadPartitions_;
        fft_->forward(ch.frame.data(), ch.fdl.data() + static_cast<size_t>(ch.head) * n2, work_.data());

        const float* dry = ch.frame.data() + p;
        float* result = wetNew_.data();
        if (incoming != nullptr) {
            if (active_ != nullptr) {
                wetOutput(ch, *active_, wetOld_.data());
            } else {
                std::memcpy(wetOld_.data(), dry, p * sizeof(float));
            }
            wetOutput(ch, *incoming, result);
            // Linear crossfade over the partition hides the switch
            for (uint32_t i = 0; i < p; ++i) {
                const float f = static_cast<float>(i + 1) / static_cast<float>(p);
                result[i] = wetOld_[i] * (1.0f - f) + result[i] * f;
            }
        } else if (active_ != nullptr) {
            wetOutput(ch, *active_, result);
        } else {
            std::memcpy(result, dry, p * sizeof(float));
        }

        if (tail) {
            const float* late = ch.tailCurrent.data() + static_cast<size_t>(sub_) * p;
            for (uint32_t i = 0; i < p; ++i) result[i] += late[i];
            tailStep(ch, tailKernel);
        }

        for (uint32_t i = 0; i < p; ++i) ch.fifo[(ch.writePos + i) & mask] = result[i];
        ch.writePos = (ch.writePos + p) & mask;

        // Slide the time-domain state forward by one partition
        std::memcpy(ch.frame.data(), ch.frame.data() + p, p * sizeof(float));
        std::memmove(ch.direct.data(), ch.direct.data() + p, (config_.directMaxTaps - 1) * sizeof(float));
    }

    if (incoming != nullptr) {
        handoff_.retire(active_);
        active_ = incoming;
        activeLength_.store(incoming->length, std::memory_order_relaxed);
    }

    if (tail) {
        if (++sub_ == tailSteps_) {
            sub_ = 0;
            for (uint32_t c = 0; c < channelsAllocated_; ++c) std::swap(channels_[c]->tailCurrent, channels_[c]->tailPending);
        }
    }
    fifoAvailable_ += p;
    fill_ = 0;
}

void Convolver::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t outChannels = output.channelCount;
    if (!fft_ || input.channelCount == 0 || outChannels == 0) {
        // Not prepared: behave as a wire (silence without input)
        for (uint32_t c = 0; c < outChannels; ++c) {
            if (input.channelCount == 0) {
                std::memset(output.channels[c], 0, frames * sizeof(float));
                continue;
            }
            const float* src = input.channels[std::min(c, input.channelCount - 1)];
            if (src != output.channels[c]) std::memmove(output.channels[c], src, frames * sizeof(float));
        }
        return;
    }

    const uint32_t chans = std::min({input.channelCount, outChannels, channelsAllocated_});
    const uint32_t p = partition_;
    const uint32_t directHistory = config_.directMaxTaps - 1;
    const uint32_t count = std::min(frames, maxBlock_);
    const bool tail = tailPartition_ != 0;

    // Push phase: every input sample is copied before any output is written, so in-place use is safe
    uint32_t pos = 0;
    while (pos < count) {
        const uint32_t take = std::min(p - fill_, count - pos);
        const size_t tailOffset = static_cast<size_t>(tailPartition_) + static_cast<size_t>(sub_) * p + fill_;
        for (uint32_t c = 0; c < chans; ++c) {
            Channel& ch = *channels_[c];
            std::memcpy(ch.frame.data() + p + fill_, input.channels[c] + pos, take * sizeof(float));
            std::memcpy(ch.direct.data() + directHistory + fill_, input.channels[c] + pos, take * sizeof(float));
            if (tail) std::memcpy(ch.tailFrame.data() + tailOffset, input.channels[c] + pos, take * sizeof(float));
        }
        // Unused channels still advance with silence so all partitions stay aligned
        for (uint32_t c = chans; c < channelsAllocated_; ++c) {
            Channel& ch = *channels_[c];
            std::memset(ch.frame.data() + p + fill_, 0, take * sizeof(float));
            std::memset(ch.direct.data() + directHistory + fill_, 0, take * sizeof(float));
            if (tail) std::memset(ch.tailFrame.data() + tailOffset, 0, take * sizeof(float));
        }
        fill_ += take;
        pos += take;
        if (fill_ == p) runPartitionAll();
    }

    // Pop phase
    const uint32_t mask = fifoCapacity_ - 1;
    const uint32_t available = std::min(count, fifoAvailable_);
    for (uint32_t c = 0; c < chans; ++c) {
        Channel& ch = *channels_[c];
        float* dst = output.channels[c];
        for (uint32_t i = 0; i < available; ++i) dst[i] = ch.fifo[(ch.readPos + i) & mask];
        for (uint32_t i = available; i < count; ++i) dst[i] = 0.0f;
        ch.readPos = (ch.readPos + available) & mask;
    }
    for (uint32_t c = chans; c < channelsAllocated_; ++c) {
        Channel& ch = *channels_[c];
        ch.readPos = (ch.readPos + available) & mask;
    }
    fifoAvailable_ -= available;
    if (available < count) underflows_.fetch_add(count - available, std::memory_order_relaxed);

    // Extra output channels repeat the last processed one
    for (uint32_t c = chans; c < outChannels; ++c) {
        std::memcpy(output.channels[c], output.channels[chans - 1], count * sizeof(float));
    }
}

uint64_t Convolver::memoryBytes() const noexcept {
    uint64_t bytes = (work_.size() + acc_.size() + timeOut_.size() + tailWork_.size() + tailTime_.size() +
                      wetOld_.size() + wetNew_.size()) *
                     sizeof(float);
    for (const auto& ch : channels_) {
        bytes += (ch->frame.size() + ch->fdl.size() + ch->direct.size() + ch->fifo.size() + ch->tailFrame.size() +
                  ch->tailFdl.size() + ch->tailAcc.size() + ch->tailCurrent.size() + ch->tailPending.size()) *
                 sizeof(float);
    }
    return bytes;
}

CostEstimate estimateConvolverCost(uint32_t partition, uint32_t irLength, uint32_t channels, uint32_t directMaxTaps) {
    CostEstimate c;
    c.name = "cabinet_ir_convolver";
    if (partition == 0 || irLength == 0 || channels == 0) return c;

    // Real FFT of size n through a half-size complex FFT: (n/4) * log2(n/2) butterflies of 4 MAC + 2 add, plus post-processing
    struct Fft {
        double macs, other;
    };
    const auto fftCost = [](double n) {
        const double butterflies = (n / 4.0) * std::log2(n / 2.0);
        return Fft{butterflies * 4.0 + n, butterflies * 2.0};
    };

    const double p = partition;
    const double n = 2.0 * partition;
    const Fft head = fftCost(n);
    const bool direct = irLength <= directMaxTaps;
    const uint32_t t = tailPartitionFor(partition);
    const bool twoStage = !direct && irLength > 2u * t;
    const double headTaps = twoStage ? 2.0 * t : static_cast<double>(irLength);
    const double headParts = std::ceil(headTaps / p);

    double macsPerSample = head.macs / p;  // the forward transform runs in every mode to keep the delay line current
    double otherPerSample = head.other / p;
    if (direct) {
        macsPerSample += static_cast<double>(irLength);
    } else {
        // Complex multiply-accumulate of n/2 bins per partition plus the inverse transform, per head partition
        macsPerSample += (headParts * 2.0 * n + head.macs) / p;
        otherPerSample += head.other / p;
    }

    double tailParts = 0.0;
    if (twoStage) {
        const double tn = 2.0 * t;
        const Fft tail = fftCost(tn);
        tailParts = std::ceil((static_cast<double>(irLength) - headTaps) / t);
        macsPerSample += (tailParts * 2.0 * tn + 2.0 * tail.macs) / t;
        otherPerSample += 2.0 * tail.other / t;
    }
    c.macsPerSample = macsPerSample * channels;
    c.otherOpsPerSample = otherPerSample * channels;

    const uint64_t floatBytes = sizeof(float);
    if (direct) {
        c.modelBytes = irLength * floatBytes;
        c.stateBytes = static_cast<uint64_t>(channels) * (directMaxTaps - 1 + partition) * floatBytes;
    } else {
        c.modelBytes = static_cast<uint64_t>(headParts * n + tailParts * 2.0 * t) * floatBytes;
        c.stateBytes = static_cast<uint64_t>(channels) * static_cast<uint64_t>(headParts * n + tailParts * 2.0 * t) * floatBytes;
    }
    c.scratchBytes = static_cast<uint64_t>(4.0 * n + static_cast<double>(channels) * 3.0 * n +
                                           (twoStage ? 2.0 * t * (2.0 + 2.0 * channels) : 0.0)) *
                     floatBytes;
    return c;
}

CostEstimate Convolver::estimateCost() const {
    CostEstimate c = estimateConvolverCost(partition_, queuedLength_.load(std::memory_order_relaxed), channelsAllocated_, config_.directMaxTaps);
    c.latencySamples = latency_;
    return c;
}

}  // namespace audionode::dsp
