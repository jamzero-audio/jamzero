#pragma once

#include <string>

#include "jamzero/config/package.hpp"
#include "jamzero/node/audio_node.hpp"

namespace jamzero::node {

// Bus input ids used by every mode profile; the UI and commands address streams by these ids
constexpr audiobus::StreamId kLocalInputId = 1;       // guitar or line input
constexpr audiobus::StreamId kTrackInputId = domain::kTrackStreamId;       // track player (stereo; mixed into the stream sent to the room)
constexpr audiobus::StreamId kFirstPeerInputId = 100;  // peer N of the room is kFirstPeerInputId + N
constexpr uint32_t kLocalSendStreamId = 1;             // AoO source id of the local input

// The local input of a mode is a guitar (the shield's Hi-Z instrument input, about 1 Mohm at 0 dB) in the modes that run the
// guitar chain, and a line source (12 kohm behind the attenuator) in the others
inline bool instrumentInput(domain::DeviceMode mode) noexcept {
    return mode == domain::DeviceMode::Guitar || mode == domain::DeviceMode::Jam;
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
