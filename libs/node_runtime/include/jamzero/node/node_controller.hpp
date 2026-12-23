#pragma once

#include <array>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "jamzero/config/file_source.hpp"
#include "jamzero/config/package.hpp"
#include "jamzero/config/prepared_preset.hpp"
#include "jamzero/dsp/stage_effect.hpp"
#include "jamzero/node/mode_profile.hpp"
#include "jamzero/node/node_host.hpp"
#include "jamzero/node/settings_store.hpp"
#include "jamzero/player/recorder.hpp"

namespace jamzero::node {

struct ControllerSettings {
    uint16_t nodeId = 0;
    uint32_t instanceId = 0;  // random per boot for local-network discovery (0: derived from the clock)
    std::string costUnit = "cycles";
    uint64_t deadlineTicks = 0;
    config::PackageLimits limits;
    // Mode forced instead of the one in config.json (used by simulation scenarios and tests)
    bool overrideMode = false;
    domain::DeviceMode mode = domain::DeviceMode::Guitar;
    // Remembers the last mode, preset and room across reboots; applied on the first import after boot only. May be null.
    std::shared_ptr<ISettingsStore> store;
    // Called on the control thread each time a mode becomes active (import, mode or room change): the platform sets what the
    // mode needs from the hardware, such as the shield's input impedance (instrumentInput). May be empty.
    std::function<void(domain::DeviceMode)> onModeActive;
    // The platform writes recordings from a thread of its own (serviceRecorder), so a slow or failing card cannot stall the
    // track decoder and the tuner; false: service() writes them too
    bool recorderThread = false;
    // Brings the media card back after a write error (the P4 remounts it); a recording then goes on in the same file with a gap.
    // Empty: a write error ends the recording.
    std::function<bool()> recoverMedia;
    // Recorder ring in frames (power of two): what a card may stall for without losing audio (131072 = 2.7 s at 48 kHz)
    uint32_t recorderRingFrames = 131072;
    // Where audio files are played from and recordings written to (the P4's microSD card while its package is in flash).
    // Null: the package's own source.
    std::shared_ptr<config::IFileSource> media;
    // The node has a network: rooms can be made and joined on it (a plugin has none)
    bool rooms = true;
    uint16_t roomPort = kDefaultRoomPort;  // the UDP port of the node, where the announces of its rooms go
    // Room server (host[:port], jamzero-relay) where rooms also meet across networks, unless the package names one;
    // empty: local network only (the simulators)
    std::string roomServer;
    // Handshakes of encrypted rooms on a thread of their own (devices and computers); false: on the network thread (the
    // deterministic simulator)
    bool securityThread = false;
    // The jitter buffer's depth measured on the link (AooSessionConfig::adaptiveLatency). AoO stamps its pings with the
    // computer's clock, not the simulated one: the simulator turns it off so a run gives the same output every time
    bool adaptiveLatency = true;
    // The audio device may ask for several blocks in a row (a computer's sound card; AooSessionConfig::devicePackets)
    bool devicePackets = false;
    // The sequence file of the preset is read again every second, so an edit is heard while the song plays (a computer; a device
    // reads it again when the song starts). onSequence tells each change: its error, or empty when it was taken
    bool watchSequence = false;
    std::function<void(const std::string& path, const std::string& error)> onSequence;
    // Random numbers for new room codes; empty: the platform's cryptographic random source
    std::function<uint32_t()> random;
    // Whether the network link is up (any thread; called from the network thread): down, a node in a room reports NoLink
    // instead of Connecting. Empty: the link is not known (the desktop).
    std::function<bool()> linkUp;
    // Called around the building of a node, its guitar chain left out (true, then false; control thread): the platform may take
    // the memory from elsewhere. The previous node still runs then, so both are in memory. Empty: nothing to do
    std::function<void(bool building)> onNodeBuild;
    // Shows the device's own screen turned by 180 degrees or not (control thread, once at the first import with the saved
    // choice, then on each SetScreenTurned). Empty: the screen cannot be turned (no screen, or a window on a computer)
    std::function<void(bool turned)> onScreenTurned;
    // The audio files and recordings belong on a card that is not there (`media` is not set): the Player says so
    bool cardMissing = false;
    // Stage guard: a stage is refused (Overloaded) when the measured load plus its cost would pass loadLimit. Both are
    // fractions of a block; negative means not known, and an empty function turns the guard off (a computer's CPU)
    std::function<float()> audioLoad;                     // the audio thread's load now, smoothed over about half a second
    std::function<float(dsp::StageType type)> stageLoad;  // what a stage of this type costs on this platform
    float loadLimit = 0.80f;                              // ASSUMED: leaves room for the blocks slower than the mean
};

struct ControllerStats {
    uint64_t imports = 0;
    uint64_t importFailures = 0;
    uint64_t modeChanges = 0;
    uint64_t roomChanges = 0;
    uint64_t presetChanges = 0;
    uint64_t failedCommands = 0;
    uint64_t settingsSaveFailures = 0;
    uint64_t presetsSaved = 0;  // overwrite and clone
};

// Control-side owner of the active configuration: imports packages, switches modes, rooms and presets.
// Everything is prepared off the audio thread and activated atomically; any failure keeps the previous
// configuration running. One control thread at a time (calls are serialized internally).
class NodeController {
public:
    NodeController(NodeHost& host, IAudioInput& input, network::IPacketTransport& transport, const IClock& clock,
                   ControllerSettings settings = {}, metrics::TraceBuffer* trace = nullptr);
    // Detaches the recorder from the host's output (stop the audio before destroying a controller whose host outlives it)
    ~NodeController();

    // Validates the package (schemas, models, impulse responses, memory), builds the audio graph of
    // its mode and activates it. On failure nothing changes and the report explains why.
    bool importPackage(std::shared_ptr<config::IFileSource> source, std::string* error = nullptr);

    // Single entry point for every control surface; selecting a preset, room or mode prepares first and only
    // reports success once the new configuration is active
    domain::CommandStatus submit(const domain::Command& command);

    // Control/service thread: decodes ahead for the track player and refreshes its state in the device; call every
    // few milliseconds (it never waits for imports or commands)
    void servicePlayer();
    // Writes what was recorded since the last call to the card (only needed with ControllerSettings::recorderThread)
    void serviceRecorder();
    // Control/service thread: analyses what the tuner heard and publishes the note; call every few milliseconds
    void serviceTuner();
    // Everything the service thread does: the player and the tuner
    void service();

    // Any thread: the node's global IPv6 addresses (with its UDP port), announced to the room's members as other paths to
    // us; kept for the nodes built later (a mode, preset or room change)
    void setIpv6Addresses(std::vector<network::Endpoint> addresses);

    // The preset as it is edited now (saved document, chosen files and every effect row); false without a guitar chain. Lets a
    // plugin keep unsaved edits in its host's project.
    bool editedPreset(config::PresetDoc& out) const;
    // Puts an edited document back on the active preset (same id; the edits stay unsaved); false with a reason, nothing changed
    bool restoreEditedPreset(const config::PresetDoc& doc, std::string* error = nullptr);
    // Adds a preset that comes from outside the package to its list (or replaces the one of the same id) and chooses it, without
    // unsaved edits: a revert brings this document back. False with a reason, nothing changed. Its file is not written.
    bool openPreset(const config::PresetDoc& doc, std::string* error = nullptr);

    bool hasConfiguration() const;
    domain::DeviceMode mode() const;
    std::string room() const;
    // The remote control settings of the imported package (defaults before an import)
    config::ControlSettings controlSettings() const;
    const config::PackageReport& report() const { return report_; }
    const std::string& lastError() const { return lastError_; }
    ControllerStats stats() const;

private:
    // Builds and starts an instance; no state of the controller is modified. `keep`: the instance whose guitar chain it takes
    // over as it is, with its unsaved edits (null: a chain is made for the preset)
    std::shared_ptr<NodeInstance> build(config::LoadedPackage& package, domain::DeviceMode mode, const std::string& room,
                                        int32_t presetIndex, const std::shared_ptr<player::TrackPlayer>& track, std::string* error,
                                        const NodeInstance* keep = nullptr);
    void carryState(const domain::DeviceState& previous, domain::Device& next);
    domain::CommandStatus rebuild(domain::DeviceMode mode, const std::string& room);
    domain::CommandStatus selectPreset(const domain::Command& command);
    // Applies an edited effect to the running chain
    domain::CommandStatus editEffect(const domain::Command& command, const std::shared_ptr<NodeInstance>& current);
    // Puts another effect type on a stage row, adds or removes a stage
    domain::CommandStatus editEffectType(const domain::Command& command, const std::shared_ptr<NodeInstance>& current);
    // The stage guard (ControllerSettings::audioLoad): Ok, or Overloaded when running `adding` in place of `removing` would
    // pass the load limit
    domain::CommandStatus guardStage(dsp::StageType adding, dsp::StageType removing);
    // Moves a stage one place towards the input or the output
    domain::CommandStatus moveEffect(const domain::Command& command, const std::shared_ptr<NodeInstance>& current);
    // Puts another model or cabinet file (or none) in the edited preset
    domain::CommandStatus setChainFile(const domain::Command& command, const std::shared_ptr<NodeInstance>& current);
    // Lists the library and the preset files again
    domain::CommandStatus rescanLibrary(const std::shared_ptr<NodeInstance>& current);
    // The edited preset becomes the saved one at the device's preset index; publishes the library and the chain files
    void resetWorking(domain::Device& device);
    // Writes the edited settings over the selected preset or as a new one
    domain::CommandStatus savePreset(const domain::Command& command, const std::shared_ptr<NodeInstance>& current);
    // Adds the preset file of the command to the saved presets
    domain::CommandStatus importPreset(const domain::Command& command, const std::shared_ptr<NodeInstance>& current);
    // Starts or stops the backing track
    domain::CommandStatus playTrack(const domain::Command& command);
    // Keeps the sequence of a preset just installed
    void takeSequence(NodeInstance& instance, config::PreparedPreset& prepared);
    // Reads the sequence file again and hands it to the chain when its text changed; a broken one leaves the old one playing
    void reloadSequence(NodeInstance& instance);
    // The sequencers of the chain follow the player only while it has the audio file of the sequence,
    // which then plays at the level the sequence gives
    void followSong(NodeInstance& instance);
    // After a preset was chosen: starts its song, or stops the one of the preset before
    void startSong(const std::shared_ptr<NodeInstance>& current, const std::string& previousFile);
    domain::CommandStatus stopTrack();
    // Jumps inside the running track
    domain::CommandStatus seekTrack(const domain::Command& command);
    // Copies the state of a player into a device
    void publishPlayer(domain::Device& device, const std::shared_ptr<player::TrackPlayer>& track);
    // Loop on or off for the track player
    domain::CommandStatus setTrackLoop(const domain::Command& command);
    // Starts recording to the next numbered file, or stops and lists it
    domain::CommandStatus record(const domain::Command& command, const std::shared_ptr<NodeInstance>& current);
    // Renames or deletes a recording
    domain::CommandStatus editRecording(const domain::Command& command, const std::shared_ptr<NodeInstance>& current);
    // Lists the audio files again and publishes them when they changed (the playing track keeps its place by path)
    void refreshTracks(domain::Device& device);
    // Copies the recorder's state into a device
    void publishRecorder(domain::Device& device);
    // Where audio files live: the media source when there is one, else the package
    config::IFileSource& media() const { return settings_.media ? *settings_.media : *source_; }
    // Writes the current mode, preset and room, the rooms the device remembers and the player name to the store (control thread)
    void saveSettings();
    // Room commands: make, join, rename, forget and leave rooms of the device, and the player name
    domain::CommandStatus roomCommand(const domain::Command& command, const std::shared_ptr<NodeInstance>& current);
    // Publishes the room list, the active room and the player name in a device
    void publishRooms(domain::Device& device);

    NodeHost& host_;
    IAudioInput& input_;
    network::IPacketTransport& transport_;
    const IClock& clock_;
    ControllerSettings settings_;
    metrics::TraceBuffer* trace_;

    // Track player of the active package; never held while waiting for the audio side
    mutable std::mutex playerMutex_;
    std::shared_ptr<player::TrackPlayer> player_;
    int32_t trackIndex_ = -1;
    std::string trackPath_;  // file of trackIndex_, which follows it when the list changes
    // Records what leaves for the device (the host's output tap); made once a writable place for files is known, then kept
    // for the life of the controller (the audio thread holds a plain pointer to it)
    std::shared_ptr<player::Recorder> recorder_;
    uint32_t recorderRate_ = 48000;
    bool recordable_ = false;  // the media source of the active package can be written to

    mutable std::mutex mutex_;
    std::shared_ptr<config::IFileSource> source_;
    std::unique_ptr<config::LoadedPackage> package_;
    domain::DeviceMode mode_ = domain::DeviceMode::Guitar;
    std::string room_;
    std::vector<SavedRoom> deviceRooms_;  // rooms made or joined on the device, most recent first
    std::array<uint8_t, 32> deviceSecret_{};  // drawn once and saved with the settings (member ids in encrypted rooms)
    bool deviceSecretSet_ = false;
    std::string playerName_ = "JamZero";
    std::mutex ipv6Mutex_;
    std::vector<network::Endpoint> ipv6Addresses_;
    bool screenTurned_ = false;
    bool settingsLoaded_ = false;  // the store was read (first import)
    // The preset being edited: the saved document with the model, cabinet and amp knobs chosen since (the other edits live
    // in the device's effect rows)
    config::PresetDoc working_;
    config::PackageReport report_;
    std::string lastError_;
    float guardPending_ = 0.0f;  // what the stages accepted in the last 2 s add, which the smoothed load may not show yet
    uint64_t sequenceReadAt_ = 0;  // clock time the watched sequence was last looked at (under mutex_)
    uint64_t guardAt_ = 0;       // clock time of the last stage accepted
    ControllerStats stats_;
};

}  // namespace jamzero::node
