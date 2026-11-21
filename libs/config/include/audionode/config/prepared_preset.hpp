#pragma once

#include <memory>
#include <string>
#include <vector>

#include "audionode/config/package.hpp"
#include "audionode/config/wav_ir.hpp"
#include "audionode/guitar/guitar_chain.hpp"
#include "audionode/guitar/neural_model.hpp"

namespace audionode::config {

// Everything a preset needs, loaded and validated off the audio thread
struct PreparedPreset {
    std::string id;
    std::string name;
    guitar::GuitarPreset settings;
    std::unique_ptr<guitar::NeuralModel> model;  // null when the preset has no amplifier
    bool hasImpulse = false;
    ImpulseResponse impulse;
    bool impulseNormalize = false;
};

// Loads the model and impulse response of preset `index` (hashes are checked again); control thread only
bool preparePreset(IFileSource& source, const LoadedPackage& package, size_t index, PreparedPreset& out, std::string* error);
// The same for a document that is not (or not yet) in the package: an edited preset whose model or cabinet was changed
bool preparePresetDoc(IFileSource& source, const LoadedPackage& package, const PresetDoc& doc, PreparedPreset& out, std::string* error);

// Installs a prepared preset into a running chain. Everything is checked before the chain is touched, so a
// failure leaves the previous sound unchanged. The chain must have been prepared at `sampleRate`.
bool installPreset(guitar::GuitarChain& chain, PreparedPreset&& preset, uint32_t sampleRate, std::string* error);

}  // namespace audionode::config
