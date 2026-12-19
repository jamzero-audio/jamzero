#pragma once

#include <array>
#include <string>

#include "jamzero/config/package.hpp"
#include "jamzero/node/audio_node.hpp"
#include "jamzero/node/settings_store.hpp"

namespace jamzero::node {

// Bus input ids used by every mode profile; the UI and commands address streams by these ids
constexpr audiobus::StreamId kLocalInputId = 1;       // guitar or line input
constexpr audiobus::StreamId kTrackInputId = domain::kTrackStreamId;       // track player (stereo; mixed into the stream sent to the room)
constexpr audiobus::StreamId kFirstPeerInputId = 100;  // peer N of the room is kFirstPeerInputId + N
constexpr uint32_t kLocalSendStreamId = 1;             // AoO source id of the local input
// A room made or joined on the device holds this many other musicians, found on the local network (4 players in all; the P4's
// mixing capacity beyond 2 is not measured)
constexpr size_t kRoomSlots = 3;
constexpr uint16_t kDefaultRoomPort = 9000;
constexpr size_t kMaxDeviceRooms = 12;       // rooms a device remembers (the oldest one is forgotten for a new one)  // where the announces of those rooms go (the AoO port)

// The room configuration of a room made or joined on the device: kRoomSlots "auto" receive slots on `port`
config::RoomConfig makeDeviceRoom(const SavedRoom& room, uint16_t port);
// What the device state lists: the package's rooms, then those made or joined on the device
std::vector<domain::RoomInfo> roomList(const config::DeviceConfig& cfg, const std::vector<SavedRoom>& deviceRooms);

// The local input of a mode is a guitar (the shield's Hi-Z instrument input, about 1 Mohm at 0 dB) in the modes that run the
// guitar chain, and a line source (12 kohm behind the attenuator) in the others
inline bool instrumentInput(domain::DeviceMode mode) noexcept {
    return mode == domain::DeviceMode::Guitar;
}

struct ModeOptions {
    domain::DeviceMode mode = domain::DeviceMode::Guitar;
    std::string room;                // effective room id; empty = standalone
    uint16_t nodeId = 0;
    uint32_t instanceId = 0;         // random per boot, tells this node's announces from the others' (0: derived at prepare)
    uint32_t captureChannels = 2;    // channels delivered by the platform input
    std::string costUnit = "cycles";
    uint64_t deadlineTicks = 0;
    bool player = false;             // the node has a track player (files to play or a card to record to), besides package tracks
    std::vector<SavedRoom> deviceRooms;  // rooms made or joined on the device, listed after the package's
    uint16_t roomPort = kDefaultRoomPort;
    bool roomsEditable = false;      // the device can make and join rooms (it has a network)
    std::string playerName = "JamZero";
    std::string roomServer;          // host[:port] where "auto" rooms also meet across networks; empty: local network only
    std::array<uint8_t, 32> deviceSecret{};  // see DiscoveryConfig
    bool securityThread = false;
    bool adaptiveLatency = true;     // see ControllerSettings::adaptiveLatency
    bool devicePackets = false;       // see ControllerSettings::devicePackets
};

// Audio graph of one operating mode derived from validated configuration
struct ModePlan {
    NodeConfig config;
    bool guitarChain = false;  // the local input runs through the amplifier chain
};

// The four modes are configuration profiles of the same firmware:
//  - Guitar:  guitar in -> amp -> cabinet -> output, sent to the room; remote streams optional.
//  - Audio:   line in -> room, room -> output; no neural processing.
//  - Monitor: room streams only, per stream level control, never sends.
//  - Jam:     guitar chain with local monitoring, remote mix and a low-latency AoO configuration.
bool buildModePlan(const config::LoadedPackage& package, const ModeOptions& options, ModePlan& out, std::string* error);

}  // namespace jamzero::node
