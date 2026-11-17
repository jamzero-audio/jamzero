#pragma once

#include <vector>

#include "audionode/dsp/stage_effect.hpp"

namespace audionode::dsp {

// Echo stage in three flavours: Digital is a clean repeat, Analog darkens and wobbles each repeat (bucket-brigade style),
// Tape adds slow wow, fast flutter, soft saturation and a thinner low end in the repeats
class DelayEffect final : public StageEffect {
public:
    enum class Kind : uint8_t { Digital, Analog, Tape };
    // Parameter indexes: delay time (ms), repeats (percent), echo level (percent), repeat brightness (percent), modulation depth (percent)
    enum Param { kTime, kFeedback, kLevel, kTone, kMod };

    explicit DelayEffect(Kind kind) : kind_(kind) {}

    StageType type() const noexcept override {
        return kind_ == Kind::Digital ? StageType::DelayDigital : kind_ == Kind::Analog ? StageType::DelayAnalog : StageType::DelayTape;
    }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

    // Longest delay time of a kind, in milliseconds
    static float maxTimeMs(Kind kind) noexcept { return kind == Kind::Digital ? 1000.0f : kind == Kind::Analog ? 600.0f : 800.0f; }

private:
    Kind kind_;
    uint32_t sampleRate_ = 48000;
    std::vector<float> line_;
    int size_ = 0;
    int write_ = 0;
    float delay_ = 0.0f;     // smoothed delay time in samples
    float feedback_ = 0.0f;  // smoothed gains
    float level_ = 0.0f;
    float lowpass_ = 0.0f;   // feedback filter states
    float highpass_ = 0.0f;
    float phaseA_ = 0.0f;    // modulation phases, 0..1
    float phaseB_ = 0.0f;
    bool first_ = true;
};

}  // namespace audionode::dsp
