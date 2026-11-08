#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "audionode/audio_io.hpp"
#include "audionode/testkit/wav.hpp"

namespace audionode::host {

// Constant silence on every channel
class SilenceInput final : public IAudioInput {
public:
    explicit SilenceInput(uint32_t channels) : channels_(channels) {}
    uint32_t channelCount() const noexcept override { return channels_; }
    void read(AudioBlock& out) noexcept override;

private:
    uint32_t channels_;
};

// Synthetic sine wave, identical on all channels
class SineInput final : public IAudioInput {
public:
    SineInput(uint32_t channels, double freqHz, double amplitude, uint32_t sampleRate);
    uint32_t channelCount() const noexcept override { return channels_; }
    void read(AudioBlock& out) noexcept override;

private:
    uint32_t channels_;
    double phase_ = 0.0;
    double phaseStep_;
    double amplitude_;
};

// Impulse train: one impulse every `periodFrames` frames (0 = a single impulse at frame 0)
class ImpulseInput final : public IAudioInput {
public:
    ImpulseInput(uint32_t channels, uint64_t periodFrames, float amplitude);
    uint32_t channelCount() const noexcept override { return channels_; }
    void read(AudioBlock& out) noexcept override;

private:
    uint32_t channels_;
    uint64_t period_;
    float amplitude_;
    uint64_t position_ = 0;
};

// Plays a preloaded WAV file (loops or falls silent at the end); never touches the disk while running
class WavInput final : public IAudioInput {
public:
    WavInput(testkit::WavData data, uint32_t channels, bool loop);
    uint32_t channelCount() const noexcept override { return channels_; }
    void read(AudioBlock& out) noexcept override;

private:
    testkit::WavData data_;
    uint32_t channels_;
    bool loop_;
    size_t position_ = 0;
};

// Records everything written to it into memory preallocated up front (drops and counts on overflow)
class CaptureOutput final : public IAudioOutput {
public:
    CaptureOutput(uint32_t channels, size_t maxFrames);
    uint32_t channelCount() const noexcept override { return channels_; }
    void write(const ConstAudioBlock& in) noexcept override;

    size_t frames() const noexcept { return written_; }
    uint64_t droppedFrames() const noexcept { return dropped_; }
    const std::vector<float>& channel(uint32_t c) const { return data_[c]; }

    // Copies the recorded audio out as WAV-ready data
    testkit::WavData toWav(uint32_t sampleRate) const;

private:
    uint32_t channels_;
    std::vector<std::vector<float>> data_;
    size_t written_ = 0;
    uint64_t dropped_ = 0;
};

}  // namespace audionode::host
