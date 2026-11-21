#include "audionode/config/file_source.hpp"

#include <algorithm>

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

bool MemoryFileSource::readRange(const std::string& path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string* error) {
    const auto it = files_.find(path);
    if (it == files_.end()) {
        if (error) *error = path + ": file not found";
        return false;
    }
    const std::vector<uint8_t>& file = it->second;
    const uint64_t begin = std::min<uint64_t>(offset, file.size());
    const uint64_t end = std::min<uint64_t>(begin + size, file.size());
    out.assign(file.begin() + static_cast<std::ptrdiff_t>(begin), file.begin() + static_cast<std::ptrdiff_t>(end));
    return true;
}

bool MemoryFileSource::list(const std::string& dir, std::vector<std::string>& names, std::string* error) {
    const std::string prefix = dir.empty() ? std::string() : dir + "/";
    names.clear();
    bool any = false;
    for (const auto& [path, bytes] : files_) {
        (void)bytes;
        if (path.compare(0, prefix.size(), prefix) != 0) continue;
        any = true;
        const std::string rest = path.substr(prefix.size());
        if (rest.find('/') == std::string::npos) names.push_back(rest);
    }
    if (!any && error) *error = dir + ": folder not found";
    return any;
}

bool MemoryFileSource::listFolders(const std::string& dir, std::vector<std::string>& names, std::string* error) {
    const std::string prefix = dir.empty() ? std::string() : dir + "/";
    names.clear();
    bool any = false;
    for (const auto& [path, bytes] : files_) {
        (void)bytes;
        if (path.compare(0, prefix.size(), prefix) != 0) continue;
        any = true;
        const std::string rest = path.substr(prefix.size());
        const size_t slash = rest.find('/');
        if (slash == std::string::npos) continue;
        const std::string folder = rest.substr(0, slash);
        if (std::find(names.begin(), names.end(), folder) == names.end()) names.push_back(folder);
    }
    std::sort(names.begin(), names.end());
    if (!any && error) *error = dir + ": folder not found";
    return any;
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
