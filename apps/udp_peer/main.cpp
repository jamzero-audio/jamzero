// Real-time remote peers for network tests: full Audio Nodes on real UDP sockets, talking to a device under test.
// Peer k binds base-port+k and sends a sine to the device; it plays whatever the device sends back.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "audionode/audiobus/audio_bus.hpp"
#include "audionode/host/virtual_audio.hpp"
#include "audionode/network/aoo_runtime.hpp"
#include "audionode/network/udp_socket.hpp"
#include "audionode/node/audio_node.hpp"

using namespace audionode;
using Clock = std::chrono::steady_clock;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;
constexpr uint32_t kPeerSinkId = 11;  // sink every peer owns for the stream coming from the device

std::atomic<bool> gStop{false};

// Wall clock in nanoseconds; "cycles" of the host runtime are nanoseconds
class HostClock final : public IClock {
public:
    uint64_t nowNs() const noexcept override { return cycles(); }
    uint64_t cycles() const noexcept override {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
    }
};

struct Options {
    uint32_t peers = 3;
    uint16_t basePort = 9101;
    std::string guest = "127.0.0.1:19000";  // where the device's AoO socket is reachable from here
    double seconds = 0.0;                   // 0 = until SIGINT/SIGTERM
    double amplitude = 0.2;
    bool waitForDevice = false;             // stay silent until the device sends the first datagram
    bool autoScale = false;                 // follow the device's speed (measured from its datagram rate)
    double timeScale = 1.0;                 // wall seconds per second of peer time; >1 slows the peers for a device running slower than real time
};

struct Peer {
    network::UdpSocket socket;
    std::unique_ptr<host::SineInput> input;
    std::unique_ptr<host::CaptureOutput> output;
    std::unique_ptr<node::AudioNode> node;
    network::Endpoint self;
    uint64_t sentWhenLastHeard = 0;  // datagrams sent when the device last sent something
};

bool parseEndpoint(const std::string& text, network::Endpoint& out) {
    unsigned a, b, c, d, port;
    if (std::sscanf(text.c_str(), "%u.%u.%u.%u:%u", &a, &b, &c, &d, &port) != 5 || a > 255 || b > 255 || c > 255 || d > 255 ||
        port > 65535) {
        return false;
    }
    out = network::Endpoint::make(static_cast<uint8_t>(a), static_cast<uint8_t>(b), static_cast<uint8_t>(c), static_cast<uint8_t>(d),
                                  static_cast<uint16_t>(port));
    return true;
}

void usage() {
    std::fprintf(stderr,
                 "usage: udp-peer [--peers N] [--base-port P] [--guest IP:PORT] [--seconds S] [--amplitude A] [--time-scale X] [--follow-device] [--wait-for-device]\n"
                 "  peer k binds UDP port P+k, sends a 220*(k+1) Hz sine to the device at IP:PORT (its sink 1+k)\n"
                 "  and owns sink %u for the stream coming back.\n"
                 "  --time-scale X runs the peers X times slower than real time, for a device (an emulator) that runs slower;\n  --wait-for-device keeps the peers silent until the device sends its first datagram (no datagram is lost to a late start).\n  --follow-device then adjusts X continuously to the device's measured speed\n",
                 kPeerSinkId);
}

bool parse(int argc, char** argv, Options& o, network::Endpoint& guest) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        const char* v = nullptr;
        if (arg == "--peers" && (v = next())) o.peers = static_cast<uint32_t>(std::atoi(v));
        else if (arg == "--base-port" && (v = next())) o.basePort = static_cast<uint16_t>(std::atoi(v));
        else if (arg == "--guest" && (v = next())) o.guest = v;
        else if (arg == "--seconds" && (v = next())) o.seconds = std::atof(v);
        else if (arg == "--amplitude" && (v = next())) o.amplitude = std::atof(v);
        else if (arg == "--time-scale" && (v = next())) o.timeScale = std::atof(v);
        else if (arg == "--follow-device") o.autoScale = true;
        else if (arg == "--wait-for-device") o.waitForDevice = true;
        else return false;
    }
    return o.peers > 0 && o.peers <= 8 && o.timeScale >= 1.0 && parseEndpoint(o.guest, guest);
}

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    network::Endpoint guest;
    if (!parse(argc, argv, opt, guest)) {
        usage();
        return 2;
    }
    std::signal(SIGINT, [](int) { gStop = true; });
    std::signal(SIGTERM, [](int) { gStop = true; });

    network::initAooRuntime(16u << 20);
    HostClock clock;
    std::vector<std::unique_ptr<Peer>> peers;
    for (uint32_t k = 0; k < opt.peers; ++k) {
        auto peer = std::make_unique<Peer>();
        std::string err;
        const uint16_t port = static_cast<uint16_t>(opt.basePort + k);
        if (!peer->socket.open(port, &err)) {
            std::fprintf(stderr, "peer %u: %s\n", k, err.c_str());
            return 1;
        }
        peer->self = network::Endpoint::make(127, 0, 0, 1, port);

        node::NodeConfig nc;
        nc.nodeId = static_cast<uint16_t>(100 + k);
        nc.name = "peer" + std::to_string(k);
        nc.captureChannels = 1;
        nc.costUnit = "host_ns";
        audiobus::InputSpec mic;
        mic.id = 1;
        mic.name = "mic";
        mic.sendToNetwork = true;
        mic.monitor = false;  // only the device's audio counts as "heard"
        audiobus::InputSpec remote;
        remote.id = 10;
        remote.name = "device";
        remote.origin = audiobus::InputOrigin::Network;
        nc.routing.inputs = {mic, remote};
        nc.localInputs = {{1, 0}};
        nc.sendStreams = {{1, 1, {{guest, 1 + k}}}};
        nc.receiveStreams = {{kPeerSinkId, 1, 10}};

        peer->input = std::make_unique<host::SineInput>(1, 220.0 * (k + 1), opt.amplitude, kRate);
        peer->output = std::make_unique<host::CaptureOutput>(2, kRate / 2);
        peer->node = std::make_unique<node::AudioNode>(nc, peer->socket, *peer->input, *peer->output, clock);
        if (!peer->node->prepare(&err) || !peer->node->start()) {
            std::fprintf(stderr, "peer %u: %s\n", k, err.c_str());
            return 1;
        }
        peers.push_back(std::move(peer));
    }
    std::printf("udp-peer: %u peers on ports %u..%u, device at %s\n", opt.peers, static_cast<unsigned>(opt.basePort),
                static_cast<unsigned>(opt.basePort + opt.peers - 1), guest.toString().c_str());
    std::fflush(stdout);

    std::vector<uint8_t> packet(2048);
    using Seconds = std::chrono::duration<double>;
    const double blockSeconds = static_cast<double>(kBlock) / kRate;
    double scale = opt.timeScale;  // wall seconds per peer second; follows the device when auto
    double peerTime = 0.0;         // seconds of peer time elapsed
    auto lastWall = Clock::now();
    auto lastReport = lastWall;
    uint64_t block = 0;
    uint64_t lateBlocks = 0;
    uint64_t lastReceived = 0;

    std::vector<uint8_t> scratch(2048);
    if (opt.waitForDevice) {
        std::printf("udp-peer: waiting for the device\n");
        std::fflush(stdout);
        bool heard = false;
        while (!heard && !gStop.load()) {
            for (auto& peer : peers) {
                network::Endpoint from;
                while (const uint32_t n = peer->socket.receive(scratch.data(), static_cast<uint32_t>(scratch.size()), from, 0)) {
                    peer->node->onPacket(scratch.data(), n, from);
                    heard = true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        lastWall = Clock::now();
        lastReport = lastWall;
    }

    while (!gStop.load()) {
        // Wall time at which the next block is due at the current scale; sleep most of it and spin the rest
        // (OS sleeps overshoot by about a millisecond)
        const auto due = lastWall + std::chrono::duration_cast<Clock::duration>(Seconds((static_cast<double>(block) * blockSeconds - peerTime) * scale));
        std::this_thread::sleep_until(due - std::chrono::microseconds(400));
        while (Clock::now() < due) {}
        const auto now = Clock::now();
        if (now - due > std::chrono::duration_cast<Clock::duration>(Seconds(blockSeconds * scale))) ++lateBlocks;
        peerTime += Seconds(now - lastWall).count() / scale;
        lastWall = now;
        const double elapsed = peerTime;
        if (opt.seconds > 0.0 && elapsed >= opt.seconds) break;
        const uint64_t ntp = network::AooSession::ntpFromSeconds(3.9e9 + elapsed);

        for (auto& peer : peers) {
            peer->node->processAudioBlock();
            peer->node->networkPump(ntp);
            peer->node->networkSend();
            network::Endpoint from;
            while (const uint32_t n = peer->socket.receive(packet.data(), static_cast<uint32_t>(packet.size()), from, 0)) {
                peer->node->onPacket(packet.data(), n, from);
                peer->sentWhenLastHeard = peer->socket.sent();
            }
        }
        ++block;

        if (now - lastReport >= std::chrono::milliseconds(500)) {
            // The device sends one datagram per audio block per stream: its rate against 750/s is its speed against real time
            const uint64_t received = peers[0]->node->session().stats().packetsReceived;
            const double wallSeconds = Seconds(now - lastReport).count();
            const double speed = static_cast<double>(received - lastReceived) / wallSeconds / (static_cast<double>(kRate) / kBlock);
            lastReport = now;
            lastReceived = received;
            if (opt.autoScale && speed > 0.0) scale = std::clamp(0.7 * scale + 0.3 / speed, 1.0, 100.0);
            std::printf("  device speed: %.2fx real time, peers slowed %.2fx\n", speed, scale);
            for (size_t k = 0; k < peers.size(); ++k) {
                const auto s = peers[k]->node->session().stats();
                std::printf("  peer %zu: sent %llu rcvd %llu active streams %u, device level %.3f, dropped %llu underruns %llu\n", k,
                            static_cast<unsigned long long>(s.packetsSent), static_cast<unsigned long long>(s.packetsReceived),
                            s.activeStreams, static_cast<double>(peers[k]->node->bus().masterPeak()),
                            static_cast<unsigned long long>(s.blocksDropped), static_cast<unsigned long long>(s.bufferUnderruns));
            }
            std::fflush(stdout);
        }
    }

    // Summary: the device is heard when audio reaches the peer's master bus
    uint32_t heard = 0;
    for (size_t k = 0; k < peers.size(); ++k) {
        const auto s = peers[k]->node->session().stats();
        const bool ok = s.packetsReceived > 100 && peers[k]->node->bus().masterPeak() > 0.05f;
        heard += ok ? 1 : 0;
        std::printf("UDP_PEER %zu sent=%llu sent_until_device_stopped=%llu received=%llu unreachable=%llu heard_device=%d\n", k,
                    static_cast<unsigned long long>(s.packetsSent), static_cast<unsigned long long>(peers[k]->sentWhenLastHeard),
                    static_cast<unsigned long long>(s.packetsReceived),
                    static_cast<unsigned long long>(peers[k]->socket.dropped()), ok ? 1 : 0);
        peers[k]->node->stop();
    }
    std::printf("UDP_PEER_RESULT peers=%zu heard_device=%u late_blocks=%llu\n", peers.size(), heard,
                static_cast<unsigned long long>(lateBlocks));
    return 0;
}
