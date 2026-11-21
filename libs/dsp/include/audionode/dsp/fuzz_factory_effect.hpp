#pragma once

#include <memory>
#include <vector>

#include "audionode/dsp/stage_effect.hpp"

namespace audionode::dsp {

// Fuzz Factory stage: a transient circuit simulation of the pedal (3 transistors, 17 nodes) from the fuzz-factory project, run at 2x oversampling
class FuzzFactoryEffect final : public StageEffect {
public:
    // Parameter indexes: the five knobs of the pedal (0..10), then the level into the circuit and the level out of it (dB)
    enum Param { kVolume, kGate, kComp, kDrive, kStab, kInput, kOutput };
    static constexpr int kParamCount = 7;

    FuzzFactoryEffect();
    ~FuzzFactoryEffect() override;

    StageType type() const noexcept override { return StageType::FuzzFactory; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

    // Circuit steps that did not converge since prepare() (the engine falls back to smaller steps)
    long solverFailures() const noexcept;

private:
    struct Engine;
    std::unique_ptr<Engine> engine_;
    std::vector<float> in_;   // input with the level ramp applied
    std::vector<float> out_;  // circuit output in volts
    float inGain_ = 1.0f;     // linear gain reached at the end of the previous block
    float outGain_ = 1.0f;
    uint32_t maxBlock_ = 0;
    bool first_ = true;
};

}  // namespace audionode::dsp
