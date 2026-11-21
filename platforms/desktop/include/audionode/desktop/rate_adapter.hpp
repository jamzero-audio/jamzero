#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

#include "audionode/dsp/rate_converter.hpp"

namespace audionode::desktop {

// Puts a node that runs at its own rate (48 kHz) behind a duplex device at another rate (44.1, 88.2, 96, 176.4, 192 kHz...).
// The capture is converted to the node rate, the inner callback (the DuplexBridge and the node) runs on as many node frames as
// that gave, and its stereo output is converted back into a small FIFO that the device drains. The two directions share the
// device clock, so the FIFO only absorbs the rounding of the two converters (a few frames, primed with silence at start).
// prepare() allocates (control thread); process() is real-time safe.
class RateAdapter {
public:
    // Device frames converted per step; a longer device buffer is cut into steps
    static constexpr uint32_t kMaxStep = 2048;
    // Silence the output FIFO starts with: covers the rounding of the two converters
    static constexpr uint32_t kPrimeFrames = 4;

    // False when the rates are not supported by the converter
    bool prepare(uint32_t deviceRate, uint32_t nodeRate, uint32_t inputChannels) {
        inputChannels_ = std::max(inputChannels, 1u);
        if (!capture_.prepare(deviceRate, nodeRate, inputChannels_) || !playback_.prepare(nodeRate, deviceRate, 2)) return false;
        const size_t nodeMax = capture_.maxOutFrames(kMaxStep);
        captureIn_.assign(inputChannels_, std::vector<float>(kMaxStep));
        captureOut_.assign(inputChannels_, std::vector<float>(nodeMax));
        nodeIn_.assign(nodeMax * inputChannels_, 0.0f);
        nodeOut_.assign(nodeMax * 2, 0.0f);
        playIn_.assign(2, std::vector<float>(nodeMax));
        playOut_.assign(2, std::vector<float>(playback_.maxOutFrames(nodeMax)));
        fifo_.assign((playback_.maxOutFrames(nodeMax) + kMaxStep + kPrimeFrames) * 2 * 2, 0.0f);
        reset();
        return true;
    }

    // Silence again, as after prepare()
    void reset() {
        capture_.reset();
        playback_.reset();
        std::fill(fifo_.begin(), fifo_.end(), 0.0f);
        fifoFrames_ = kPrimeFrames;
        starved_ = 0;
    }

    bool active() const { return !capture_.bypass(); }
    // Delay the conversion adds to the round trip, in seconds (both filters and the primed FIFO)
    double latencySeconds() const {
        return capture_.latencySeconds() + playback_.latencySeconds() + static_cast<double>(kPrimeFrames) / capture_.inRate();
    }
    uint64_t starvedFrames() const { return starved_; }

    // Device callback: `in` has `deviceChannels` interleaved channels (null = silence), `out` gets `frames` interleaved stereo frames.
    // `inner(nodeIn, inputChannels, nodeOut, nodeFrames)` processes node-rate frames: interleaved capture in, interleaved stereo out.
    template <class Inner>
    void process(const float* in, uint32_t deviceChannels, uint32_t firstChannel, float* out, uint32_t frames, Inner&& inner) noexcept {
        for (uint32_t done = 0; done < frames;) {
            const uint32_t n = std::min(kMaxStep, frames - done);
            step(in ? in + static_cast<size_t>(done) * deviceChannels : nullptr, deviceChannels, firstChannel, n, inner);
            drain(out + static_cast<size_t>(done) * 2, n);
            done += n;
        }
    }

private:
    template <class Inner>
    void step(const float* in, uint32_t deviceChannels, uint32_t firstChannel, uint32_t frames, Inner& inner) noexcept {
        // Capture: the node's channels, de-interleaved, converted to the node rate
        float* captureIn[8];
        float* captureOut[8];
        const uint32_t channels = std::min<uint32_t>(inputChannels_, 8);
        for (uint32_t c = 0; c < channels; ++c) {
            float* dst = captureIn_[c].data();
            if (in && deviceChannels > 0) {
                const uint32_t src = std::min(firstChannel + c, deviceChannels - 1);
                for (uint32_t i = 0; i < frames; ++i) dst[i] = in[static_cast<size_t>(i) * deviceChannels + src];
            } else {
                std::fill(dst, dst + frames, 0.0f);
            }
            captureIn[c] = dst;
            captureOut[c] = captureOut_[c].data();
        }
        const size_t nodeFrames = capture_.process(captureIn, frames, captureOut);
        for (size_t i = 0; i < nodeFrames; ++i) {
            for (uint32_t c = 0; c < channels; ++c) nodeIn_[i * channels + c] = captureOut[c][i];
        }

        // The node, on exactly that many frames
        if (nodeFrames > 0) inner(nodeIn_.data(), channels, nodeOut_.data(), static_cast<uint32_t>(nodeFrames));

        // Playback: back to the device rate, into the FIFO
        float* playIn[2] = {playIn_[0].data(), playIn_[1].data()};
        float* playOut[2] = {playOut_[0].data(), playOut_[1].data()};
        for (size_t i = 0; i < nodeFrames; ++i) {
            playIn[0][i] = nodeOut_[i * 2];
            playIn[1][i] = nodeOut_[i * 2 + 1];
        }
        const size_t deviceFrames = playback_.process(playIn, nodeFrames, playOut);
        const size_t room = fifo_.size() / 2 - fifoFrames_;
        const size_t push = std::min(deviceFrames, room);
        for (size_t i = 0; i < push; ++i) {
            fifo_[(fifoFrames_ + i) * 2] = playOut[0][i];
            fifo_[(fifoFrames_ + i) * 2 + 1] = playOut[1][i];
        }
        fifoFrames_ += push;
    }

    // Plays `frames` from the FIFO; what it lacks is silence
    void drain(float* out, uint32_t frames) noexcept {
        const size_t take = std::min<size_t>(frames, fifoFrames_);
        std::copy(fifo_.begin(), fifo_.begin() + static_cast<std::ptrdiff_t>(take * 2), out);
        std::fill(out + take * 2, out + static_cast<size_t>(frames) * 2, 0.0f);
        starved_ += frames - take;
        std::copy(fifo_.begin() + static_cast<std::ptrdiff_t>(take * 2), fifo_.begin() + static_cast<std::ptrdiff_t>(fifoFrames_ * 2), fifo_.begin());
        fifoFrames_ -= take;
    }

    uint32_t inputChannels_ = 1;
    dsp::RateConverter capture_;
    dsp::RateConverter playback_;
    std::vector<std::vector<float>> captureIn_, captureOut_, playIn_, playOut_;
    std::vector<float> nodeIn_, nodeOut_;
    std::vector<float> fifo_;  // interleaved stereo at the device rate
    size_t fifoFrames_ = 0;
    uint64_t starved_ = 0;
};

}  // namespace audionode::desktop
