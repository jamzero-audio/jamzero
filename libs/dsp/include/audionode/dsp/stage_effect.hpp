#pragma once

#include <array>
#include <cstdint>

#include "audionode/audio_block.hpp"
#include "audionode/cost_model.hpp"

namespace audionode::dsp {

// The effects a guitar chain stage can hold; None is an empty stage
enum class StageType : uint8_t { None, Pitch, DelaySingle, DelayDual, DelayTwoTap, DelaySerial, DelayRhythm, FuzzFactory, PitchSequencer, Reverb, Ambience, Count };

constexpr int kMaxStageParams = 24;

// Parameter values of a stage in the units of its table entry (see guitar/effect_table.hpp)
using StageParams = std::array<float, kMaxStageParams>;

// One effect type run by a StageSlot; the slot owns the parameter values and hands them over once per block
class StageEffect {
public:
    virtual ~StageEffect() = default;

    virtual StageType type() const noexcept = 0;
    // Allocates every buffer (not real-time safe)
    virtual void prepare(uint32_t sampleRate, uint32_t maxBlockSize) = 0;
    // Clears the delay lines and filters
    virtual void reset() noexcept = 0;
    // Processes one block in place or not; the channel count may be larger than 1 (the first channel is processed, the rest are copies)
    virtual void process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept = 0;
    // Operation and memory estimate of this effect at its default size
    virtual CostEstimate estimateCost() const = 0;
};

}  // namespace audionode::dsp
