#pragma once

#include <cstdint>
#include <vector>

#include "audionode/guitar/guitar_chain.hpp"

namespace audionode::guitar {

// Renders a mono signal through a prepared chain block by block (as the audio callback would).
// A short silent pre-roll lets queued models/IRs and enable crossfades settle, then the state is reset,
// so the result depends only on the input. `tailFrames` of silence are appended to capture the cabinet tail.
std::vector<float> renderOffline(GuitarChain& chain, uint32_t sampleRate, const std::vector<float>& input,
                                 uint32_t blockFrames, uint32_t tailFrames = 0);

}  // namespace audionode::guitar
