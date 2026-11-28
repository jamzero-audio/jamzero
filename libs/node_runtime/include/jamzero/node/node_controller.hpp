#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "jamzero/config/file_source.hpp"
#include "jamzero/config/package.hpp"
#include "jamzero/node/mode_profile.hpp"
#include "jamzero/node/node_host.hpp"
#include "jamzero/node/settings_store.hpp"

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

    // Validates the package (schemas, models, impulse responses, memory), builds the audio graph of
    // its mode and activates it. On failure nothing changes and the report explains why.
    bool importPackage(std::shared_ptr<config::IFileSource> source, std::string* error = nullptr);

    // Single entry point for every control surface; selecting a preset, room or mode prepares first and only
    // reports success once the new configuration is active
    domain::CommandStatus submit(const domain::Command& command);

    // Control/service thread: decodes ahead for the track player and refreshes its state in the device; call every
    // few milliseconds (it never waits for imports or commands)
    void servicePlayer();
    // Control/service thread: analyses what the tuner heard and publishes the note; call every few milliseconds
    void serviceTuner();
    // Everything the service thread does: the player and the tuner
    void service();

    // The preset as it is edited now (saved document, chosen files and every effect row); false without a guitar chain. Lets a
    // plugin keep unsaved edits in its host's project.
    bool editedPreset(config::PresetDoc& out) const;
    // Puts an edited document back on the active preset (same id; the edits stay unsaved); false with a reason, nothing changed
    bool restoreEditedPreset(const config::PresetDoc& doc, std::string* error = nullptr);

    bool hasConfiguration() const;
    domain::DeviceMode mode() const;
    std::string room() const;
    // The remote control settings of the imported package (defaults before an import)
    config::ControlSettings controlSettings() const;
    const config::PackageReport& report() const { return report_; }
    const std::string& lastError() const { return lastError_; }
    ControllerStats stats() const;

private:
    // Builds and starts an instance; no state of the controller is modified
    std::shared_ptr<NodeInstance> build(const config::LoadedPackage& package, domain::DeviceMode mode, const std::string& room,
                                        int32_t presetIndex, const std::shared_ptr<player::TrackPlayer>& track, std::string* error);
    void carryState(const domain::DeviceState& previous, domain::Device& next);
    domain::CommandStatus rebuild(domain::DeviceMode mode, const std::string& room);
    domain::CommandStatus selectPreset(const domain::Command& command);
    // Applies an edited effect to the running chain
    domain::CommandStatus editEffect(const domain::Command& command, const std::shared_ptr<NodeInstance>& current);
    // Puts another effect type on a stage row, adds or removes a stage
    domain::CommandStatus editEffectType(const domain::Command& command, const std::shared_ptr<NodeInstance>& current);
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
    // Starts or stops the backing track
    domain::CommandStatus playTrack(const domain::Command& command);
    domain::CommandStatus stopTrack();
    // Jumps inside the running track
    domain::CommandStatus seekTrack(const domain::Command& command);
    // Copies the state of a player into a device
    void publishPlayer(domain::Device& device, const std::shared_ptr<player::TrackPlayer>& track);
    // Writes the current mode, preset and room to the store (control thread, never the audio thread)
    void saveSettings();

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

    mutable std::mutex mutex_;
    std::shared_ptr<config::IFileSource> source_;
    std::unique_ptr<config::LoadedPackage> package_;
    domain::DeviceMode mode_ = domain::DeviceMode::Guitar;
    std::string room_;
    // The preset being edited: the saved document with the model, cabinet and amp knobs chosen since (the other edits live
    // in the device's effect rows)
    config::PresetDoc working_;
    config::PackageReport report_;
    std::string lastError_;
    ControllerStats stats_;
};

}  // namespace jamzero::node
