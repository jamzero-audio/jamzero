#pragma once

#include <string>

#include "audionode/config/file_source.hpp"

namespace audionode::host {

// Package stored as plain files in a host directory (the stand-in for the microSD card).
// Only regular files below the root are readable; symbolic links are refused.
class DirectoryFileSource final : public config::IFileSource {
public:
    explicit DirectoryFileSource(std::string root);

    bool fileSize(const std::string& path, uint64_t& size) override;
    bool read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) override;

private:
    // Resolves a package-relative path to a regular file below the root; false when it is anything else
    bool resolve(const std::string& path, std::string& full, std::string* error) const;

    std::string root_;
};

}  // namespace audionode::host
