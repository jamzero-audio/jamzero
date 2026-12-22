#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "jamzero/domain/command.hpp"

namespace jamzero::domain {

// NoLink: in a room, but the platform reports its network link down (an Ethernet cable unplugged)
enum class ConnectionState : uint8_t { Disconnected, Connecting, Connected, Failed, NoLink };

const char* connectionStateName(ConnectionState state) noexcept;

struct PresetInfo {
    std::string id;
    std::string name;
    std::string folder;  // subfolder of the presets folder, "Blues/Live"; "" at its root
    bool factory = false;  // comes with JamZero: always there, an edit is saved as a copy
};

// A file of the library (amp models, cabinet impulse responses) the edited preset can use
struct LibraryItem {
    std::string path;    // package path, the value of SetModel / SetCabinet
    std::string name;    // file name without its extension
    std::string folder;  // subfolder of the library folder; "" at its root
};

// A room the node can join. A room made or joined on the device has a code (the id is the code in lower case) and an optional
// local name; a room of the package (fixed addresses, used by the simulators and benches) has neither.
struct RoomInfo {
    std::string id;
    std::string name;  // what a list shows: the local name, else the formatted code, else the package's name
    std::string code;  // "7E1F2A9C" for a room made or joined on the device; empty for a package room
    std::string localName;  // the name given on this device ("" = none)
};

// One audio file found on the card (id is its package path)
struct TrackInfo {
    std::string id;
    std::string name;
    std::string folder;      // folder of the file in the package ("" = its root, "recordings", "tracks/Blues")
    bool recording = false;  // in the recordings folder: it can be renamed and deleted
};

enum class PlaybackState : uint8_t { Stopped, Playing, Finished };

const char* playbackStateName(PlaybackState state) noexcept;

// What the track player is doing; refreshed by the control side about ten times a second
struct PlayerState {
    PlaybackState state = PlaybackState::Stopped;
    int32_t trackIndex = -1;       // track being played or last played; -1 = none
    uint32_t positionMs = 0;
    uint32_t durationMs = 0;       // 0 = unknown
    bool durationExact = false;    // false: estimated from the bitrate
    uint64_t underruns = 0;        // audio blocks the decoder was late for
    std::string error;             // last track that could not be opened
    bool loop = false;             // the track starts again when it ends

    bool operator==(const PlayerState& o) const noexcept {
        return state == o.state && trackIndex == o.trackIndex && positionMs == o.positionMs && durationMs == o.durationMs &&
               durationExact == o.durationExact && underruns == o.underruns && error == o.error && loop == o.loop;
    }
};

// What the recorder is doing; refreshed by the service side about ten times a second
struct RecorderState {
    bool available = false;  // the card can be written to
    bool recording = false;
    std::string path;        // file being written, or the last one
    uint32_t elapsedMs = 0;  // length of the current (or last) recording
    uint32_t droppedMs = 0;  // audio lost because the card was too slow
    std::string error;       // why the last recording failed
    bool cardMissing = false;  // the device plays and records on a card, and none was mounted at boot

    bool operator==(const RecorderState& o) const noexcept {
        return available == o.available && recording == o.recording && path == o.path && elapsedMs == o.elapsedMs &&
               droppedMs == o.droppedMs && error == o.error && cardMissing == o.cardMissing;
    }
};

// Per-stream mix settings
struct StreamState {
    StreamId id = 0;
    std::string name;
    float gainDb = 0.0f;
    bool muted = false;
    bool remote = false;  // received from a peer in the room (false for local inputs and the track player)
    bool present = true;  // a slot of a room found on the local network has a member in it (false while it waits for one)
};

// Static limits of the device; commands are validated against them
struct DeviceCapabilities {
    uint32_t supportedModes = 0x7;  // bitmask of 1 << DeviceMode
    uint32_t maxPresets = 128;
    uint32_t maxRooms = 16;
    uint32_t maxStreams = 32;
    float minVolumeDb = -60.0f;
    float maxVolumeDb = 6.0f;
    float minGainDb = -24.0f;
    float maxGainDb = 24.0f;

    bool supportsMode(DeviceMode m) const noexcept { return static_cast<unsigned>(m) < 32u && ((supportedModes >> static_cast<unsigned>(m)) & 1u); }
};

// One adjustable value of an effect
struct EffectParamState {
    std::string name;
    std::string unit;
    float min = 0.0f;
    float max = 1.0f;
    float step = 1.0f;
    float value = 0.0f;
    std::vector<std::string> labels;  // names of the values min, min + step, ... (a choice); empty = a number
    std::string key;                  // stable name within its effect ("gain", "tempo", "threshold"): `<effect>.<key>` addresses it
};

// An effect a stage can hold
struct EffectTypeInfo {
    std::string id;
    std::string name;          // "Dual delay"
    std::string category;      // family id: "drive", "delay", "pitch"
    std::string categoryName;  // "Delay"
    std::string model;         // name inside the family: "Dual"
};

// Where a row of the effects list sits
enum class EffectZone : uint8_t { Fixed, BeforeAmp, AfterAmp };

// One row of the effects list of the active preset: a fixed stage of the guitar chain, a free stage or an empty "add" row
struct EffectState {
    std::string id;
    std::string name;
    std::string type;    // slot rows: the effect type id, empty for an "add" row; the id for fixed stages
    bool slot = false;   // the effect type of this row can be chosen
    bool toggleable = false;
    bool enabled = true;
    std::vector<EffectParamState> params;
    int mainParams = 0;  // a control surface shows this many parameters first and the rest on request (0 = no such split)
    EffectZone zone = EffectZone::Fixed;  // slot rows: before or after the amp
    int position = 0;                     // slot rows: place in the zone (an "add" row is after the stages)
    // A list of steps (the sequencer): the parameter that counts the used ones and the first step; -1 = none
    int stepCountParam = -1;
    int firstStepParam = -1;
};

// The guitar tuner: `available` when the node has a guitar input to listen to, `active` while it listens
struct TunerState {
    bool available = false;
    bool active = false;
    bool voiced = false;       // a note is being heard
    int note = 0;              // 0..11, C = 0
    int octave = 0;            // scientific pitch notation
    float cents = 0.0f;        // -50..50 from the note, negative = flat
    float frequencyHz = 0.0f;
    float referenceHz = 440.0f;  // frequency of A4

    bool operator==(const TunerState& o) const noexcept {
        return available == o.available && active == o.active && voiced == o.voiced && note == o.note && octave == o.octave &&
               cents == o.cents && frequencyHz == o.frequencyHz && referenceHz == o.referenceHz;
    }
};

// Value type describing everything the UI and the audio side need to know
struct DeviceState {
    std::string playerName = "JamZero";  // what the other musicians of the room see for this device
    bool roomsEditable = false;          // rooms can be made, joined, renamed and forgotten here (a node with a network)
    bool screenTurnable = false;         // the device's own screen can be shown the other way up (SetScreenTurned)
    bool screenTurned = false;           // it is: turned by 180 degrees
    DeviceMode mode = DeviceMode::Guitar;
    std::vector<PresetInfo> presets;
    int32_t presetIndex = -1;
    std::vector<RoomInfo> rooms;
    int32_t roomIndex = -1;
    ConnectionState connection = ConnectionState::Disconnected;
    float volumeDb = 0.0f;
    bool muted = false;
    float inputGainDb = 0.0f;
    std::vector<StreamState> streams;
    std::vector<EffectState> effects;  // empty without a guitar chain
    std::vector<EffectTypeInfo> effectTypes;  // what a free stage can hold
    bool presetModified = false;       // effects were edited and not saved yet
    bool presetsWritable = false;      // saving and cloning presets is possible (the package is on a writable card)
    std::vector<LibraryItem> models;   // amp models found in the package (empty without a guitar chain)
    std::vector<LibraryItem> cabinets; // cabinet impulse responses found in the package
    std::string modelPath;             // model of the edited preset; "" = none
    std::string cabinetPath;           // impulse response of the edited preset; "" = none
    std::vector<TrackInfo> tracks;     // backing tracks on the card; empty hides the player
    PlayerState player;
    RecorderState recorder;
    TunerState tuner;
    uint64_t revision = 0;

    const StreamState* findStream(StreamId id) const noexcept;
};

// Failed: the command was valid but the new configuration could not be prepared; the previous one stays active
// Overloaded: refused because the audio thread would run out of time (a stage that does not fit the processing budget)
enum class CommandStatus : uint8_t { Ok, Clamped, InvalidArgument, UnknownStream, Unsupported, Failed, Overloaded };

const char* commandStatusName(CommandStatus status) noexcept;

inline bool isAccepted(CommandStatus s) noexcept { return s == CommandStatus::Ok || s == CommandStatus::Clamped; }

// Owns the device state; validates commands and publishes immutable snapshots
class Device {
public:
    // Called after a command has been committed; must not call apply()
    using Listener = std::function<void(const Command&, const DeviceState&)>;

    Device(DeviceState initial, DeviceCapabilities capabilities = {});

    // Thread-safe; validates, applies and publishes a new snapshot
    CommandStatus apply(const Command& command);

    // Thread-safe; updates state owned by the network layer
    void setConnectionState(ConnectionState state);
    // Thread-safe; a room member took a slot (present, with the name it announces) or left it (back to `name`, absent)
    void setStreamPeer(StreamId id, std::string name, bool present);
    // Thread-safe; replaces the rooms the node knows, the active one, the player name and whether rooms can be edited
    void setRooms(std::vector<RoomInfo> rooms, int32_t roomIndex, std::string playerName, bool editable);
    // Thread-safe; whether the device's screen can be turned, and whether it is
    void setScreen(bool turnable, bool turned);

    // Thread-safe; replaces the effects of the active preset (a preset was loaded or saved: nothing is modified)
    void setEffects(std::vector<EffectState> effects, bool modified = false);
    // Thread-safe; sets the effect types the stages can hold (fixed for the life of the node)
    void setEffectTypes(std::vector<EffectTypeInfo> types);
    // Thread-safe; tells whether presets can be saved
    void setPresetsWritable(bool writable);
    // Thread-safe; replaces the track list (the player state is reset)
    void setTracks(std::vector<TrackInfo> tracks);
    // Thread-safe; publishes the player state when it differs from the current one
    void setPlayer(const PlayerState& player);
    // Thread-safe; publishes the recorder state when it differs from the current one
    void setRecorder(const RecorderState& recorder);
    // Thread-safe; tells whether the node has something to tune (fixed for the life of the node)
    void setTunerAvailable(bool available, float referenceHz);
    // Thread-safe; publishes what the tuner hears. Ignored while the tuner is off, so a late reading cannot reopen it
    void setTunerReading(const TunerState& reading);
    // Thread-safe; replaces the preset list after one was added, and the selected index
    void setPresets(std::vector<PresetInfo> presets, int32_t presetIndex);
    // Thread-safe; replaces the model and impulse response lists (nothing published when they are the same)
    void setLibrary(std::vector<LibraryItem> models, std::vector<LibraryItem> cabinets);
    // Thread-safe; the model and impulse response the edited preset uses, with its effects (a changed model changes the knobs)
    void setChainFiles(std::string modelPath, std::string cabinetPath, std::vector<EffectState> effects, bool modified);

    // Thread-safe immutable snapshot of the current state
    std::shared_ptr<const DeviceState> snapshot() const;

    const DeviceCapabilities& capabilities() const noexcept { return capabilities_; }

    // Registers a listener; call before commands start flowing
    void addListener(Listener listener);

private:
    void publish(DeviceState&& next);

    DeviceCapabilities capabilities_;
    mutable std::mutex mutex_;
    std::shared_ptr<const DeviceState> state_;
    std::vector<Listener> listeners_;
};

}  // namespace jamzero::domain
