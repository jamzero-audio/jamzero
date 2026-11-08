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

// A package that passed validation; the files stay on the source and are re-verified whenever they are read again
struct LoadedPackage {
    Manifest manifest;
    DeviceConfig config;
    std::vector<PresetDoc> presets;  // parallel to config.presets
    PackageLimits limits;
};

// Reads a manifest-listed file no larger than `maxBytes`, checking the declared size and SHA-256.
// Files that are not in the manifest are never read.
bool readVerifiedFile(IFileSource& source, const Manifest& manifest, const std::string& path, uint64_t maxBytes,
                      std::vector<uint8_t>& out, std::string* error);

// Boot/import validation, steps 1 to 7: manifest, schema versions, paths, hashes, documents, cross references,
// models, impulse responses and memory. Nothing is activated and nothing is modified; every problem found is
// reported, and `out` is only filled when the report has no errors.
bool loadPackage(IFileSource& source, const PackageLimits& limits, LoadedPackage& out, PackageReport& report);

}  // namespace audionode::config
