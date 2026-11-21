#pragma once

#include <string>
#include <vector>

#include "audionode/config/documents.hpp"
#include "audionode/config/file_source.hpp"
#include "audionode/config/library.hpp"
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
    std::vector<PresetDoc> presets;  // parallel to config.presets: the ones config.json lists, then the ones found in presets/
    std::vector<TrackFile> tracks;   // *.mp3 in the tracks folder, sorted by name; not read during validation
    std::vector<LibraryFile> models;    // *.nam and *.json under models/ (subfolders too); read when chosen
    std::vector<LibraryFile> cabinets;  // *.wav under impulses/ (subfolders too); read when chosen
    PackageLimits limits;
};

// Reads a package file (.json, .nam or .wav, relative path without traversal) no larger than `maxBytes`
bool readPackageFile(IFileSource& source, const PackageLimits& limits, const std::string& path, uint64_t maxBytes,
                     std::vector<uint8_t>& out, std::string* error);

// Adds the presets/**.json files config.json does not list (parsed, not prepared: a broken model shows when the preset is
// chosen). A file that does not parse, or whose id is taken, is skipped with a warning. Returns how many were added.
size_t discoverPresets(IFileSource& source, LoadedPackage& package, std::vector<std::string>& warnings);

// Lists the models and impulse responses again, adds new preset files and forgets found presets whose file is gone (except
// the one with id `keepId`, the active preset). Returns true when any list changed. Control thread.
bool refreshLibrary(IFileSource& source, LoadedPackage& package, const std::string& keepId, std::vector<std::string>& warnings);

// Boot/import validation, steps: schema versions, paths, documents, cross references,
// models, impulse responses and memory (for the presets config.json lists; found ones are only parsed). Nothing is activated and nothing is modified; every problem found is
// reported, and `out` is only filled when the report has no errors.
bool loadPackage(IFileSource& source, const PackageLimits& limits, LoadedPackage& out, PackageReport& report);

}  // namespace audionode::config
