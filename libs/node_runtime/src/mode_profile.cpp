#include "jamzero/node/mode_profile.hpp"

#include <algorithm>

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

bool buildModePlan(const config::LoadedPackage& package, const ModeOptions& options, ModePlan& out, std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        return false;
    };
    const config::DeviceConfig& cfg = package.config;
    const domain::DeviceMode mode = options.mode;
    const bool guitar = mode == domain::DeviceMode::Guitar || mode == domain::DeviceMode::Jam;
    if (guitar && cfg.presets.empty()) return fail(std::string(domain::deviceModeName(mode)) + " mode needs a preset");
    if (options.captureChannels == 0) return fail("the platform input has no channels");

    const config::RoomConfig* room = options.room.empty() ? nullptr : cfg.findRoom(options.room);
    if (!options.room.empty() && room == nullptr && !cfg.rooms.empty()) return fail("unknown room '" + options.room + "'");

    ModePlan plan;
    NodeConfig& nc = plan.config;
    nc.nodeId = options.nodeId;
    nc.name = cfg.name;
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
    if (mode == domain::DeviceMode::Jam) {
        // Jam trades robustness for latency: shallow jitter buffer and a short retransmission window
        nc.aoo.sinkLatencySeconds = std::min(nc.aoo.sinkLatencySeconds, 0.005);
        nc.aoo.resendBufferSeconds = 0.1;
        // ... and lower still when the measured link allows it (5 ms is the start value and the ceiling)
        nc.aoo.adaptiveLatency = true;
    }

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
        // Jam monitors the player locally without any network round trip; elsewhere it is a setting
        in.monitor = mode == domain::DeviceMode::Jam ? true : cfg.monitor.local;
        in.gainDb = 0.0f;

        SendStreamConfig send;
        send.busInputId = kLocalInputId;
        send.aooStreamId = kLocalSendStreamId;
        if (guitar) send.channels = 1;  // the room hears the mean of the two sides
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
    // our stream (mono in Guitar and Jam), at the level it has locally.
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

    // Remote streams: always heard in Audio/Monitor/Jam, optional in Guitar mode
    const bool hearRemote = mode == domain::DeviceMode::Guitar ? cfg.monitor.remote : true;
    if (hearRemote) {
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
    }

    // Room members found on the local network fill the "auto" receive slots in the order of the room
    for (const auto& p : peers) {
        if (!p.discover) continue;
        nc.discovery.room = room->id;
        nc.discovery.port = p.port;
        nc.discovery.instance = options.instanceId;
        nc.discovery.sendStreamId = hasLocal ? kLocalSendStreamId : 0;
        nc.discovery.localSinks.push_back(hearRemote ? p.receiveSink : 0);
    }

    // Controller-visible state
    for (const auto& ref : cfg.presets) {
        std::string name = ref.id;
        for (size_t i = 0; i < package.presets.size(); ++i) {
            if (package.presets[i].id == ref.id) name = package.presets[i].name;
        }
        nc.presets.push_back({ref.id, name, ref.folder});
    }
    nc.presetIndex = cfg.presetIndex(cfg.activePresetId);
    for (const auto& r : cfg.rooms) nc.rooms.push_back({r.id, r.name});
    nc.roomIndex = -1;
    for (size_t i = 0; i < cfg.rooms.size(); ++i) {
        if (cfg.rooms[i].id == options.room) nc.roomIndex = static_cast<int32_t>(i);
    }

    out = std::move(plan);
    return true;
}

}  // namespace jamzero::node
