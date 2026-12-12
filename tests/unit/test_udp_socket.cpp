#include <doctest.h>

#include <chrono>
#include <thread>

#include "jamzero/sim/virtual_audio.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/network/udp_socket.hpp"
#include "jamzero/node/audio_node.hpp"

using namespace jamzero;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;

class HostClock final : public IClock {
public:
    uint64_t nowNs() const noexcept override { return 0; }
    uint64_t cycles() const noexcept override {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
};

}  // namespace

TEST_CASE("Endpoint holds IPv4 or IPv6 addresses") {
    const auto v4 = network::Endpoint::make(192, 168, 1, 12, 9000);
    CHECK(v4.isV4());
    CHECK(v4.toString() == "192.168.1.12:9000");
    CHECK(v4 == network::Endpoint{(192u << 24) | (168u << 16) | (1u << 8) | 12u, 9000});

    const uint8_t a[16] = {0x20, 0x01, 0x08, 0x61, 0x58, 0x71, 0x3a, 0x83, 0, 0, 0, 0, 0, 0, 0, 1};
    const auto v6 = network::Endpoint::fromV6(a, 9000);
    CHECK(v6.isV6());
    CHECK(v6.toString() == "[2001:861:5871:3a83::1]:9000");
    const uint8_t loop[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    CHECK(network::Endpoint::fromV6(loop, 1).toString() == "[::1]:1");
    const uint8_t any[16] = {};
    CHECK(network::Endpoint::fromV6(any, 2).toString() == "[::]:2");
    // A lone zero group stays "0"; the longest run of zeros, the first of equal runs, becomes "::"
    const uint8_t one[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1};
    CHECK(network::Endpoint::fromV6(one, 3).toString() == "[2001:db8:0:1:1:1:1:1]:3");
    const uint8_t two[16] = {0x20, 0x01, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1};
    CHECK(network::Endpoint::fromV6(two, 4).toString() == "[2001:0:0:1::1]:4");
    const uint8_t fe80[16] = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0xbe, 0xd5, 0xed, 0xff, 0xfe, 0xff, 0x8a, 0x84};
    CHECK(network::Endpoint::fromV6(fe80, 5).toString() == "[fe80::bed5:edff:feff:8a84]:5");

    // An IPv6 endpoint never equals an IPv4 one, even with zeros everywhere; IPv4 sorts first
    CHECK(network::Endpoint::fromV6(any, 0) != network::Endpoint{});
    CHECK(v4 < v6);
    CHECK(!(v6 < v4));
    CHECK(network::Endpoint::fromV6(a, 1) < network::Endpoint::fromV6(a, 2));
    CHECK(network::Endpoint::fromV6(a, 9000) == v6);
}

TEST_CASE("UdpSocket carries datagrams over loopback and reports timeouts") {
    network::UdpSocket a, b;
    std::string err;
    REQUIRE_MESSAGE(a.open(0, &err), err);
    REQUIRE_MESSAGE(b.open(0, &err), err);
    CHECK(a.port() != 0);
    CHECK(a.port() != b.port());

    const uint8_t payload[5] = {1, 2, 3, 4, 5};
    a.sendPacket(payload, sizeof(payload), network::Endpoint::make(127, 0, 0, 1, b.port()));

    uint8_t buffer[64];
    network::Endpoint from;
    const uint32_t n = b.receive(buffer, sizeof(buffer), from, 500);
    REQUIRE(n == 5);
    CHECK(std::equal(payload, payload + 5, buffer));
    CHECK(from == network::Endpoint::make(127, 0, 0, 1, a.port()));

    // Nothing pending: a zero timeout returns at once, a short one waits and gives up
    CHECK(b.receive(buffer, sizeof(buffer), from, 0) == 0);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(b.receive(buffer, sizeof(buffer), from, 20) == 0);
    CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(15));

    CHECK(a.sent() == 1);
    CHECK(b.received() == 1);
}

TEST_CASE("UdpSocket drops sends while closed and refuses a port that is taken") {
    network::UdpSocket a, b;
    const uint8_t byte = 7;
    a.sendPacket(&byte, 1, network::Endpoint::make(127, 0, 0, 1, 9));
    CHECK(a.dropped() == 1);
    CHECK_FALSE(a.isOpen());

    REQUIRE(a.open(0));
    std::string err;
    CHECK_FALSE(b.open(a.port(), &err));
    CHECK(err.find("bind") != std::string::npos);
}

TEST_CASE("Two audio nodes exchange audio through the real AoO library over UDP sockets") {
    network::initAooRuntime(8u << 20);
    HostClock clock;
    network::UdpSocket sockA, sockB;
    REQUIRE(sockA.open(0));
    REQUIRE(sockB.open(0));
    const network::Endpoint epB = network::Endpoint::make(127, 0, 0, 1, sockB.port());

    node::NodeConfig a;
    a.nodeId = 0;
    a.captureChannels = 1;
    audiobus::InputSpec guitar;
    guitar.id = 1;
    guitar.name = "guitar";
    guitar.sendToNetwork = true;
    guitar.monitor = false;
    a.routing.inputs = {guitar};
    a.localInputs = {{1, 0}};
    a.sendStreams = {{1, 1, {{epB, 1}}}};

    node::NodeConfig b;
    b.nodeId = 1;
    b.captureChannels = 1;
    audiobus::InputSpec remote;
    remote.id = 10;
    remote.name = "remote";
    remote.origin = audiobus::InputOrigin::Network;
    b.routing.inputs = {remote};
    b.receiveStreams = {{1, 1, 10}};

    sim::SineInput inA(1, 440.0, 0.5, kRate), inB(1, 0.0, 0.0, kRate);
    sim::CaptureOutput outA(2, 100000), outB(2, 100000);
    node::AudioNode nodeA(a, sockA, inA, outA, clock);
    node::AudioNode nodeB(b, sockB, inB, outB, clock);
    std::string err;
    REQUIRE_MESSAGE(nodeA.prepare(&err), err);
    REQUIRE_MESSAGE(nodeB.prepare(&err), err);
    REQUIRE(nodeA.start());
    REQUIRE(nodeB.start());

    uint8_t packet[2048];
    const auto drain = [&](network::UdpSocket& s, node::AudioNode& n) {
        network::Endpoint from;
        while (const uint32_t got = s.receive(packet, sizeof(packet), from, 0)) n.onPacket(packet, got, from);
    };
    for (int block = 0; block < 1500; ++block) {
        nodeA.processAudioBlock();
        nodeB.processAudioBlock();
        const uint64_t ntp = network::AooSession::ntpFromSeconds(1000.0 + block * double(kBlock) / kRate);
        nodeA.networkPump(ntp);
        nodeB.networkPump(ntp);
        nodeA.networkSend();
        nodeB.networkSend();
        // Loopback delivery is not instantaneous: give the kernel a moment instead of racing it
        if (block % 8 == 0) std::this_thread::sleep_for(std::chrono::microseconds(200));
        drain(sockA, nodeA);
        drain(sockB, nodeB);
    }
    CHECK(nodeB.session().stats().packetsReceived > 1000);
    CHECK(nodeB.bus().masterPeak() > 0.1f);
    nodeA.stop();
    nodeB.stop();
}

namespace {

// Stands for a stereo chain: the left side keeps the guitar, the right side is silent
class LeftOnly final : public jamzero::AudioProcessor {
public:
    void prepare(uint32_t, uint32_t) override {}
    void reset() noexcept override {}
    void process(const jamzero::ConstAudioBlock&, jamzero::AudioBlock& io) noexcept override {
        for (uint32_t i = 0; i < io.frames; ++i) io.channels[1][i] = 0.0f;
    }
};

}  // namespace

TEST_CASE("A mono guitar feeds a stereo input, the player hears both sides and the room hears their mean") {
    network::initAooRuntime(8u << 20);
    HostClock clock;
    network::UdpSocket sockA, sockB;
    REQUIRE(sockA.open(0));
    REQUIRE(sockB.open(0));
    const network::Endpoint epB = network::Endpoint::make(127, 0, 0, 1, sockB.port());

    node::NodeConfig a;
    a.nodeId = 0;
    a.captureChannels = 1;
    audiobus::InputSpec guitar;
    guitar.id = 1;
    guitar.name = "guitar";
    guitar.channels = 2;
    guitar.sendToNetwork = true;
    guitar.monitor = true;
    a.routing.inputs = {guitar};
    a.localInputs = {{1, 0, 1}};
    a.sendStreams = {{1, 1, {{epB, 1}}, 1}};

    node::NodeConfig b;
    b.nodeId = 1;
    b.captureChannels = 1;
    audiobus::InputSpec remote;
    remote.id = 10;
    remote.name = "remote";
    remote.origin = audiobus::InputOrigin::Network;
    b.routing.inputs = {remote};
    b.receiveStreams = {{1, 1, 10}};

    sim::SineInput inA(1, 440.0, 0.5, kRate), inB(1, 0.0, 0.0, kRate);
    sim::CaptureOutput outA(2, 100000), outB(2, 100000);
    node::AudioNode nodeA(a, sockA, inA, outA, clock);
    node::AudioNode nodeB(b, sockB, inB, outB, clock);
    std::string err;
    REQUIRE_MESSAGE(nodeA.prepare(&err), err);
    REQUIRE_MESSAGE(nodeB.prepare(&err), err);
    LeftOnly chain;
    REQUIRE(nodeA.bus().swapInputProcessor(1, &chain));
    REQUIRE(nodeA.start());
    REQUIRE(nodeB.start());

    uint8_t packet[2048];
    const auto drain = [&](network::UdpSocket& s, node::AudioNode& n) {
        network::Endpoint from;
        while (const uint32_t got = s.receive(packet, sizeof(packet), from, 0)) n.onPacket(packet, got, from);
    };
    for (int block = 0; block < 1500; ++block) {
        nodeA.processAudioBlock();
        nodeB.processAudioBlock();
        const uint64_t ntp = network::AooSession::ntpFromSeconds(1000.0 + block * double(kBlock) / kRate);
        nodeA.networkPump(ntp);
        nodeB.networkPump(ntp);
        nodeA.networkSend();
        nodeB.networkSend();
        if (block % 8 == 0) std::this_thread::sleep_for(std::chrono::microseconds(200));
        drain(sockA, nodeA);
        drain(sockB, nodeB);
    }
    // The player: the guitar on the left, nothing on the right
    float peakL = 0.0f, peakR = 0.0f;
    for (size_t i = outA.frames() / 2; i < outA.frames(); ++i) {
        peakL = std::max(peakL, std::fabs(outA.channel(0)[i]));
        peakR = std::max(peakR, std::fabs(outA.channel(1)[i]));
    }
    CHECK(peakL > 0.4f);
    CHECK(peakR < 1.0e-6f);
    // The room: one channel at half the guitar (the mean of the two sides)
    CHECK(nodeB.session().stats().packetsReceived > 1000);
    CHECK(nodeB.bus().masterPeak() == doctest::Approx(0.25f).epsilon(0.1));
    nodeA.stop();
    nodeB.stop();
}
