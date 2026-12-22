#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "jamzero/config/limits.hpp"
#include "jamzero/domain/command.hpp"
#include "jamzero/guitar/guitar_chain.hpp"
#include "jamzero/guitar/neural_model.hpp"

namespace jamzero::config {

// Version of every JSON document this firmware understands
constexpr uint32_t kSchemaVersion = 1;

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
    std::string folder;       // subfolder of presets/ the file sits in ("" at its root); set when the package is loaded
    bool discovered = false;  // found in the presets folder, not listed in config.json
    bool factory = false;     // comes with JamZero (IFileSource::factory): never written over
};

// One remote participant of a room: where our audio goes and which local sink receives theirs
struct PeerConfig {
    std::string name;
    std::string address;  // "a.b.c.d:port", or "auto:port" for a peer found on the local network
    bool discover = false;  // "auto:port": ipv4 is 0 and port is the room's announce port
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
    std::string code;  // a room made or joined on the device: its code, the key of its encryption (empty: a package room, plain)
    std::vector<PeerConfig> peers;
};

struct AooSettings {
    std::string room;  // id of the room to join; empty = standalone
    bool autoJoin = true;
    double latencyMs = 10.0;  // jitter buffer depth
    bool resend = true;
    // Room server ("host" or "host:port") where the members of an "auto" room meet across networks; absent: the node's
    // default (the device: relay.jamzero.audio), empty: local network only
    bool serverSet = false;
    std::string server;
};

struct MonitorSettings {
    bool local = true;   // hear the local input in the headphones
    bool remote = true;  // ignored (read for older packages): the room is always heard
};

struct UiSettings {
    uint32_t brightnessPercent = 80;
    uint32_t screenTimeoutSeconds = 60;  // 0 = never
    std::string theme = "dark";
};

// Remote control (JSON-RPC over TCP, see libs/control): open to the local network unless a password is set
struct ControlSettings {
    uint16_t port = 9001;   // 0 = no control server
    std::string password;   // empty = none (local addresses only)
};

struct DeviceConfig {
    uint32_t schemaVersion = 0;
    std::string name = "JamZero";
    domain::DeviceMode mode = domain::DeviceMode::Guitar;
    AudioSettings audio;
    std::vector<PresetRef> presets;
    std::string activePresetId;  // empty when the package has no presets
    AooSettings aoo;
    MonitorSettings monitor;
    std::vector<RoomConfig> rooms;
    UiSettings ui;
    ControlSettings control;

    int32_t presetIndex(const std::string& id) const;
    const RoomConfig* findRoom(const std::string& id) const;
};

// --- presets/<id>.json: one guitar sound ---

struct PresetDoc {
    uint32_t schemaVersion = 0;
    std::string id;
    std::string name;
    std::string modelPath;  // empty = no amplifier model
    std::string impulsePath;  // empty = no cabinet
    bool impulseNormalize = false;
    std::string sequencePath;  // song the sequencers follow (see sequence.hpp); empty = none
    bool sequenceAutoplay = true;  // its audio file plays when the preset is chosen
    guitar::GuitarPreset settings;  // trim, gate, enabled processors, EQ, output gain
};

// Strict parsers: unknown keys, wrong types, out-of-range values, oversized or too deeply nested text are all
// rejected. On failure `error` holds a JSON-pointer style location such as "/audio/block_frames: ...".
bool parseDeviceConfig(std::string_view text, const PackageLimits& limits, DeviceConfig& out, std::string* error);
bool parsePreset(std::string_view text, const PackageLimits& limits, PresetDoc& out, std::string* error);

}  // namespace jamzero::config
