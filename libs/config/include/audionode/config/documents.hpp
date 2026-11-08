#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "audionode/config/limits.hpp"
#include "audionode/domain/command.hpp"
#include "audionode/guitar/guitar_chain.hpp"
#include "audionode/guitar/neural_model.hpp"

namespace audionode::config {

// Version of every JSON document this firmware understands
constexpr uint32_t kSchemaVersion = 1;

// --- manifest.json: the list of files that make up a package, with sizes and hashes ---

struct ManifestFile {
    std::string path;
    uint64_t size = 0;
    std::string sha256;  // 64 lowercase hex digits
};

struct Manifest {
    uint32_t schemaVersion = 0;
    std::string name;
    std::string version;
    std::vector<ManifestFile> files;

    const ManifestFile* find(const std::string& path) const;
};

// --- config.json: device settings, mode, rooms, UI ---

struct AudioSettings {
    uint32_t sampleRate = 48000;
    uint32_t bitDepth = 24;  // on-wire PCM depth: 16, 24 or 32 (float)
    uint32_t blockFrames = 64;
    float outputGainDb = 0.0f;
    bool limiterEnabled = true;
    float limiterCeilingDb = -0.5f;
};

struct PresetRef {
    std::string id;
    std::string path;
};

// One remote participant of a room: where our audio goes and which local sink receives theirs
struct PeerConfig {
    std::string name;
    std::string address;  // "a.b.c.d:port"
    uint32_t ipv4 = 0;
    uint16_t port = 0;
    bool hasSend = false;
    uint32_t sendSink = 0;  // sink id on the peer that receives our stream
    bool hasReceive = false;
    uint32_t receiveSink = 0;  // local sink id the peer sends to
    uint32_t channels = 1;
    float gainDb = 0.0f;
    bool muted = false;
    float pan = 0.0f;
};

struct RoomConfig {
    std::string id;
    std::string name;
    std::vector<PeerConfig> peers;
};

struct AooSettings {
    std::string room;  // id of the room to join; empty = standalone
    bool autoJoin = true;
    double latencyMs = 10.0;  // jitter buffer depth
    bool resend = true;
};

struct MonitorSettings {
    bool local = true;   // hear the local input in the headphones
    bool remote = true;  // hear remote streams
};

struct UiSettings {
    uint32_t brightnessPercent = 80;
    uint32_t screenTimeoutSeconds = 60;  // 0 = never
    std::string theme = "dark";
};

struct DeviceConfig {
    uint32_t schemaVersion = 0;
    std::string name = "Audio Node";
    domain::DeviceMode mode = domain::DeviceMode::Guitar;
    AudioSettings audio;
    std::vector<PresetRef> presets;
    std::string activePresetId;  // empty when the package has no presets
    AooSettings aoo;
    MonitorSettings monitor;
    std::vector<RoomConfig> rooms;
    UiSettings ui;

    int32_t presetIndex(const std::string& id) const;
    const RoomConfig* findRoom(const std::string& id) const;
};

// --- presets/<id>.json: one guitar sound ---

struct PresetDoc {
    uint32_t schemaVersion = 0;
    std::string id;
    std::string name;
    std::string modelPath;  // empty = no amplifier model
    guitar::ActivationMode activation = guitar::ActivationMode::Fast;
    std::string impulsePath;  // empty = no cabinet
    bool impulseNormalize = false;
    guitar::GuitarPreset settings;  // trim, gate, enabled processors, EQ, output gain
};

// Strict parsers: unknown keys, wrong types, out-of-range values, oversized or too deeply nested text are all
// rejected. On failure `error` holds a JSON-pointer style location such as "/audio/block_frames: ...".
bool parseManifest(std::string_view text, const PackageLimits& limits, Manifest& out, std::string* error);
bool parseDeviceConfig(std::string_view text, const PackageLimits& limits, DeviceConfig& out, std::string* error);
bool parsePreset(std::string_view text, const PackageLimits& limits, PresetDoc& out, std::string* error);

}  // namespace audionode::config
