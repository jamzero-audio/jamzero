#pragma once

#include <array>
#include <vector>

#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Algorithmic reverb stage: pre-delay, input diffusion (four allpasses) and an eight-line feedback delay network (Hadamard mix,
// damping in the loop, slow modulation of half the lines). Two models share the engine:
// Reverb (a tail with its own decay time) and Ambience (early reflections over a short room tail whose decay follows the size).
// Mix is additive like the delays: the dry signal is always unity. Our own design, not a measured copy of any unit.
// Stereo: the room hears the mean of the first two channels and answers with two decorrelated sides (Width 0 = the mono room on both).
class ReverbEffect final : public StageEffect {
public:
    enum class Kind : uint8_t { Reverb, Ambience };

    // Mix in percent, decay in seconds, size in percent, pre-delay in ms, width in percent, cuts in Hz, modulation in percent
    enum ReverbParam { kReverbMix, kReverbDecay, kReverbSize, kReverbPreDelay, kReverbWidth, kReverbHighCut, kReverbLowCut, kReverbModulation, kReverbCount };
    // Mix and size in percent, pre-delay in ms, width in percent, cuts in Hz
    enum AmbienceParam { kAmbienceMix, kAmbienceSize, kAmbiencePreDelay, kAmbienceWidth, kAmbienceHighCut, kAmbienceLowCut, kAmbienceCount };

    static constexpr int kLines = 8;
    static constexpr int kDiffusers = 4;
    static constexpr int kReflections = 12;
    static constexpr float kMaxPreDelayMs = 200.0f;
    static constexpr float kMinDecaySeconds = 0.2f;
    static constexpr float kMaxDecaySeconds = 20.0f;

    explicit ReverbEffect(Kind kind) : kind_(kind) {}

    StageType type() const noexcept override;
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;
    bool stereoOutput() const noexcept override { return true; }

    static int paramCount(Kind kind) noexcept { return kind == Kind::Reverb ? static_cast<int>(kReverbCount) : static_cast<int>(kAmbienceCount); }

private:
    // Decoded parameters of one block
    struct Config {
        float mix = 0.0f;
        float decay = 1.0f;       // seconds to -60 dB
        float size = 0.5f;        // 0..1
        float preDelay = 0.0f;    // samples
        float highCut = 8000.0f, lowCut = 100.0f;
        float modulation = 0.0f;  // 0..1
        float width = 1.0f;       // 0..1
    };
    // A delay line read at a fractional position behind the write head
    struct Line {
        std::vector<float> data;
        int write = 0;
        float damp = 0.0f;  // loop low-pass state
    };

    // Samples processed together: every line and allpass is longer than this, so a chunk reads them before writing them
    static constexpr uint32_t kChunk = 64;

    Config decode(const StageParams& params) const noexcept;
    static float read(const Line& line, float delay) noexcept;
    static void push(Line& line, float x) noexcept;
    void updateLoop() noexcept;
    void processChunk(const float* inL, const float* inR, float* outL, float* outR, uint32_t n, bool stereo, const Config& c) noexcept;

    Kind kind_;
    uint32_t sampleRate_ = 48000;
    Line pre_;                                  // pre-delay, also read by the early reflections
    std::array<Line, kDiffusers> diffusers_;    // input allpasses
    std::array<Line, kLines> lines_;            // the network
    // Smoothed controls: size and decay glide at block rate, the mix and the pre-delay per sample
    float size_ = 0.5f, decay_ = 1.0f, mix_ = 0.0f, preDelay_ = 0.0f, width_ = 1.0f;
    std::array<float, kLines> length_{};        // current line lengths in samples
    std::array<float, kLines> gain_{};          // loop gains for the current decay
    float wetGain_ = 1.0f;                      // level of the tail for the current decay
    float lowpassIn_ = 0.0f, highpassIn_ = 0.0f;
    std::array<float, 2> phase_ = {0.0f, 0.5f};
    bool first_ = true;
    // Per-chunk work buffers (no allocation in process)
    std::array<float, kChunk> room_{}, early_{}, earlySide_{}, mixAt_{}, widthAt_{}, tail_{}, tailSide_{};
};

}  // namespace jamzero::dsp
