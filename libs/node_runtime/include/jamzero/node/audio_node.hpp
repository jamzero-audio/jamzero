#pragma once

#include <array>
#include <atomic>
#include <mutex>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "jamzero/audio_io.hpp"
#include "jamzero/audiobus/audio_bus.hpp"
#include "jamzero/clock.hpp"
#include "jamzero/domain/device.hpp"
#include "jamzero/metrics/report.hpp"
#include "jamzero/metrics/stats.hpp"
#include "jamzero/metrics/trace_buffer.hpp"
#include "jamzero/network/aoo_session.hpp"
#include "jamzero/network/clock_sync.hpp"
#include "jamzero/network/lan_discovery.hpp"
#include "jamzero/network/room_server.hpp"
#include "jamzero/network/path_selector.hpp"
#include "jamzero/network/secure_room.hpp"
#include "jamzero/tuner/tuner_engine.hpp"

namespace jamzero::node {

// Maps a local capture channel range to an AudioBus input
struct LocalInputMap {
    audiobus::StreamId busInputId = 0;
    uint32_t firstChannel = 0;  // channel count comes from the bus input spec
    uint32_t captureChannels = 0;  // capture channels taken (0 = the bus input's count); fewer: the last one fills the others
};

// Publishes a local bus input as an AoO stream to remote sinks
struct SendStreamConfig {
    audiobus::StreamId busInputId = 0;
    uint32_t aooStreamId = 0;
    struct Destination {
        network::Endpoint peer;
        uint32_t remoteSinkId = 0;
    };
    std::vector<Destination> destinations;
    uint32_t channels = 0;  // channels sent (0 = the bus input's count); 1 from a stereo input sends the mean of its first two
    // A local bus input added to the stream at its fader level (the track player: the room hears it inside our stream); 0 = none
    audiobus::StreamId mixInputId = 0;
};

// Receives an AoO stream into a bus input
struct ReceiveStreamConfig {
    uint32_t sinkId = 0;
    uint32_t channels = 1;
    audiobus::StreamId busInputId = 0;
};

// Room members found on the local network (room peers with an "auto:port" address are receive slots); see network::LanDiscovery
struct DiscoveryConfig {
    std::string room;                  // empty: no discovery
    uint16_t port = 0;                 // announces go to the broadcast address on this port
    uint32_t instance = 0;             // random id of this node; 0: derived from the clock at prepare()
    uint32_t sendStreamId = 0;         // the local stream sent to every member (0: we only listen)
    std::vector<uint32_t> localSinks;  // per slot: our sink for that member's stream (0: we do not hear it)
    std::vector<audiobus::StreamId> slotInputs;  // per slot: the bus input of that member's stream (0: none); named after the member
    std::string playerName;            // what our announces call us
    std::string server;                // room server (host[:port]) where the room also meets across networks; empty: none
    // The room's code (12 digits): every datagram between members is encrypted and only holders of the code are admitted
    // (network::SecureRoom). Empty: a plain room (the package rooms of the simulators and benches).
    std::string code;
    std::array<uint8_t, 32> deviceSecret{};  // persistent per device: our member id in each room (all zero: random per node)
    bool securityThread = false;             // handshakes on a thread of their own (devices); false: on the network thread
    // Each member's paths (its IPv4 identity and the IPv6 addresses it announces), the shortest one carrying our datagrams
    // (network::PathSelector). Off: every datagram goes to the address a member was heard from
    bool paths = true;
};

struct NodeConfig {
    uint16_t nodeId = 0;
    std::string name = "JamZero";  // label of the node in reports and simulator logs (not shown on the device)
    std::string playerName = "JamZero";  // what the other musicians see (device state, local-network announces)
    bool roomsEditable = false;          // rooms can be made and joined on this node (device state)
    domain::DeviceMode mode = domain::DeviceMode::Audio;
    uint32_t sampleRate = 48000;
    uint32_t blockFrames = 64;

    audiobus::RoutingSpec routing;
    std::vector<LocalInputMap> localInputs;
    std::vector<SendStreamConfig> sendStreams;
    std::vector<ReceiveStreamConfig> receiveStreams;
    audiobus::StreamId inputTrimStream = 0;  // target of SetGain commands (if present in routing)
    audiobus::StreamId trackInputId = 0;     // stereo local bus input fed by the track source (0 = no player)
    audiobus::StreamId tunerInputId = 0;     // local bus input whose capture channel the tuner listens to (0 = no tuner)

    std::vector<domain::PresetInfo> presets;
    std::vector<domain::RoomInfo> rooms;
    int32_t presetIndex = -1;
    int32_t roomIndex = -1;

    network::AooSessionConfig aoo;  // nodeId, sampleRate and blockFrames are overridden
    // Relayed clock (network::ClockSync): AoO's audio is stamped at the rate of the room's reference member, so AoO's
    // resampling follows the drift between the members' sample clocks. Off: stamped with the platform's clock as it is
    bool clockSync = true;
    uint32_t clockInstance = 0;  // the instance that elects the reference (0: the discovery instance, else random)
    DiscoveryConfig discovery;

    uint32_t captureChannels = 2;  // channels delivered by the IAudioInput
    size_t costRecorderCapacity = 1 << 16;

    // Unit of the values returned by IClock::cycles(); "cycles" on hardware, "host_ns" in the simulator
    std::string costUnit = "cycles";
    uint64_t deadlineTicks = 0;  // 0 disables deadline-miss counting
};

// The shared node runtime: one audio graph, one AoO session and one device state, driven by a platform.
// Used identically by the native simulator and the ESP32-P4 firmware.
class AudioNode {
public:
    AudioNode(NodeConfig config, network::IPacketTransport& transport, IAudioInput& input, IAudioOutput& output,
              const IClock& clock, metrics::TraceBuffer* trace = nullptr);
    ~AudioNode();

    AudioNode(const AudioNode&) = delete;
    AudioNode& operator=(const AudioNode&) = delete;

    // Builds bus, session and device state; allocates everything (not real-time safe)
    bool prepare(std::string* error = nullptr);
    bool start();
    void stop();

    // Attaches the stereo source of the backing track player (must outlive the node); call before start()
    void setTrackSource(IAudioInput* source) { trackSource_ = source; }

    // --- Audio thread: one call per hardware block, exactly blockFrames long ---
    void processAudioBlock() noexcept;

    // --- Network thread ---
    void networkPump(uint64_t ntpNow);
    void networkSend();
    // `ntpNow`: the time it arrived, on the clock networkPump gets (0: the time of the last pump)
    void onPacket(const uint8_t* data, uint32_t size, const network::Endpoint& from, uint64_t ntpNow = 0);

    // --- Control/service thread: analyses what the tuner heard and publishes it in the device state; call every few ms ---
    void serviceTuner();
    // Any thread: the player name our local-network announces carry from the next one on
    void setPlayerName(const std::string& name);
    // Any thread: the IPv6 addresses (with the node's UDP port) the members may reach us at, announced from now on (only
    // global ones are kept); empty: none
    void setIpv6Addresses(const std::vector<network::Endpoint>& addresses);
    // Any thread: the path state of each member with more than one path (published by the network thread)
    std::vector<network::PathSelector::MemberStatus> pathStatus() const;
    // Before start: tells whether the network link is up (called from the network thread); empty, the link is not known
    void setLinkCheck(std::function<bool()> linkUp) { linkUp_ = std::move(linkUp); }

    // --- Control ---
    domain::Device& device() { return *device_; }
    audiobus::AudioBus& bus() { return bus_; }
    network::AooSession& session() { return *session_; }
    bool hasSession() const { return session_ != nullptr; }
    // Local-network presence (null without "auto" peers); network thread only
    const network::LanDiscovery* discovery() const { return discovery_.get(); }
    // The room server client (Off without a server or an "auto" room); any thread
    network::RoomServerStatus roomServerStatus() const;
    // The relayed clock (reference, rate followed); any thread, updated by the network thread
    network::ClockSyncStatus clockStatus() const;
    // The room's encryption (admission, keys, envelopes); any thread. False: a plain room or none
    bool securityStatus(network::SecureRoomStatus& out) const;

    // Time spent in each part of networkPump since the start (steady clock), any thread
    enum PumpPart : uint32_t { PumpClock, PumpSession, PumpSecurity, PumpRoomServer, PumpDiscovery, kPumpParts };
    struct PumpProfile {
        uint64_t ns[kPumpParts] = {};
        uint64_t calls = 0;
    };
    PumpProfile pumpProfile() const;
    const NodeConfig& config() const { return config_; }
    uint64_t blocksProcessed() const noexcept { return blockIndex_; }
    uint64_t deadlineMisses() const noexcept { return deadlineMisses_.get(); }

    // Builds a report; `origin` labels counters/gauges, `costOrigin` labels the processing-cost distribution
    metrics::Report buildReport(metrics::DataOrigin origin, metrics::DataOrigin costOrigin) const;

private:
    void applyCommand(const domain::Command& command, const domain::DeviceState& state);

    NodeConfig config_;
    network::IPacketTransport& transport_;
    IAudioInput& input_;
    IAudioOutput& output_;
    const IClock& clock_;
    metrics::TraceBuffer* trace_;

    std::unique_ptr<domain::Device> device_;
    audiobus::AudioBus bus_;
    // Encrypted room (a code): everything the node sends to the members goes through it; declared before the session, which
    // sends through it, so it outlives it
    // Member paths: below the security layer and above the socket, so that a switch is invisible to the room's layers
    std::unique_ptr<network::PathSelector> paths_;
    network::IPacketTransport& baseTransport() { return paths_ ? static_cast<network::IPacketTransport&>(*paths_) : transport_; }
    std::unique_ptr<network::SecureRoom> secure_;
    network::IPacketTransport& netTransport() { return secure_ ? static_cast<network::IPacketTransport&>(*secure_) : baseTransport(); }
    void dispatch(const uint8_t* data, uint32_t size, const network::Endpoint& from, uint64_t ntpNow);
    void makePaths();
    uint8_t opened_[network::kEnvelopeMaxBytes];  // network thread: the plaintext of the last envelope
    std::unique_ptr<network::AooSession> session_;

    // Preallocated audio scratch (planar)
    std::vector<float> captureStorage_;
    std::vector<float*> capturePtrs_;
    std::vector<float> rxStorage_;
    std::vector<float*> rxPtrs_;
    std::vector<float> trackStorage_;
    std::vector<float*> trackPtrs_;
    IAudioInput* trackSource_ = nullptr;
    std::vector<float> silenceStorage_;
    std::vector<float*> silencePtrs_;
    std::vector<float> localStorage_;  // a local input made of fewer capture channels than it has
    std::vector<float*> localPtrs_;
    std::vector<float> sendStorage_;   // a send stream with fewer channels than its input, or with an input mixed in
    std::vector<float*> sendPtrs_;
    std::vector<float> sendMixGain_;   // per send stream: the mixed input's gain at the end of the last block (ramped)
    std::unique_ptr<tuner::TunerEngine> tuner_;
    uint32_t tunerChannel_ = 0;
    std::atomic<bool> tuning_{false};  // the tuner listens: the stream sent to the room is silent
    std::vector<float> outStorage_;
    std::vector<float*> outPtrs_;

    metrics::SampleRecorder cost_;
    metrics::Counter deadlineMisses_;
    uint64_t blockIndex_ = 0;
    uint32_t pumpsSinceConnectionCheck_ = 0;
    uint64_t lastHousekeepingNtp_ = 0;  // the last pump that ran the clock pings, security, room server and discovery
    std::atomic<uint64_t> pumpNs_[kPumpParts] = {};
    std::atomic<uint64_t> pumpCalls_{0};
    std::function<bool()> linkUp_;
    std::unique_ptr<network::LanDiscovery> discovery_;
    std::unique_ptr<network::RoomServerClient> roomServer_;  // members across networks, met through the room server
    bool roomServerStarted_ = false;                          // network thread
    uint64_t lastNtp_ = 0;  // time of the last pump, for announces received in between
    std::unique_ptr<network::ClockSync> clockSync_;  // network thread
    uint64_t clockBaseNtp_ = 0;                      // the clock's microseconds count from here, a whole second (network thread)
    int64_t clockUs(uint64_t ntp);
    mutable std::mutex clockStatusMutex_;
    network::ClockSyncStatus clockStatus_;
    std::mutex addressesMutex_;  // guards pendingAddresses_, handed to the network thread
    std::vector<network::Endpoint> pendingAddresses_;
    std::atomic<bool> addressesChanged_{false};
    std::vector<network::Endpoint> platformAddresses_;  // network thread: the last addresses given by the platform
    network::Endpoint publicV6_;                        // network thread: from the room server's address echo
    bool hasPublicV6_ = false;
    uint64_t nextPublicCheckMs_ = 0;
    mutable std::mutex pathStatusMutex_;
    std::vector<network::PathSelector::MemberStatus> pathStatus_;  // published by the network thread
    std::mutex nameMutex_;  // guards pendingName_, handed from the control thread to the network thread
    std::string pendingName_;
    std::atomic<bool> nameChanged_{false};
    std::vector<std::string> slotNames_;  // per discovery slot: the name its stream has while nobody is in it
    void applyDiscovery(const network::LanDiscovery::Event& event);
    bool prepared_ = false;
};

}  // namespace jamzero::node
