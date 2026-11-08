#include "audionode/device/i2s_audio_device.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace audionode::device {

namespace {
constexpr float kFullScale24 = 8388607.0f;  // 2^23 - 1
constexpr float kInvFullScale32 = 1.0f / 2147483648.0f;
}  // namespace

I2sAudioDevice::I2sAudioDevice(II2sPort& port, uint32_t maxBlockFrames)
    : port_(port), rx_(static_cast<size_t>(maxBlockFrames) * kI2sChannels), tx_(static_cast<size_t>(maxBlockFrames) * kI2sChannels) {}

void I2sAudioDevice::Input::read(AudioBlock& out) noexcept {
    I2sAudioDevice& d = d_;
    const uint32_t frames = std::min<uint32_t>(out.frames, static_cast<uint32_t>(d.rx_.size() / kI2sChannels));
    const bool ok = d.port_.read(d.rx_.data(), frames);
    if (!ok) ++d.stats_.readFailures;
    for (uint32_t c = 0; c < out.channelCount; ++c) {
        float* dst = out.channels[c];
        if (!ok || c >= kI2sChannels) {
            std::memset(dst, 0, out.frames * sizeof(float));
            continue;
        }
        for (uint32_t i = 0; i < frames; ++i) dst[i] = static_cast<float>(d.rx_[i * kI2sChannels + c]) * kInvFullScale32;
        if (frames < out.frames) std::memset(dst + frames, 0, (out.frames - frames) * sizeof(float));
    }
}

void I2sAudioDevice::Output::write(const ConstAudioBlock& in) noexcept {
    I2sAudioDevice& d = d_;
    const uint32_t frames = std::min<uint32_t>(in.frames, static_cast<uint32_t>(d.tx_.size() / kI2sChannels));
    for (uint32_t c = 0; c < kI2sChannels; ++c) {
        // A mono block feeds both channels
        const float* src = in.channelCount == 0 ? nullptr : in.channels[std::min(c, in.channelCount - 1)];
        for (uint32_t i = 0; i < frames; ++i) {
            float x = src ? src[i] : 0.0f;
            if (!(x <= 1.0f)) {  // also catches NaN
                x = x > 1.0f ? 1.0f : 0.0f;
                ++d.stats_.clippedSamples;
            } else if (x < -1.0f) {
                x = -1.0f;
                ++d.stats_.clippedSamples;
            }
            // 24-bit sample in the upper bits of the 32-bit slot
            d.tx_[i * kI2sChannels + c] = static_cast<int32_t>(std::lrintf(x * kFullScale24)) * 256;
        }
    }
    if (!d.port_.write(d.tx_.data(), frames)) ++d.stats_.writeFailures;
}

}  // namespace audionode::device
