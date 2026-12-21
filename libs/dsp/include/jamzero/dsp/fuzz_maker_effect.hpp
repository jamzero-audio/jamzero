#pragma once

#include <memory>
#include <vector>

#include "jamzero/dsp/stage_effect.hpp"

namespace jamzero::dsp {

// Fuzz Maker stage: a transient circuit simulation of the pedal (3 transistors, 17 nodes) from the fuzz-maker project, run at 2x oversampling
class FuzzMakerEffect final : public StageEffect {
public:
    // Parameter indexes: the five knobs of the pedal (0..10), then the level into the circuit and the level out of it (dB)
    enum Param { kVolume, kGate, kComp, kDrive, kStab, kInput, kOutput };
    static constexpr int kParamCount = 7;

    FuzzMakerEffect();
    ~FuzzMakerEffect() override;

    StageType type() const noexcept override { return StageType::FuzzMaker; }
    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void reset() noexcept override;
    void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept override;
    CostEstimate estimateCost() const override;

    // Circuit steps that did not converge since prepare() (the engine falls back to smaller steps)
    long solverFailures() const noexcept;

    struct Engine;

private:
#if JAMZERO_FUZZ_MAKER_LIGHT_BUILD
    struct EngineDelete { void operator()(Engine* e) const noexcept; };
    std::unique_ptr<Engine, EngineDelete> engine_;
#else
    std::unique_ptr<Engine> engine_;
#endif
    std::vector<float> in_;   // input with the level ramp applied
    std::vector<float> out_;  // circuit output in volts
    float inGain_ = 1.0f;     // linear gain reached at the end of the previous block
    float outGain_ = 1.0f;
    uint32_t maxBlock_ = 0;
    bool first_ = true;
};

}  // namespace jamzero::dsp
