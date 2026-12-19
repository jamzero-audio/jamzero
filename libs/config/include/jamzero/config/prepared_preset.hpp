#pragma once

#include <memory>
#include <string>
#include <vector>

#include "jamzero/config/package.hpp"
#include "jamzero/config/sequence.hpp"
#include "jamzero/config/wav_ir.hpp"
#include "jamzero/guitar/guitar_chain.hpp"
#include "jamzero/guitar/neural_model.hpp"

namespace jamzero::config {

// Everything a preset needs, loaded and validated off the audio thread
struct PreparedPreset {
    std::string id;
    std::string name;
    guitar::GuitarPreset settings;
    std::unique_ptr<guitar::NeuralModel> model;  // null when the preset has no amplifier
    bool hasImpulse = false;
    ImpulseResponse impulse;
    bool impulseNormalize = false;
    Sequence sequence;         // no steps when the preset has none
    std::string sequenceText;  // as read
};

// Reads and parses a sequence file; `text` gets what was read
bool loadSequence(IFileSource& source, const PackageLimits& limits, const std::string& path, Sequence& out, std::string& text, std::string* error);

// Loads the model and impulse response of preset `index` (hashes are checked again); control thread only. `load` Check
// validates and costs the model without making it playable (the package check: no calibration, no filter design)
bool preparePreset(IFileSource& source, const LoadedPackage& package, size_t index, PreparedPreset& out, std::string* error,
                   guitar::ModelLoad load = guitar::ModelLoad::Run);
// The same for a document that is not (or not yet) in the package: an edited preset whose model or cabinet was changed
bool preparePresetDoc(IFileSource& source, const LoadedPackage& package, const PresetDoc& doc, PreparedPreset& out, std::string* error,
                      guitar::ModelLoad load = guitar::ModelLoad::Run);

// Installs a prepared preset into a running chain. Everything is checked before the chain is touched, so a
// failure leaves the previous sound unchanged; the sequence stays in `preset` for the caller. The chain must have been prepared at `sampleRate`.
bool installPreset(guitar::GuitarChain& chain, PreparedPreset&& preset, uint32_t sampleRate, std::string* error);

}  // namespace jamzero::config
