#pragma once

#include <string>
#include <string_view>

#include "audionode/guitar/neural_model.hpp"
#include "native_wavenet.hpp"

namespace audionode::guitar {

// WaveNet channel counts the engine is built for (A2-Lite uses 3)
bool isSupportedWaveNetChannels(uint32_t channels);

// Validates a Neural Amp Modeler document (a WaveNet, or a SlimmableContainer whose smallest submodel is used) against the
// supported A2 shape and fills `spec` and `info`; returns false and sets `error` otherwise
// Takes the text rather than a parsed document: this library may be built against a different nlohmann version than RTNeural's
bool parseNamModel(std::string_view text, WaveNetSpec& spec, NeuralModelInfo& info, std::string* error);

}  // namespace audionode::guitar
