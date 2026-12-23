#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "jamzero/domain/command.hpp"
#include "jamzero/domain/device.hpp"

namespace jamzero::node {
class NodeController;
class NodeHost;
}  // namespace jamzero::node

namespace jamzero::control {

// The control model of a node (see "Control protocol" in AGENTS.md): every controller, local (screen, footswitches) or remote
// (JSON-RPC), drives a node through Api with stable identifiers; Api turns them into domain commands for the node's controller.

// Why a request was refused (the command statuses, plus an identifier that names nothing)
enum class Error { None, UnknownId, InvalidArgument, UnknownStream, Unsupported, Failed, Overloaded };
const char* errorName(Error e) noexcept;

struct Result {
    domain::CommandStatus status = domain::CommandStatus::Ok;  // meaningful when error is None
    Error error = Error::None;
    bool ok() const noexcept { return error == Error::None; }
    static Result from(domain::CommandStatus status) noexcept;
    static Result unknownId() noexcept { return {domain::CommandStatus::InvalidArgument, Error::UnknownId}; }
};

// How the node is doing: audio deadlines and the room
struct Health {
    bool available = false;
    uint64_t deadlineMisses = 0;  // audio blocks that took longer than the block period
    uint64_t blocksDropped = 0;   // network blocks lost or late
    double packetLossPercent = 0.0;
    uint32_t activePeers = 0;
    uint32_t activeStreams = 0;
    bool operator==(const Health& o) const noexcept {
        return available == o.available && deadlineMisses == o.deadlineMisses && blocksDropped == o.blocksDropped &&
               packetLossPercent == o.packetLossPercent && activePeers == o.activePeers && activeStreams == o.activeStreams;
    }
};

// What Api drives: the node controller of this device, or a stand-in in tests
class Target {
public:
    virtual ~Target() = default;
    virtual std::shared_ptr<const domain::DeviceState> state() = 0;
    virtual domain::CommandStatus submit(const domain::Command& command) = 0;
    virtual domain::DeviceCapabilities capabilities() = 0;
    virtual Health health() { return {}; }
};

// Target of a node running on this device (its host's active instance and its controller)
class NodeTarget final : public Target {
public:
    NodeTarget(node::NodeHost& host, node::NodeController& controller) : host_(host), controller_(controller) {}
    std::shared_ptr<const domain::DeviceState> state() override;
    domain::CommandStatus submit(const domain::Command& command) override;
    domain::DeviceCapabilities capabilities() override;
    Health health() override;

private:
    node::NodeHost& host_;
    node::NodeController& controller_;
};

// --- Identifiers (pure functions of a state) ---

// Row of the effects list named by `address`: "trim", "gate", "amp", "cab", "eq", "output", "pre.N" / "post.N" (1-based place
// in the zone; the place after the last stage is the zone's "add" row) or "stage:<type>" (the first stage of that type); -1 if none
int findEffect(const domain::DeviceState& state, std::string_view address);
// The address of a row: its id for a fixed stage, "pre.N" / "post.N" for a free one
std::string effectAddress(const domain::DeviceState& state, int row);
// Row and parameter of "<effect>.<key>" ("amp.gain", "pre.1.tempo", "gate.threshold"); false if either is unknown
bool findParam(const domain::DeviceState& state, std::string_view address, int& row, int& param);
// Index of a preset, room or track by id; -1 if none
int findPreset(const domain::DeviceState& state, std::string_view id);
int findRoom(const domain::DeviceState& state, std::string_view id);
int findTrack(const domain::DeviceState& state, std::string_view id);

// --- Description (what any node of this firmware can do, independent of its state) ---

struct ParamDescription {
    std::string key, name, unit;
    float min = 0.0f, max = 1.0f, step = 1.0f, def = 0.0f;
    std::vector<std::string> labels;  // names of the values of a choice; empty = a number
    std::string description;          // what it does
    bool hasDefault = true;           // false for the amp's knobs: their values come from the model file
};

struct EffectDescription {
    std::string id, name, category, categoryName, model;  // category and model: effect types only
    std::vector<ParamDescription> params;    // the amp's are those of an amp profile; another model has none: see the state
    std::string description;                 // what it does and when to use it
    std::string inspiredBy;                  // the real pedal or sound it takes after; empty = our own design
};

struct Description {
    int protocol = 1;
    std::vector<std::string> modes;          // the modes this node supports
    domain::DeviceCapabilities capabilities;
    std::vector<EffectDescription> fixed;    // trim, gate, amp, cab, eq, output
    std::vector<EffectDescription> types;    // what a free stage can hold
};

// --- The API ---

class Api {
public:
    explicit Api(Target& target) : target_(target) {}

    Description describe();
    std::shared_ptr<const domain::DeviceState> state() { return target_.state(); }
    Health health() { return target_.health(); }

    Result setMode(std::string_view mode);
    Result selectPreset(std::string_view id);
    Result selectRoom(std::string_view id);
    Result createRoom(std::string_view name);                    // a new code; the name is local and optional
    Result joinRoom(std::string_view code);                      // "7E1F-2A9C", dashes and case ignored
    Result renameRoom(std::string_view id, std::string_view name);  // rooms of the device only; empty name = the code
    Result forgetRoom(std::string_view id);                      // rooms of the device only
    Result leaveRoom();
    Result setPlayerName(std::string_view name);
    Result setScreenTurned(bool turned);                         // the device's own screen turned by 180 degrees
    Result setVolume(float db);
    Result setMute(bool muted);
    Result setGain(float db);
    Result setStreamGain(domain::StreamId stream, float db);
    Result setStreamMute(domain::StreamId stream, bool muted);
    Result enableEffect(std::string_view effect, bool enabled);
    Result setParam(std::string_view param, float value);
    Result setEffectType(std::string_view effect, std::string_view type);  // empty type: remove the stage
    Result moveEffect(std::string_view effect, int delta);
    Result savePreset();
    Result importPreset(std::string_view json);                  // a preset file, added to the saved ones
    Result clonePreset(std::string_view name);
    Result setModel(std::string_view path);    // empty: none
    Result setCabinet(std::string_view path);  // empty: none
    Result rescanLibrary();
    Result playTrack(std::string_view id);
    Result stopTrack();
    Result seekTrack(int positionMs);
    Result setTrackLoop(bool loop);
    Result record(bool start);
    Result renameTrack(std::string_view id, std::string_view name);  // recordings only; name without folder or extension
    Result deleteTrack(std::string_view id);                         // recordings only
    Result setTuner(bool active);

private:
    Result submit(const domain::Command& command) { return Result::from(target_.submit(command)); }

    Target& target_;
};

}  // namespace jamzero::control
