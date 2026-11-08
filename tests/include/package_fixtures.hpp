#pragma once

#include <map>
#include <string>
#include <vector>

#include "audionode/config/file_source.hpp"
#include "audionode/config/sha256.hpp"
#include "guitar_fixtures.hpp"

namespace audionode::testing {

// Builds an in-memory configuration package: add files, then write a manifest that lists them with real hashes
class PackageBuilder {
public:
    config::MemoryFileSource source;

    void add(const std::string& path, const std::string& text) {
        source.add(path, text);
        paths_.push_back(path);
    }
    void addBytes(const std::string& path, std::vector<uint8_t> bytes) {
        source.add(path, std::move(bytes));
        paths_.push_back(path);
    }

    // Lists every added file; call again after changing a file to refresh sizes and hashes
    void writeManifest(const std::string& extraFileEntries = "") {
        std::string files;
        for (const auto& path : paths_) {
            const auto* bytes = source.find(path);
            if (!bytes) continue;
            if (!files.empty()) files += ",";
            files += "{\"path\":\"" + path + "\",\"size\":" + std::to_string(bytes->size()) + ",\"sha256\":\"" +
                     config::sha256Hex(bytes->data(), bytes->size()) + "\"}";
        }
        if (!extraFileEntries.empty()) files += (files.empty() ? "" : ",") + extraFileEntries;
        source.add("manifest.json", "{\"schema_version\":1,\"name\":\"test\",\"version\":\"1.0\",\"files\":[" + files + "]}");
    }

private:
    std::vector<std::string> paths_;
};

inline const char* kStandardConfig = R"({
  "schema_version": 1,
  "device": {"name": "Guitar Node A", "mode": "guitar"},
  "audio": {"sample_rate": 48000, "bit_depth": 24, "block_frames": 64, "output_gain_db": -6},
  "preset": {"id": "clean", "path": "presets/clean.json"},
  "presets": [
    {"id": "clean", "path": "presets/clean.json"},
    {"id": "crunch", "path": "presets/crunch.json"}
  ],
  "aoo": {"room": "studio", "auto_join": true, "latency_ms": 10},
  "monitor": {"local": true, "remote": true},
  "rooms": [{"id": "studio", "name": "Studio", "peers": [
    {"name": "bass", "address": "10.0.0.2:9000", "send_sink": 1, "receive_sink": 11, "gain_db": -3},
    {"name": "drums", "address": "10.0.0.3:9000", "receive_sink": 12, "channels": 2, "pan": 0.2}
  ]}],
  "ui": {"brightness_percent": 70, "theme": "dark"}
})";

inline const char* kCleanPreset = R"({
  "schema_version": 1, "id": "clean", "name": "Clean",
  "model": {"path": "models/clean-amp.json"},
  "cabinet": {"path": "impulses/clean-cab.wav", "normalize": true},
  "input_trim_db": -2, "output_gain_db": -3,
  "processors": {"gate": false}
})";

// Matches the golden chain fixture: lstm16 + long cabinet, unity gains
inline const char* kCrunchPreset = R"({
  "schema_version": 1, "id": "crunch", "name": "Crunch",
  "model": {"path": "models/crunch-amp.json"},
  "cabinet": {"path": "impulses/crunch-cab.wav"},
  "gate": {"threshold_db": -55},
  "processors": {"gate": true}
})";

// Two presets built from the shipped guitar fixtures
inline void makeStandardPackage(PackageBuilder& pkg) {
    pkg.add("config.json", kStandardConfig);
    pkg.add("presets/clean.json", kCleanPreset);
    pkg.add("presets/crunch.json", kCrunchPreset);
    pkg.add("models/clean-amp.json", loadFixtureText("amp_lstm8.json"));
    pkg.add("models/crunch-amp.json", loadFixtureText("amp_lstm16.json"));
    pkg.addBytes("impulses/clean-cab.wav", loadFixtureBytes("cab_ir_short.wav"));
    pkg.addBytes("impulses/crunch-cab.wav", loadFixtureBytes("cab_ir_long.wav"));
    pkg.writeManifest();
}

}  // namespace audionode::testing
