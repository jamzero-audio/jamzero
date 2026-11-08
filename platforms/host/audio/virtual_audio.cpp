#include "audionode/host/virtual_audio.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace audionode::host {

namespace {
constexpr double kTwoPi = 6.283185307179586476925286766559;
}

void SilenceInput::read(AudioBlock& out) noexcept {
    for (uint32_t c = 0; c < out.channelCount; ++c) std::memset(out.channels[c], 0, out.frames * sizeof(float));
}

SineInput::SineInput(uint32_t channels, double freqHz, double amplitude, uint32_t sampleRate)
    : channels_(channels), phaseStep_(kTwoPi * freqHz / sampleRate), amplitude_(amplitude) {}

void SineInput::read(AudioBlock& out) noexcept {
    for (uint32_t i = 0; i < out.frames; ++i) {
        const float v = static_cast<float>(amplitude_ * std::sin(phase_));
        phase_ += phaseStep_;
        if (phase_ >= kTwoPi) phase_ -= kTwoPi;
        for (uint32_t c = 0; c < out.channelCount; ++c) out.channels[c][i] = v;
    }
}

ImpulseInput::ImpulseInput(uint32_t channels, uint64_t periodFrames, float amplitude)
    : channels_(channels), period_(periodFrames), amplitude_(amplitude) {}

void ImpulseInput::read(AudioBlock& out) noexcept {
    for (uint32_t i = 0; i < out.frames; ++i, ++position_) {
        const bool hit = period_ == 0 ? position_ == 0 : (position_ % period_) == 0;
        for (uint32_t c = 0; c < out.channelCount; ++c) out.channels[c][i] = hit ? amplitude_ : 0.0f;
    }
}

WavInput::WavInput(testkit::WavData data, uint32_t channels, bool loop)
    : data_(std::move(data)), channels_(channels), loop_(loop) {}

void WavInput::read(AudioBlock& out) noexcept {
    const size_t total = data_.frames();
    const uint32_t sourceChannels = data_.channelCount();
    for (uint32_t i = 0; i < out.frames; ++i) {
        if (position_ >= total) {
            if (loop_ && total > 0) position_ = 0;
        }
        const bool have = position_ < total;
        for (uint32_t c = 0; c < out.channelCount; ++c) {
            // Missing source channels repeat the last one (mono file -> all channels)
            const uint32_t src = std::min(c, sourceChannels - 1);
            out.channels[c][i] = have ? data_.channels[src][position_] : 0.0f;
        }
        if (have) ++position_;
    }
}

CaptureOutput::CaptureOutput(uint32_t channels, size_t maxFrames) : channels_(channels), data_(channels) {
    for (auto& ch : data_) ch.assign(maxFrames, 0.0f);
}

void CaptureOutput::write(const ConstAudioBlock& in) noexcept {
    const size_t capacity = data_.empty() ? 0 : data_[0].size();
    const size_t room = capacity > written_ ? capacity - written_ : 0;
    const size_t n = std::min<size_t>(in.frames, room);
    for (uint32_t c = 0; c < channels_; ++c) {
        const uint32_t src = std::min(c, in.channelCount - 1);
        if (n > 0) std::memcpy(data_[c].data() + written_, in.channels[src], n * sizeof(float));
    }
    written_ += n;
    dropped_ += in.frames - n;
}

testkit::WavData CaptureOutput::toWav(uint32_t sampleRate) const {
    testkit::WavData wav;
    wav.sampleRate = sampleRate;
    wav.channels.resize(channels_);
    for (uint32_t c = 0; c < channels_; ++c) {
        wav.channels[c].assign(data_[c].begin(), data_[c].begin() + static_cast<std::ptrdiff_t>(written_));
    }
    return wav;
}

}  // namespace audionode::host
