#pragma once

#include <memory>

#include "audionode/dsp/stage_effect.hpp"

namespace audionode::dsp {

// Builds an effect of a type (control thread: it allocates when prepared); None gives a pass-through
std::unique_ptr<StageEffect> makeStageEffect(StageType type);

// Estimate of a type without building it, at the given sample rate
CostEstimate estimateStageCost(StageType type, uint32_t sampleRate);

}  // namespace audionode::dsp
