#pragma once

#include <cstddef>
#include <cstdint>

#include "audionode/guitar/neural_model.hpp"

namespace audionode::config {

// Bounds applied to every externally supplied package; defaults suit the ESP32-P4 target
struct PackageLimits {
    uint64_t maxJsonBytes = 256 * 1024;             // config and preset files
    uint64_t maxModelBytes = guitar::kMaxModelJsonBytes;
    uint64_t maxImpulseBytes = 2 * 1024 * 1024;     // WAV container
    uint32_t maxImpulseSamples = 8192;              // longest cabinet IR, matches the convolver
    uint32_t maxPresets = 128;                      // listed in config.json plus found in the presets folder
    uint32_t maxRooms = 16;
    uint32_t maxTracks = 128;                       // MP3 files listed from the tracks folder
    uint32_t maxLibraryFiles = 256;                 // models, and impulse responses, each listed from their folders
    uint32_t maxPeersPerRoom = 16;
    uint32_t maxJsonDepth = 12;
    uint32_t maxPathLength = 128;
    uint64_t memoryBudgetBytes = 8ull * 1024 * 1024;  // RAM for the two largest presets (outgoing + incoming)
};

}  // namespace audionode::config
