#pragma once

#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace jamzero::config {

// A file written in pieces (a recording): created under its final name, appended to, its start rewritten (a header with sizes)
class IFileWriter {
public:
    virtual ~IFileWriter() = default;
    virtual bool append(const uint8_t* data, size_t size) = 0;
    // Writes at `offset` (at most the file size), over what is there and past the end; the next append still goes to the end
    virtual bool overwrite(uint64_t offset, const uint8_t* data, size_t size) = 0;
    // Pushes what was written to the medium, so a power cut loses at most what came after
    virtual bool flush() = 0;
    // Flushes and closes; false when anything failed since the file was created
    virtual bool close() = 0;
};

// Writer over a C stream (desktop and P4 alike); `sync` runs after each flush (fsync on platforms that have it)
class StdioFileWriter final : public IFileWriter {
public:
    StdioFileWriter(std::FILE* file, std::function<bool(std::FILE*)> sync = nullptr) : file_(file), sync_(std::move(sync)) {}
    ~StdioFileWriter() override { close(); }
    bool append(const uint8_t* data, size_t size) override;
    bool overwrite(uint64_t offset, const uint8_t* data, size_t size) override;
    bool flush() override;
    bool close() override;

private:
    std::FILE* file_;
    std::function<bool(std::FILE*)> sync_;
    bool ok_ = true;
};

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

    // The files that come with the product (the factory presets and their models), which nothing hides, changes or deletes; null when there are none
    virtual IFileSource* factory() { return nullptr; }

    // Creates a new file to write in pieces (folders created on the way); refuses a file that exists. Read-only sources refuse.
    virtual std::unique_ptr<IFileWriter> create(const std::string& path, std::string* error) {
        (void)path;
        if (error) *error = "this package is read-only";
        return nullptr;
    }
    // Opens an existing file to write into it again (nothing truncated); read-only sources refuse
    virtual std::unique_ptr<IFileWriter> reopen(const std::string& path, std::string* error) {
        (void)path;
        if (error) *error = "this package is read-only";
        return nullptr;
    }
    // Deletes a file
    virtual bool remove(const std::string& path, std::string* error) {
        (void)path;
        if (error) *error = "this package is read-only";
        return false;
    }
    // Renames a file; refuses a target that exists. Both paths are package paths.
    virtual bool rename(const std::string& from, const std::string& to, std::string* error) {
        (void)from;
        (void)to;
        if (error) *error = "this package is read-only";
        return false;
    }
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
    // Every file held, sorted by path
    std::vector<std::string> paths() const {
        std::vector<std::string> out;
        for (const auto& entry : files_) out.push_back(entry.first);
        return out;
    }

    bool fileSize(const std::string& path, uint64_t& size) override;
    bool read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) override;
    bool readRange(const std::string& path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string* error) override;
    bool list(const std::string& dir, std::vector<std::string>& names, std::string* error) override;
    bool listFolders(const std::string& dir, std::vector<std::string>& names, std::string* error) override;
    bool write(const std::string& path, const std::vector<uint8_t>& data, std::string* error) override;
    bool writable() const override { return true; }
    std::unique_ptr<IFileWriter> create(const std::string& path, std::string* error) override;
    std::unique_ptr<IFileWriter> reopen(const std::string& path, std::string* error) override;
    bool remove(const std::string& path, std::string* error) override;
    bool rename(const std::string& from, const std::string& to, std::string* error) override;

    // Test hook: makes every write fail, as a full or pulled card would
    void failWrites(bool fail) { failWrites_ = fail; }

private:
    bool failWrites_ = false;
    std::map<std::string, std::vector<uint8_t>> files_;
};

// Two sources seen as one package: what comes with the product (`base`: the package in flash, or in the app) and the user's
// files (`top`: the microSD card, the user's folder). The files of `base` always stay: one of the same name in `top` never hides
// them, and they cannot be written, removed or renamed. A folder lists both; everything new goes to `top`. A write to a file
// named in `dropped` (config.json: the pedal's configuration stays the firmware's) is accepted and ignored.
// The library and the presets of the card are read when they are listed or chosen: nothing is copied.
class OverlayFileSource final : public IFileSource {
public:
    OverlayFileSource(std::shared_ptr<IFileSource> base, std::shared_ptr<IFileSource> top, std::vector<std::string> dropped = {"config.json"})
        : base_(std::move(base)), top_(std::move(top)), dropped_(std::move(dropped)) {}

    bool fileSize(const std::string& path, uint64_t& size) override;
    bool read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) override;
    bool readRange(const std::string& path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string* error) override;
    bool list(const std::string& dir, std::vector<std::string>& names, std::string* error) override;
    bool listFolders(const std::string& dir, std::vector<std::string>& names, std::string* error) override;
    bool write(const std::string& path, const std::vector<uint8_t>& data, std::string* error) override;
    bool writable() const override { return top_->writable(); }
    IFileSource* factory() override { return base_.get(); }
    std::unique_ptr<IFileWriter> create(const std::string& path, std::string* error) override;
    std::unique_ptr<IFileWriter> reopen(const std::string& path, std::string* error) override;
    bool remove(const std::string& path, std::string* error) override;
    bool rename(const std::string& from, const std::string& to, std::string* error) override;

private:
    bool inBase(const std::string& path) const;
    // The source a file is read from
    IFileSource& reader(const std::string& path);
    // Refuses to change a file of the base
    bool changeable(const std::string& path, std::string* error);

    std::shared_ptr<IFileSource> base_;
    std::shared_ptr<IFileSource> top_;
    std::vector<std::string> dropped_;
};

}  // namespace jamzero::config
