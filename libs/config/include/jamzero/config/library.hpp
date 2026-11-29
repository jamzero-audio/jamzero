#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "jamzero/config/file_source.hpp"

namespace jamzero::config {

// One file of a package folder that the user fills (models, impulses, presets), found by listing the folder
struct LibraryFile {
    std::string path;    // package path, "models/Blues/JCM800.nam"
    std::string name;    // file name without its extension, "JCM800"
    std::string folder;  // folders between the root and the file, "Blues" ("" directly in the root)
};

// Subfolders deeper than this are not listed
constexpr unsigned kMaxLibraryDepth = 4;

// The package folders of the library
inline constexpr const char* kModelsFolder = "models";
inline constexpr const char* kImpulsesFolder = "impulses";
inline constexpr const char* kPresetsFolder = "presets";
// Recordings are written there (rec-001.wav, ...)
inline constexpr const char* kRecordingsFolder = "recordings";

// Files under `root` whose extension is one of `extensions` (".nam", case-insensitive), in its subfolders too (up to
// kMaxLibraryDepth levels), sorted by folder then name. At most `maxFiles` are returned; `truncated` tells when more exist.
// A missing root gives an empty list. Only sources that can list folders find files in subfolders.
std::vector<LibraryFile> listLibrary(IFileSource& source, const std::string& root, const std::vector<std::string>& extensions,
                                     size_t maxFiles, bool* truncated = nullptr);

// Audio files the player reads (.mp3, .wav) anywhere in the package except the library folders (models, impulses, presets),
// up to kMaxLibraryDepth levels; `folder` is the file's whole folder ("" = the root). Sorted by folder then name.
std::vector<LibraryFile> listMedia(IFileSource& source, size_t maxFiles, bool* truncated = nullptr);

// Folder of a file below `root`: "presets/Blues/Live/x.json" -> "Blues/Live"; "" for a file directly in it or elsewhere
std::string libraryFolderOf(const std::string& path, const std::string& root);

}  // namespace jamzero::config
