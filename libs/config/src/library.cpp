#include "jamzero/config/library.hpp"

#include <algorithm>

#include "jamzero/config/paths.hpp"

namespace jamzero::config {

namespace {

// Depth-first walk; files of a folder come before its subfolders
void walk(IFileSource& source, const std::string& root, const std::string& folder, unsigned depth, const std::vector<std::string>& extensions,
          size_t maxFiles, std::vector<LibraryFile>& out, bool& truncated, const std::vector<std::string>& skip = {}) {
    const std::string dir = folder.empty() ? root : root.empty() ? folder : root + "/" + folder;
    std::vector<std::string> names;
    if (source.list(dir, names, nullptr)) {
        for (const std::string& name : names) {
            const auto ext = std::find_if(extensions.begin(), extensions.end(), [&](const std::string& e) { return hasExtension(name, e) && name.size() > e.size(); });
            if (ext == extensions.end()) continue;
            if (out.size() >= maxFiles) {
                truncated = true;
                return;
            }
            out.push_back({dir.empty() ? name : dir + "/" + name, name.substr(0, name.size() - ext->size()), folder});
        }
    }
    if (depth >= kMaxLibraryDepth) return;
    std::vector<std::string> folders;
    if (!source.listFolders(dir, folders, nullptr)) return;
    for (const std::string& sub : folders) {
        if (dir.empty() && std::find(skip.begin(), skip.end(), sub) != skip.end()) continue;
        walk(source, root, folder.empty() ? sub : folder + "/" + sub, depth + 1, extensions, maxFiles, out, truncated);
        if (truncated) return;
    }
}

}  // namespace

std::vector<LibraryFile> listLibrary(IFileSource& source, const std::string& root, const std::vector<std::string>& extensions, size_t maxFiles,
                                     bool* truncated) {
    std::vector<LibraryFile> out;
    bool cut = false;
    walk(source, root, "", 0, extensions, maxFiles, out, cut);
    std::stable_sort(out.begin(), out.end(), [](const LibraryFile& a, const LibraryFile& b) {
        return a.folder != b.folder ? a.folder < b.folder : a.name < b.name;
    });
    if (truncated) *truncated = cut;
    return out;
}

std::vector<LibraryFile> listMedia(IFileSource& source, size_t maxFiles, bool* truncated) {
    std::vector<LibraryFile> out;
    bool cut = false;
    walk(source, "", "", 0, {".mp3", ".wav"}, maxFiles, out, cut, {kModelsFolder, kImpulsesFolder, kPresetsFolder});
    std::stable_sort(out.begin(), out.end(), [](const LibraryFile& a, const LibraryFile& b) {
        return a.folder != b.folder ? a.folder < b.folder : a.name < b.name;
    });
    if (truncated) *truncated = cut;
    return out;
}

std::string libraryFolderOf(const std::string& path, const std::string& root) {
    const std::string prefix = root + "/";
    if (path.compare(0, prefix.size(), prefix) != 0) return {};
    const size_t slash = path.rfind('/');
    return slash < prefix.size() ? std::string() : path.substr(prefix.size(), slash - prefix.size());
}

}  // namespace jamzero::config
