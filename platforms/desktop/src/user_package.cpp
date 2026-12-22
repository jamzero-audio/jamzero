#include "jamzero/desktop/user_package.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "jamzero_factory.h"

namespace jamzero::desktop {

namespace fs = std::filesystem;

namespace {

constexpr const char* kConfig = R"({
  "schema_version": 1,
  "device": {"name": "JamZero", "mode": "guitar"},
  "audio": {"sample_rate": 48000, "bit_depth": 24, "block_frames": 64, "output_gain_db": 0},
  "preset": {"id": "clean", "path": "presets/clean.json"},
  "presets": [{"id": "clean", "path": "presets/clean.json"}],
  "aoo": {"room": "", "auto_join": false},
  "rooms": []
}
)";

// No amp and no cabinet: the dry guitar through the gate, EQ and levels, until a model is dropped into models/
constexpr const char* kCleanPreset = R"({
  "schema_version": 1, "id": "clean", "name": "Clean",
  "input_trim_db": 0, "output_gain_db": 0,
  "processors": {"gate": false}
}
)";

bool writeNew(const fs::path& path, const char* text, std::string* error) {
    std::error_code ec;
    if (fs::exists(path, ec)) return true;
    std::ofstream file(path);
    file << text;
    if (!file) {
        if (error) *error = path.string() + ": cannot write";
        return false;
    }
    return true;
}

}  // namespace

std::string defaultUserPackageDir() {
    // The application data folder of each system. Not ~/Documents: macOS guards it, and the sandboxed process an Audio Unit host
    // loads plugins in (GarageBand, Logic) may not read it and cannot ask the user. The UI's folder button shows the folder.
#if defined(_WIN32)
    const char* appData = std::getenv("APPDATA");
    return (fs::path(appData ? appData : ".") / "JamZero").string();
#elif defined(__APPLE__)
    const char* home = std::getenv("HOME");
    return (fs::path(home ? home : ".") / "Library" / "Application Support" / "JamZero").string();
#else
    const char* data = std::getenv("XDG_DATA_HOME");
    const char* home = std::getenv("HOME");
    return ((data && *data ? fs::path(data) : fs::path(home ? home : ".") / ".local" / "share") / "jamzero").string();
#endif
}

bool ensureUserPackage(const std::string& dir, std::string* error) {
    std::error_code ec;
    for (const char* sub : {"presets", "models", "impulses", "sequences", "tracks", "recordings"}) {
        fs::create_directories(fs::path(dir) / sub, ec);
        if (ec) {
            if (error) *error = dir + ": cannot create the " + sub + " folder";
            return false;
        }
    }
    if (fs::exists(fs::path(dir) / "config.json", ec)) return true;
    return writeNew(fs::path(dir) / "presets" / "clean.json", kCleanPreset, error) && writeNew(fs::path(dir) / "config.json", kConfig, error);
}

std::shared_ptr<config::IFileSource> factoryPackage() {
    auto package = std::make_shared<config::MemoryFileSource>();
    for (const FactoryFile& f : kFactoryFiles) package->add(f.path, std::vector<uint8_t>(f.data, f.data + f.size));
    return package;
}

}  // namespace jamzero::desktop
