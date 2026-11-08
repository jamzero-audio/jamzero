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

private:
    std::map<std::string, std::vector<uint8_t>> files_;
};

}  // namespace audionode::config
