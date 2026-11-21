#pragma once

#include <string>
#include <string_view>

#include "audionode/config/documents.hpp"
#include "audionode/config/file_source.hpp"
#include "audionode/config/limits.hpp"
#include "audionode/config/package.hpp"

namespace audionode::config {

// Serializes a preset document to the JSON that parsePreset reads back (all processors written explicitly)
std::string serializePreset(const PresetDoc& doc);

// Identifier derived from a name ("Big Crunch!" -> "big-crunch"), made unique among the package presets and the files of
// presets/ and of the subfolder `folder` of it
std::string makePresetId(std::string_view name, const LoadedPackage& package, IFileSource& source, const std::string& folder = {});

// Adds an entry to the "presets" list of config.json text, keeping everything else; the active preset stays in the list
bool addPresetToConfig(std::string_view configText, const PresetRef& ref, std::string& out, std::string* error);

// Writes the edited document over the preset at `index` (same id and path)
bool savePresetOver(IFileSource& source, LoadedPackage& package, size_t index, const PresetDoc& edited, std::string* error);

// Writes the document as a new preset called `name` in presets/<folder>/ and appends it to the package; `newIndex` is its
// position. The preset file is written before config.json, so an interrupted save leaves at worst an unused file.
bool savePresetAsNew(IFileSource& source, LoadedPackage& package, const PresetDoc& doc, std::string_view name, size_t& newIndex,
                     std::string* error, const std::string& folder = {});

}  // namespace audionode::config
