#include "jamzero/node/mode_profile.hpp"

#include <algorithm>

#include "jamzero/domain/room_code.hpp"

namespace jamzero::node {

namespace {

network::PcmBitDepth wireDepth(uint32_t bits) {
    switch (bits) {
        case 16: return network::PcmBitDepth::Int16;
        case 32: return network::PcmBitDepth::Float32;
        default: return network::PcmBitDepth::Int24;
    }
}

}  // namespace

std::vector<domain::RoomInfo> roomList(const config::DeviceConfig& cfg, const std::vector<SavedRoom>& deviceRooms) {
    std::vector<domain::RoomInfo> rooms;
    for (const auto& r : cfg.rooms) rooms.push_back({r.id, r.name, {}, {}});
    for (const auto& r : deviceRooms) {
        rooms.push_back({domain::roomIdForCode(r.code), r.name.empty() ? domain::formatRoomCode(r.code) : r.name, r.code, r.name});
    }
    return rooms;
}

config::RoomConfig makeDeviceRoom(const SavedRoom& room, uint16_t port) {
    config::RoomConfig r;
    r.id = domain::roomIdForCode(room.code);
    r.code = room.code;
    r.name = room.name.empty() ? domain::formatRoomCode(room.code) : room.name;
    for (size_t i = 0; i < kRoomSlots; ++i) {
        config::PeerConfig p;
        p.name = "Player " + std::to_string(i + 2);
        p.address = "auto:" + std::to_string(port);
        p.discover = true;
        p.port = port;
        p.hasReceive = true;
        p.receiveSink = static_cast<uint32_t>(i + 1);
        p.channels = 2;  // every node sends stereo (a mono stream is copied to both sides)
        r.peers.push_back(std::move(p));
    }
    return r;
}

bool buildModePlan(const config::LoadedPackage& package, const ModeOptions& options, ModePlan& out, std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        return false;
    };
    const config::DeviceConfig& cfg = package.config;
    const domain::DeviceMode mode = options.mode;
    const bool guitar = mode == domain::DeviceMode::Guitar;
    if (guitar && cfg.presets.empty()) return fail(std::string(domain::deviceModeName(mode)) + " mode needs a preset");
    if (options.captureChannels == 0) return fail("the platform input has no channels");

    // The package's rooms, then those made or joined on the device
    std::vector<config::RoomConfig> deviceRooms;
    for (const SavedRoom& r : options.deviceRooms) deviceRooms.push_back(makeDeviceRoom(r, options.roomPort));
    const config::RoomConfig* room = options.room.empty() ? nullptr : cfg.findRoom(options.room);
    for (const auto& r : deviceRooms) {
        if (room == nullptr && !options.room.empty() && r.id == options.room) room = &r;
    }
    if (!options.room.empty() && room == nullptr && (!cfg.rooms.empty() || !deviceRooms.empty())) {
        return fail("unknown room '" + options.room + "'");
    }

    ModePlan plan;
    NodeConfig& nc = plan.config;
    nc.clockInstance = options.instanceId;
    nc.nodeId = options.nodeId;
    nc.name = cfg.name;
    nc.playerName = options.playerName;
    nc.roomsEditable = options.roomsEditable;
    nc.mode = mode;
    nc.sampleRate = cfg.audio.sampleRate;
    nc.blockFrames = cfg.audio.blockFrames;
    nc.captureChannels = options.captureChannels;
    nc.costUnit = options.costUnit;
    nc.deadlineTicks = options.deadlineTicks;
    nc.routing.masterGainDb = cfg.audio.outputGainDb;
    nc.routing.limiterEnabled = cfg.audio.limiterEnabled;
    nc.routing.limiterCeilingDb = cfg.audio.limiterCeilingDb;

    nc.aoo.bitDepth = wireDepth(cfg.audio.bitDepth);
    nc.aoo.sinkLatencySeconds = cfg.aoo.latencyMs * 1e-3;
    nc.aoo.resendEnabled = cfg.aoo.resend;
    // Every mode plays live with the room (Audio and Monitor too): a shallow jitter buffer and a short retransmission window
    // (it only matters while streams are received: without a room nothing goes through the network)
    nc.aoo.sinkLatencySeconds = std::min(nc.aoo.sinkLatencySeconds, 0.005);
    nc.aoo.resendBufferSeconds = 0.1;
    // ... and lower still when the measured link allows it (5 ms is the start value and the ceiling)
    nc.aoo.adaptiveLatency = options.adaptiveLatency;
    nc.aoo.devicePackets = options.devicePackets;
    if (options.devicePackets) nc.aoo.rxRingBlocks = nc.aoo.txRingBlocks = 48;  // room for packets of 20 ms and more

    // Local input
    const bool hasLocal = mode != domain::DeviceMode::Monitor;
    std::vector<config::PeerConfig> peers;
    if (room) peers = room->peers;
    if (hasLocal) {
        audiobus::InputSpec in;
        in.id = kLocalInputId;
        in.name = guitar ? "Guitar" : "Line";
        in.origin = audiobus::InputOrigin::Local;
        // The guitar chain is stereo after a stereo effect: a mono capture feeds a two-channel input
        in.channels = guitar ? 2u : std::min<uint32_t>(2u, options.captureChannels);
        // A guitarist always hears the guitar locally, without any network round trip; elsewhere it is a setting
        in.monitor = guitar ? true : cfg.monitor.local;
        in.gainDb = 0.0f;

        SendStreamConfig send;
        send.busInputId = kLocalInputId;
        send.aooStreamId = kLocalSendStreamId;
        // Stereo in every mode: the chain's stereo effects and a stereo track reach the room as they are heard here
        bool discovered = false;
        for (const auto& p : peers) {
            if (p.discover) discovered = true;  // sent to whatever sink each member reserves for us (DiscoveryConfig)
            else if (p.hasSend) send.destinations.push_back({network::Endpoint{p.ipv4, p.port}, p.sendSink});
        }
        in.sendToNetwork = !send.destinations.empty() || discovered;
        nc.routing.inputs.push_back(in);
        nc.localInputs.push_back({kLocalInputId, 0, guitar ? 1u : 0u});
        nc.inputTrimStream = kLocalInputId;
        if (in.sendToNetwork) nc.sendStreams.push_back(std::move(send));
        plan.guitarChain = guitar;
        if (guitar) nc.tunerInputId = kLocalInputId;  // the tuner listens to the guitar before any gain or effect
    }

    // Track player: present whenever there are files to play or a card to record to, in every mode. The room hears it inside
    // our stream (mono in Guitar), at the level it has locally.
    if (options.player || !package.tracks.empty()) {
        audiobus::InputSpec in;
        in.id = kTrackInputId;
        in.name = "Track";
        in.origin = audiobus::InputOrigin::Local;
        in.channels = 2;
        in.monitor = true;
        in.sendToNetwork = false;
        nc.routing.inputs.push_back(in);
        nc.trackInputId = kTrackInputId;
        for (SendStreamConfig& send : nc.sendStreams) send.mixInputId = kTrackInputId;
    }

    // Remote streams: the room is always heard
    for (size_t i = 0; i < peers.size(); ++i) {
        const auto& p = peers[i];
        if (!p.hasReceive) continue;
        audiobus::InputSpec in;
        in.id = kFirstPeerInputId + static_cast<audiobus::StreamId>(i);
        in.name = p.name.empty() ? "Peer " + std::to_string(i + 1) : p.name;
        in.origin = audiobus::InputOrigin::Network;
        in.channels = p.channels;
        in.gainDb = p.gainDb;
        in.muted = p.muted;
        in.pan = p.pan;
        nc.routing.inputs.push_back(in);
        nc.receiveStreams.push_back({p.receiveSink, p.channels, in.id});
    }

    // Room members found on the local network fill the "auto" receive slots in the order of the room
    for (size_t i = 0; i < peers.size(); ++i) {
        const auto& p = peers[i];
        if (!p.discover) continue;
        nc.discovery.room = room->id;
        nc.discovery.port = p.port;
        nc.discovery.instance = options.instanceId;
        nc.discovery.sendStreamId = hasLocal ? kLocalSendStreamId : 0;
        nc.discovery.playerName = options.playerName;
        nc.discovery.server = cfg.aoo.serverSet ? cfg.aoo.server : options.roomServer;
        nc.discovery.code = room->code;
        nc.discovery.deviceSecret = options.deviceSecret;
        nc.discovery.securityThread = options.securityThread;
        nc.discovery.localSinks.push_back(p.hasReceive ? p.receiveSink : 0);
        nc.discovery.slotInputs.push_back(p.hasReceive ? kFirstPeerInputId + static_cast<audiobus::StreamId>(i) : 0);
    }

    // Controller-visible state
    for (const auto& ref : cfg.presets) {
        std::string name = ref.id;
        for (size_t i = 0; i < package.presets.size(); ++i) {
            if (package.presets[i].id == ref.id) name = package.presets[i].name;
        }
        nc.presets.push_back({ref.id, name, ref.folder, ref.factory});
    }
    nc.presetIndex = cfg.presetIndex(cfg.activePresetId);
    nc.rooms = roomList(cfg, options.deviceRooms);
    nc.roomIndex = -1;
    for (size_t i = 0; i < nc.rooms.size(); ++i) {
        if (!options.room.empty() && nc.rooms[i].id == options.room && nc.roomIndex < 0) nc.roomIndex = static_cast<int32_t>(i);
    }

    out = std::move(plan);
    return true;
}

}  // namespace jamzero::node
