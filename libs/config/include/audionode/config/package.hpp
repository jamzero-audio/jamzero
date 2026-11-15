#pragma once

#include <string>
#include <vector>

#include "audionode/config/documents.hpp"
#include "audionode/config/file_source.hpp"
#include "audionode/config/limits.hpp"
#include "audionode/cost_model.hpp"

namespace audionode::config {

// Estimated resources of one preset (operation counts and memory, not measurements)
struct PresetEstimate {
    std::string id;
    CostEstimate cost;
    double budgetFraction = 0.0;  // share of one block deadline at the assumed CPU clock
};

struct PackageReport {
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
    std::vector<PresetEstimate> presets;
    uint64_t peakBytes = 0;  // RAM needed while the two largest presets coexist during a switch

    bool ok() const noexcept { return errors.empty(); }
    // All errors joined with "; "
    std::string message() const;
};

// One MP3 backing track of the package, played from the card on demand
struct TrackFile {
    std::string path;  // package path, tracks/<name>.mp3
    std::string name;  // file name without the extension
};

// A package that passed validation; the files stay on the source and are read again when a preset is prepared
struct LoadedPackage {
    DeviceConfig config;
    std::vector<PresetDoc> presets;  // parallel to config.presets
    std::vector<TrackFile> tracks;   // *.mp3 in the tracks folder, sorted by name; not read during validation
    PackageLimits limits;
};

// Reads a package file (.json, .nam or .wav, relative path without traversal) no larger than `maxBytes`
bool readPackageFile(IFileSource& source, const PackageLimits& limits, const std::string& path, uint64_t maxBytes,
                     std::vector<uint8_t>& out, std::string* error);

// Boot/import validation, steps: schema versions, paths, documents, cross references,
// models, impulse responses and memory. Nothing is activated and nothing is modified; every problem found is
// reported, and `out` is only filled when the report has no errors.
bool loadPackage(IFileSource& source, const PackageLimits& limits, LoadedPackage& out, PackageReport& report);

}  // namespace audionode::config
