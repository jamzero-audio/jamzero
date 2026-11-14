#include "audionode/config/file_source.hpp"

namespace audionode::config {

bool MemoryFileSource::fileSize(const std::string& path, uint64_t& size) {
    const auto it = files_.find(path);
    if (it == files_.end()) return false;
    size = it->second.size();
    return true;
}

bool MemoryFileSource::read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) {
    const auto it = files_.find(path);
    if (it == files_.end()) {
        if (error) *error = path + ": file not found";
        return false;
    }
    if (it->second.size() > maxBytes) {
        if (error) *error = path + ": file is larger than " + std::to_string(maxBytes) + " bytes";
        return false;
    }
    out = it->second;
    return true;
}

bool MemoryFileSource::write(const std::string& path, const std::vector<uint8_t>& data, std::string* error) {
    if (failWrites_) {
        if (error) *error = path + ": write failed";
        return false;
    }
    files_[path] = data;
    return true;
}

}  // namespace audionode::config
