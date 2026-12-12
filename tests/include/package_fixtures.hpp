#pragma once

#include <map>
#include <string>
#include <vector>

#include "jamzero/config/file_source.hpp"
#include "guitar_fixtures.hpp"

namespace jamzero::testing {

// Builds an in-memory configuration package
class PackageBuilder {
public:
    config::MemoryFileSource source;

    void add(const std::string& path, const std::string& text) { source.add(path, text); }
    void addBytes(const std::string& path, std::vector<uint8_t> bytes) { source.add(path, std::move(bytes)); }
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

// NAM A2-Lite + long cabinet, unity gains
inline const char* kCrunchPreset = R"({
  "schema_version": 1, "id": "crunch", "name": "Crunch",
  "model": {"path": "models/crunch-amp.json"},
  "cabinet": {"path": "impulses/crunch-cab.wav"},
  "gate": {"threshold_db": -55},
  "processors": {"gate": true}
})";

// A preset on a model that has knobs (the synthetic FIR amp profile): two knobs set here, the others as the profile has them
inline const char* kKnobAmpPreset = R"({
  "schema_version": 1, "id": "crunch", "name": "Crunch",
  "model": {"path": "models/crunch-amp.json", "knobs": {"gain": 3, "volume": -6}},
  "output_gain_db": -12
})";

// Two presets built from the shipped guitar fixtures. Both amps are the NAM A2-Lite network (a .nam file is JSON: the
// loader goes by the content, so the names stay .json)
inline void makeStandardPackage(PackageBuilder& pkg) {
    pkg.add("config.json", kStandardConfig);
    pkg.add("presets/clean.json", kCleanPreset);
    pkg.add("presets/crunch.json", kCrunchPreset);
    pkg.add("models/clean-amp.json", loadFixtureText("nam_a2_lite.nam"));
    pkg.add("models/crunch-amp.json", loadFixtureText("nam_a2_lite.nam"));
    pkg.addBytes("impulses/clean-cab.wav", loadFixtureBytes("cab_ir_short.wav"));
    pkg.addBytes("impulses/crunch-cab.wav", loadFixtureBytes("cab_ir_long.wav"));
}

// The standard package with its second preset on the FIR amp profile (no separate cabinet: the profile has its own)
inline void makeKnobAmpPackage(PackageBuilder& pkg) {
    makeStandardPackage(pkg);
    pkg.add("presets/crunch.json", kKnobAmpPreset);
    pkg.add("models/crunch-amp.json", loadFixtureText("fir_amp_crunch.json"));
}

}  // namespace jamzero::testing
