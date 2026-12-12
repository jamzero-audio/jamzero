#include "jamzero/config/file_source.hpp"

#include <algorithm>

namespace jamzero::config {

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

namespace {

// Writes into a file of the map; the file exists (empty) from creation on, as on a disk
class MemoryWriter final : public IFileWriter {
public:
    MemoryWriter(std::vector<uint8_t>& bytes, const bool& fail) : bytes_(bytes), fail_(fail) {}
    bool append(const uint8_t* data, size_t size) override {
        if (fail_ || closed_) return ok_ = false;
        bytes_.insert(bytes_.end(), data, data + size);
        return true;
    }
    bool overwrite(uint64_t offset, const uint8_t* data, size_t size) override {
        if (fail_ || closed_ || offset > bytes_.size()) return ok_ = false;
        if (offset + size > bytes_.size()) bytes_.resize(static_cast<size_t>(offset + size));
        std::copy(data, data + size, bytes_.begin() + static_cast<std::ptrdiff_t>(offset));
        return true;
    }
    bool flush() override { return ok_ && !fail_; }
    bool close() override {
        closed_ = true;
        return ok_;
    }

private:
    std::vector<uint8_t>& bytes_;  // std::map nodes keep their address
    const bool& fail_;
    bool ok_ = true;
    bool closed_ = false;
};

}  // namespace

std::unique_ptr<IFileWriter> MemoryFileSource::create(const std::string& path, std::string* error) {
    if (failWrites_ || files_.count(path)) {
        if (error) *error = path + (failWrites_ ? ": write failed" : ": file exists");
        return nullptr;
    }
    return std::make_unique<MemoryWriter>(files_[path], failWrites_);
}

std::unique_ptr<IFileWriter> MemoryFileSource::reopen(const std::string& path, std::string* error) {
    if (failWrites_ || !files_.count(path)) {
        if (error) *error = path + (failWrites_ ? ": write failed" : ": file not found");
        return nullptr;
    }
    return std::make_unique<MemoryWriter>(files_[path], failWrites_);
}

bool MemoryFileSource::remove(const std::string& path, std::string* error) {
    if (files_.erase(path) == 0) {
        if (error) *error = path + ": file not found";
        return false;
    }
    return true;
}

bool MemoryFileSource::rename(const std::string& from, const std::string& to, std::string* error) {
    const auto it = files_.find(from);
    if (it == files_.end() || files_.count(to)) {
        if (error) *error = it == files_.end() ? from + ": file not found" : to + ": file exists";
        return false;
    }
    std::vector<uint8_t> bytes = std::move(it->second);
    files_.erase(it);
    files_[to] = std::move(bytes);
    return true;
}

bool StdioFileWriter::append(const uint8_t* data, size_t size) {
    if (!file_ || std::fseek(file_, 0, SEEK_END) != 0 || std::fwrite(data, 1, size, file_) != size) ok_ = false;
    return ok_;
}

bool StdioFileWriter::overwrite(uint64_t offset, const uint8_t* data, size_t size) {
    if (!file_ || std::fseek(file_, static_cast<long>(offset), SEEK_SET) != 0 || std::fwrite(data, 1, size, file_) != size) ok_ = false;
    return ok_;
}

bool StdioFileWriter::flush() {
    if (!file_ || std::fflush(file_) != 0 || (sync_ && !sync_(file_))) ok_ = false;
    return ok_;
}

bool StdioFileWriter::close() {
    if (!file_) return ok_;
    flush();
    if (std::fclose(file_) != 0) ok_ = false;
    file_ = nullptr;
    return ok_;
}

// --- OverlayFileSource ---

bool OverlayFileSource::isBaseOnly(const std::string& path) const {
    return std::find(baseOnly_.begin(), baseOnly_.end(), path) != baseOnly_.end();
}

IFileSource& OverlayFileSource::reader(const std::string& path) {
    uint64_t size = 0;
    if (!isBaseOnly(path) && top_->fileSize(path, size)) return *top_;
    return *base_;
}

bool OverlayFileSource::fileSize(const std::string& path, uint64_t& size) { return reader(path).fileSize(path, size); }

bool OverlayFileSource::read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) {
    return reader(path).read(path, maxBytes, out, error);
}

bool OverlayFileSource::readRange(const std::string& path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string* error) {
    return reader(path).readRange(path, offset, size, out, error);
}

namespace {

// The names of both sides, each once, in order; true when either side has the folder
bool merged(bool a, std::vector<std::string>& names, bool b, const std::vector<std::string>& more) {
    if (!a) names.clear();
    if (b) names.insert(names.end(), more.begin(), more.end());
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return a || b;
}

}  // namespace

bool OverlayFileSource::list(const std::string& dir, std::vector<std::string>& names, std::string* error) {
    std::vector<std::string> top;
    const bool fromBase = base_->list(dir, names, nullptr);
    const bool fromTop = top_->list(dir, top, nullptr);
    if (!merged(fromBase, names, fromTop, top)) {
        if (error) *error = dir + ": folder not found";
        return false;
    }
    return true;
}

bool OverlayFileSource::listFolders(const std::string& dir, std::vector<std::string>& names, std::string* error) {
    std::vector<std::string> top;
    const bool fromBase = base_->listFolders(dir, names, nullptr);
    const bool fromTop = top_->listFolders(dir, top, nullptr);
    if (!merged(fromBase, names, fromTop, top)) {
        if (error) *error = dir + ": folder not found";
        return false;
    }
    return true;
}

bool OverlayFileSource::write(const std::string& path, const std::vector<uint8_t>& data, std::string* error) {
    if (!isBaseOnly(path)) return top_->write(path, data, error);
    // The device's configuration is the firmware's: a preset saved to the card is found in its presets folder instead
    if (top_->writable()) return true;
    if (error) *error = "the package is read-only";
    return false;
}

std::unique_ptr<IFileWriter> OverlayFileSource::create(const std::string& path, std::string* error) {
    uint64_t size = 0;
    if (base_->fileSize(path, size)) {
        if (error) *error = path + " already exists";
        return nullptr;
    }
    return top_->create(path, error);
}

std::unique_ptr<IFileWriter> OverlayFileSource::reopen(const std::string& path, std::string* error) {
    if (!onlyInBase(path, error)) return nullptr;
    return top_->reopen(path, error);
}

bool OverlayFileSource::onlyInBase(const std::string& path, std::string* error) {
    uint64_t size = 0;
    if (top_->fileSize(path, size) || !base_->fileSize(path, size)) return true;
    if (error) *error = path + " is part of the firmware's package";
    return false;
}

bool OverlayFileSource::remove(const std::string& path, std::string* error) {
    if (!onlyInBase(path, error)) return false;
    return top_->remove(path, error);
}

bool OverlayFileSource::rename(const std::string& from, const std::string& to, std::string* error) {
    uint64_t size = 0;
    if (base_->fileSize(to, size)) {
        if (error) *error = to + " already exists";
        return false;
    }
    if (!onlyInBase(from, error)) return false;
    return top_->rename(from, to, error);
}

}  // namespace jamzero::config
