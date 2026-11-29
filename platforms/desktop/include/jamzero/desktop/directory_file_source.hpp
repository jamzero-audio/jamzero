#pragma once

#include <string>

#include "jamzero/config/file_source.hpp"

namespace jamzero::desktop {

// Package stored as plain files in a host directory (the stand-in for the microSD card).
// Only regular files below the root are readable; symbolic links are refused.
class DirectoryFileSource final : public config::IFileSource {
public:
    explicit DirectoryFileSource(std::string root);

    bool fileSize(const std::string& path, uint64_t& size) override;
    bool read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) override;
    bool readRange(const std::string& path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string* error) override;
    bool list(const std::string& dir, std::vector<std::string>& names, std::string* error) override;
    bool listFolders(const std::string& dir, std::vector<std::string>& names, std::string* error) override;
    // Absolute path of a package folder on this computer (for a file browser); empty dir = the package root
    std::string folderPath(const std::string& dir) const;
    // Writes a temporary file next to the target, then renames it over the target
    bool write(const std::string& path, const std::vector<uint8_t>& data, std::string* error) override;
    bool writable() const override { return true; }
    std::unique_ptr<config::IFileWriter> create(const std::string& path, std::string* error) override;
    std::unique_ptr<config::IFileWriter> reopen(const std::string& path, std::string* error) override;
    bool remove(const std::string& path, std::string* error) override;
    bool rename(const std::string& from, const std::string& to, std::string* error) override;

private:
    // Lists the regular files (or the folders) of a package folder; links and hidden entries are left out
    bool listEntries(const std::string& dir, bool folders, std::vector<std::string>& names, std::string* error);
    // Resolves a package-relative path to a regular file below the root; false when it is anything else
    bool resolve(const std::string& path, std::string& full, std::string* error) const;
    // Resolves the target of a write: folders on the way must be plain directories (created when missing), the file is not a link
    bool resolveForWrite(const std::string& path, std::string& full, std::string* error) const;

    std::string root_;
};

}  // namespace jamzero::desktop
