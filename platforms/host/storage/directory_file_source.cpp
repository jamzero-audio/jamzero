#include "audionode/host/directory_file_source.hpp"

#include <filesystem>
#include <fstream>

#include "audionode/config/paths.hpp"

namespace audionode::host {

namespace fs = std::filesystem;

DirectoryFileSource::DirectoryFileSource(std::string root) : root_(std::move(root)) {}

bool DirectoryFileSource::resolve(const std::string& path, std::string& full, std::string* error) const {
    auto fail = [&](const std::string& msg) {
        if (error) *error = path + ": " + msg;
        return false;
    };
    std::string why;
    if (!config::validatePackagePath(path, 256, &why)) return fail(why);

    std::error_code ec;
    // Every component must be a plain directory or the final regular file: no links anywhere on the way
    fs::path current = root_;
    size_t start = 0;
    while (start <= path.size()) {
        size_t end = path.find('/', start);
        if (end == std::string::npos) end = path.size();
        current /= path.substr(start, end - start);
        const fs::file_status st = fs::symlink_status(current, ec);
        if (ec || !fs::exists(st)) return fail("file not found");
        if (fs::is_symlink(st)) return fail("symbolic links are not allowed");
        start = end + 1;
    }
    if (!fs::is_regular_file(fs::symlink_status(current, ec))) return fail("not a regular file");
    full = current.string();
    return true;
}

bool DirectoryFileSource::fileSize(const std::string& path, uint64_t& size) {
    std::string full;
    if (!resolve(path, full, nullptr)) return false;
    std::error_code ec;
    const auto bytes = fs::file_size(full, ec);
    if (ec) return false;
    size = bytes;
    return true;
}

bool DirectoryFileSource::read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) {
    std::string full;
    if (!resolve(path, full, error)) return false;
    std::error_code ec;
    const uint64_t size = fs::file_size(full, ec);
    if (ec) {
        if (error) *error = path + ": cannot read file size";
        return false;
    }
    if (size > maxBytes) {
        if (error) *error = path + ": file is larger than " + std::to_string(maxBytes) + " bytes";
        return false;
    }
    std::ifstream file(full, std::ios::binary);
    out.resize(static_cast<size_t>(size));
    if (!file || (size > 0 && !file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size)))) {
        if (error) *error = path + ": read error";
        return false;
    }
    return true;
}

}  // namespace audionode::host
