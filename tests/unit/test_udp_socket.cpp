#include <doctest.h>

#include <chrono>
#include <cmath>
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

TEST_CASE("Endpoint parses IPv4 and IPv6 text") {
    network::Endpoint e;
    REQUIRE(network::Endpoint::parse("10.0.0.2", 9000, e));
    CHECK(e == network::Endpoint::make(10, 0, 0, 2, 9000));
    REQUIRE(network::Endpoint::parse("2001:861:5871:3a83::1", 9000, e));
    CHECK(e.toString() == "[2001:861:5871:3a83::1]:9000");
    CHECK(e.addressString() == "2001:861:5871:3a83::1");
    REQUIRE(network::Endpoint::parse("[fe80::1%en0]", 1, e));
    CHECK(e.toString() == "[fe80::1]:1");
    REQUIRE(network::Endpoint::parse("::", 2, e));
    CHECK(e.isV6());
    CHECK(e.toString() == "[::]:2");
    REQUIRE(network::Endpoint::parse("1:2:3:4:5:6:7:8", 3, e));
    CHECK(e.toString() == "[1:2:3:4:5:6:7:8]:3");
    REQUIRE(network::Endpoint::parse("64:ff9b::192.0.2.33", 4, e));
    CHECK(e.toString() == "[64:ff9b::c000:221]:4");
    // IPv4-mapped is IPv4
    REQUIRE(network::Endpoint::parse("::ffff:192.168.1.12", 5, e));
    CHECK(e == network::Endpoint::make(192, 168, 1, 12, 5));
    // The text addressString() makes parses back to the same endpoint
    for (const char* t : {"2001:db8:0:1:1:1:1:1", "2001:0:0:1::1", "fe80::bed5:edff:feff:8a84", "::1", "1::"}) {
        network::Endpoint a, b;
        REQUIRE(network::Endpoint::parse(t, 7, a));
        REQUIRE(network::Endpoint::parse(a.addressString().c_str(), 7, b));
        CHECK(a == b);
        CHECK(a.addressString() == t);
    }
    const network::Endpoint before = network::Endpoint::make(1, 2, 3, 4, 5);
    for (const char* bad : {"", "1.2.3", "1.2.3.256", "1.2.3.4.5", "1..2.3", "a.b.c.d", ":::", "1::2::3", "12345::",
                            "1:2:3:4:5:6:7", "1:2:3:4:5:6:7:8:9", ":1:2", "1:", "g::1", "[::1", "::1.2.3",
                            "1:2:3:4:5:6:7::8:9"}) {
        network::Endpoint out = before;
        CHECK_MESSAGE(!network::Endpoint::parse(bad, 9, out), bad);
        CHECK(out == before);
    }
    CHECK(!network::Endpoint::parse(nullptr, 9, e));
}

TEST_CASE("UdpSocket carries IPv6 datagrams beside IPv4") {
    network::UdpSocket a, b;
    std::string err;
    REQUIRE_MESSAGE(a.open(0, &err), err);
    REQUIRE_MESSAGE(b.open(0, &err), err);
    if (!a.hasIpv6() || !b.hasIpv6()) {
        MESSAGE("no IPv6 on this host: skipped");
        return;
    }
    network::Endpoint loop6;
    REQUIRE(network::Endpoint::parse("::1", b.port(), loop6));
    const uint8_t payload[3] = {9, 8, 7};
    a.sendPacket(payload, sizeof(payload), loop6);
    uint8_t buffer[64];
    network::Endpoint from;
    REQUIRE(b.receive(buffer, sizeof(buffer), from, 500) == 3);
    CHECK(std::equal(payload, payload + 3, buffer));
    network::Endpoint expected;
    REQUIRE(network::Endpoint::parse("::1", a.port(), expected));
    CHECK(from == expected);

    // IPv4 on the same socket pair, then a wait that an IPv6 datagram ends
    a.sendPacket(payload, 2, network::Endpoint::make(127, 0, 0, 1, b.port()));
    REQUIRE(b.receive(buffer, sizeof(buffer), from, 500) == 2);
    CHECK(from == network::Endpoint::make(127, 0, 0, 1, a.port()));
    std::thread late([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        a.sendPacket(payload, 1, loop6);
    });
    CHECK(b.receive(buffer, sizeof(buffer), from, 1000) == 1);
    late.join();
    CHECK(from.isV6());
    CHECK(a.sent() == 3);
    CHECK(a.dropped() == 0);
}

TEST_CASE("UdpSocket opened without IPv6 drops IPv6 sends") {
    network::UdpSocket a;
    REQUIRE(a.open(0, nullptr, false));
    CHECK_FALSE(a.hasIpv6());
    network::Endpoint loop6;
    REQUIRE(network::Endpoint::parse("::1", 9, loop6));
    const uint8_t byte = 1;
    a.sendPacket(&byte, 1, loop6);
    CHECK(a.dropped() == 1);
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
    network::Endpoint epB = network::Endpoint::make(127, 0, 0, 1, sockB.port());
    SUBCASE("IPv4") {}
    SUBCASE("IPv6") {
        if (!sockB.hasIpv6()) {
            MESSAGE("no IPv6 on this host: skipped");
            return;
        }
        REQUIRE(network::Endpoint::parse("::1", sockB.port(), epB));
    }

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
