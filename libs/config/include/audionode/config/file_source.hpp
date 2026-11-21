#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace audionode::config {

// Read-only view of a configuration package stored as plain files (microSD card, host directory, memory).
// Paths are package-relative with '/' separators and have already passed validatePackagePath().
class IFileSource {
public:
    virtual ~IFileSource() = default;

    // Size of a regular file; false when it does not exist
    virtual bool fileSize(const std::string& path, uint64_t& size) = 0;

    // Reads a whole file; fails without reading it when it is larger than maxBytes
    virtual bool read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) = 0;

    // Reads up to `size` bytes starting at `offset` (fewer at the end of the file); lets a big file be streamed
    virtual bool readRange(const std::string& path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string* error) {
        (void)path;
        (void)offset;
        (void)size;
        (void)out;
        if (error) *error = "this package cannot stream files";
        return false;
    }

    // Names of the regular files directly inside a folder, without recursion; false when the folder does not exist
    virtual bool list(const std::string& dir, std::vector<std::string>& names, std::string* error) {
        (void)dir;
        (void)names;
        if (error) *error = "this package cannot list folders";
        return false;
    }

    // Names of the folders directly inside a folder (no links); false when the folder does not exist or cannot be listed
    virtual bool listFolders(const std::string& dir, std::vector<std::string>& names, std::string* error) {
        (void)dir;
        (void)names;
        if (error) *error = "this package cannot list folders";
        return false;
    }

    // Replaces a whole file, creating folders on the way; all or nothing (a failed write leaves the old file).
    // Read-only sources keep this default and refuse.
    virtual bool write(const std::string& path, const std::vector<uint8_t>& data, std::string* error) {
        (void)path;
        (void)data;
        if (error) *error = "this package is read-only";
        return false;
    }
    virtual bool writable() const { return false; }
};

// In-memory package used by tests and by hosts that already hold the files
class MemoryFileSource final : public IFileSource {
public:
    void add(const std::string& path, std::vector<uint8_t> bytes) { files_[path] = std::move(bytes); }
    void add(const std::string& path, const std::string& text) { files_[path] = std::vector<uint8_t>(text.begin(), text.end()); }
    bool remove(const std::string& path) { return files_.erase(path) > 0; }
    std::vector<uint8_t>* find(const std::string& path) {
        const auto it = files_.find(path);
        return it == files_.end() ? nullptr : &it->second;
    }

    bool fileSize(const std::string& path, uint64_t& size) override;
    bool read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) override;
    bool readRange(const std::string& path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string* error) override;
    bool list(const std::string& dir, std::vector<std::string>& names, std::string* error) override;
    bool listFolders(const std::string& dir, std::vector<std::string>& names, std::string* error) override;
    bool write(const std::string& path, const std::vector<uint8_t>& data, std::string* error) override;
    bool writable() const override { return true; }

    // Test hook: makes every write fail, as a full or pulled card would
    void failWrites(bool fail) { failWrites_ = fail; }

private:
    bool failWrites_ = false;
    std::map<std::string, std::vector<uint8_t>> files_;
};

}  // namespace audionode::config
