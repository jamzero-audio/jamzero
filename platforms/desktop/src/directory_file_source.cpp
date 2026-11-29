#include "jamzero/desktop/directory_file_source.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "jamzero/config/paths.hpp"

namespace jamzero::desktop {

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

bool DirectoryFileSource::readRange(const std::string& path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string* error) {
    std::string full;
    if (!resolve(path, full, error)) return false;
    std::ifstream file(full, std::ios::binary);
    if (!file) {
        if (error) *error = path + ": cannot open";
        return false;
    }
    file.seekg(static_cast<std::streamoff>(offset));
    out.resize(size);
    file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
    out.resize(static_cast<size_t>(std::max<std::streamsize>(file.gcount(), 0)));
    return true;
}

bool DirectoryFileSource::list(const std::string& dir, std::vector<std::string>& names, std::string* error) {
    return listEntries(dir, false, names, error);
}

bool DirectoryFileSource::listFolders(const std::string& dir, std::vector<std::string>& names, std::string* error) {
    return listEntries(dir, true, names, error);
}

std::string DirectoryFileSource::folderPath(const std::string& dir) const {
    if (!dir.empty() && !config::validatePackagePath(dir, 256)) return {};
    return (dir.empty() ? fs::path(root_) : fs::path(root_) / dir).string();
}

bool DirectoryFileSource::listEntries(const std::string& dir, bool folders, std::vector<std::string>& names, std::string* error) {
    names.clear();
    std::string why;
    if (!dir.empty() && !config::validatePackagePath(dir, 256, &why)) {
        if (error) *error = dir + ": " + why;
        return false;
    }
    std::error_code ec;
    // The folder and every folder on the way must be plain directories
    fs::path current = root_;
    size_t start = 0;
    while (!dir.empty() && start <= dir.size()) {
        size_t end = dir.find('/', start);
        if (end == std::string::npos) end = dir.size();
        current /= dir.substr(start, end - start);
        const fs::file_status st = fs::symlink_status(current, ec);
        if (ec || !fs::is_directory(st) || fs::is_symlink(st)) {
            if (error) *error = dir + ": folder not found";
            return false;
        }
        start = end + 1;
    }
    for (const auto& entry : fs::directory_iterator(current, ec)) {
        std::error_code entryEc;
        const fs::file_status st = entry.symlink_status(entryEc);
        if (entryEc || (folders ? !fs::is_directory(st) : !fs::is_regular_file(st))) continue;
        const std::string name = entry.path().filename().string();
        if (name.empty() || name.front() == '.') continue;  // hidden files and folders (.DS_Store, temporary saves)
        const std::string full = dir.empty() ? name : dir + "/" + name;
        if (config::validatePackagePath(full, 256)) names.push_back(name);
    }
    if (ec) {
        if (error) *error = dir + ": cannot list";
        return false;
    }
    std::sort(names.begin(), names.end());
    return true;
}

bool DirectoryFileSource::resolveForWrite(const std::string& path, std::string& full, std::string* error) const {
    auto fail = [&](const std::string& msg) {
        if (error) *error = path + ": " + msg;
        return false;
    };
    std::string why;
    if (!config::validatePackagePath(path, 256, &why)) return fail(why);

    std::error_code ec;
    fs::path current = root_;
    size_t start = 0;
    while (start <= path.size()) {
        size_t end = path.find('/', start);
        const bool last = end == std::string::npos;
        if (last) end = path.size();
        current /= path.substr(start, end - start);
        const fs::file_status st = fs::symlink_status(current, ec);
        if (fs::is_symlink(st)) return fail("symbolic links are not allowed");
        if (!last) {
            if (!fs::exists(st)) {
                if (!fs::create_directory(current, ec) || ec) return fail("cannot create folder");
            } else if (!fs::is_directory(st)) {
                return fail("not a folder");
            }
        } else if (fs::exists(st) && !fs::is_regular_file(st)) {
            return fail("not a regular file");
        }
        start = end + 1;
    }
    full = current.string();
    return true;
}

bool DirectoryFileSource::write(const std::string& path, const std::vector<uint8_t>& data, std::string* error) {
    std::string full;
    if (!resolveForWrite(path, full, error)) return false;
    const std::string temp = full + ".tmp";
    {
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        if (file) file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        file.flush();
        if (!file) {
            std::error_code ignored;
            fs::remove(temp, ignored);
            if (error) *error = path + ": write error";
            return false;
        }
    }
    std::error_code ec;
    fs::rename(temp, full, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        if (error) *error = path + ": cannot replace the file";
        return false;
    }
    return true;
}

std::unique_ptr<config::IFileWriter> DirectoryFileSource::create(const std::string& path, std::string* error) {
    std::string full;
    if (!resolveForWrite(path, full, error)) return nullptr;
    std::error_code ec;
    if (fs::exists(fs::symlink_status(full, ec))) {
        if (error) *error = path + ": file exists";
        return nullptr;
    }
    std::FILE* file = std::fopen(full.c_str(), "wb");
    if (!file) {
        if (error) *error = path + ": cannot create";
        return nullptr;
    }
#if defined(_WIN32)
    return std::make_unique<config::StdioFileWriter>(file);
#else
    return std::make_unique<config::StdioFileWriter>(file, [](std::FILE* f) { return ::fsync(fileno(f)) == 0; });
#endif
}

std::unique_ptr<config::IFileWriter> DirectoryFileSource::reopen(const std::string& path, std::string* error) {
    std::string full;
    if (!resolve(path, full, error)) return nullptr;
    std::FILE* file = std::fopen(full.c_str(), "r+b");
    if (!file) {
        if (error) *error = path + ": cannot open";
        return nullptr;
    }
#if defined(_WIN32)
    return std::make_unique<config::StdioFileWriter>(file);
#else
    return std::make_unique<config::StdioFileWriter>(file, [](std::FILE* f) { return ::fsync(fileno(f)) == 0; });
#endif
}

bool DirectoryFileSource::remove(const std::string& path, std::string* error) {
    std::string full;
    if (!resolve(path, full, error)) return false;
    std::error_code ec;
    if (!fs::remove(full, ec) || ec) {
        if (error) *error = path + ": cannot delete";
        return false;
    }
    return true;
}

bool DirectoryFileSource::rename(const std::string& from, const std::string& to, std::string* error) {
    std::string source;
    std::string target;
    if (!resolve(from, source, error) || !resolveForWrite(to, target, error)) return false;
    std::error_code ec;
    if (fs::exists(fs::symlink_status(target, ec))) {
        if (error) *error = to + ": file exists";
        return false;
    }
    fs::rename(source, target, ec);
    if (ec) {
        if (error) *error = from + ": cannot rename";
        return false;
    }
    return true;
}

}  // namespace jamzero::desktop
