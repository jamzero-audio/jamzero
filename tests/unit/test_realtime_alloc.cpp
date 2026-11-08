#include <doctest.h>

#include <chrono>
#include <vector>

#include "audionode/audiobus/audio_bus.hpp"
#include "audionode/host/virtual_audio.hpp"
#include "audionode/network/aoo_runtime.hpp"
#include "audionode/node/audio_node.hpp"
#include "audionode/testkit/alloc_guard.hpp"
#include "test_helpers.hpp"

using namespace audionode;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;

class HostClock final : public IClock {
public:
    uint64_t nowNs() const noexcept override { return 0; }
    uint64_t cycles() const noexcept override {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }
};

// Queues datagrams so the test can deliver them after the audio call under measurement
class QueueTransport final : public network::IPacketTransport {
public:
    struct Packet {
        std::vector<uint8_t> data;
        network::Endpoint to;
    };
    void sendPacket(const uint8_t* data, uint32_t size, const network::Endpoint& to) noexcept override {
        packets.push_back({std::vector<uint8_t>(data, data + size), to});
    }
    std::vector<Packet> packets;
};

}  // namespace

TEST_CASE("AudioBus::process and submitInput never allocate") {
    audiobus::RoutingSpec spec;
    for (uint32_t i = 1; i <= 6; ++i) {
        audiobus::InputSpec in;
        in.id = i;
        in.channels = i % 2 + 1;
        in.origin = i > 3 ? audiobus::InputOrigin::Network : audiobus::InputOrigin::Local;
        spec.inputs.push_back(in);
    }
    audiobus::AudioBus bus;
    REQUIRE(bus.configure(spec, kRate, kBlock));

    testing::Buf mono(1, kBlock), stereo(2, kBlock), master(2, kBlock);
    for (auto& v : mono.ch(0)) v = 0.3f;
    for (size_t c = 0; c < 2; ++c) for (auto& v : stereo.ch(c)) v = 0.3f;

    testkit::AllocGuard guard;
    for (int block = 0; block < 500; ++block) {
        for (const auto& in : spec.inputs) {
            if (block % 7 == 3 && in.origin == audiobus::InputOrigin::Network) continue;  // exercise concealment
            bus.submitInput(in.id, in.channels == 1 ? mono.cblock() : stereo.cblock());
        }
        if (block == 100) bus.setInputGainDb(1, -10.0f);
        if (block == 200) bus.setMasterGainDb(6.0f);
        AudioBlock out = master.block();
        bus.process(out);
    }
    CHECK(guard.allocations() == 0);
}

TEST_CASE("AudioNode::processAudioBlock never allocates while audio flows through AoO") {
    network::initAooRuntime(8u << 20);
    HostClock clock;
    QueueTransport txA, txB;
    const network::Endpoint epA = network::Endpoint::make(10, 0, 0, 1, 9000);
    const network::Endpoint epB = network::Endpoint::make(10, 0, 0, 2, 9000);

    node::NodeConfig a;
    a.nodeId = 0;
    a.captureChannels = 1;
    audiobus::InputSpec guitar;
    guitar.id = 1;
    guitar.name = "guitar";
    guitar.sendToNetwork = true;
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

    host::SineInput inA(1, 440.0, 0.5, kRate), inB(1, 0.0, 0.0, kRate);
    host::CaptureOutput outA(2, 100000), outB(2, 100000);
    node::AudioNode nodeA(a, txA, inA, outA, clock);
    node::AudioNode nodeB(b, txB, inB, outB, clock);
    std::string err;
    REQUIRE_MESSAGE(nodeA.prepare(&err), err);
    REQUIRE_MESSAGE(nodeB.prepare(&err), err);
    REQUIRE(nodeA.start());
    REQUIRE(nodeB.start());

    testkit::AllocGuard guard;
    uint64_t audioAllocations = 0;
    const auto measured = [&](node::AudioNode& n) {
        const uint64_t before = guard.allocations();
        n.processAudioBlock();
        audioAllocations += guard.allocations() - before;
    };

    for (int block = 0; block < 1500; ++block) {
        measured(nodeA);
        measured(nodeB);

        const uint64_t ntp = network::AooSession::ntpFromSeconds(1000.0 + block * double(kBlock) / kRate);
        nodeA.networkPump(ntp);
        nodeB.networkPump(ntp);
        nodeA.networkSend();
        nodeB.networkSend();
        for (const auto& p : txA.packets) nodeB.onPacket(p.data.data(), static_cast<uint32_t>(p.data.size()), epA);
        for (const auto& p : txB.packets) nodeA.onPacket(p.data.data(), static_cast<uint32_t>(p.data.size()), epB);
        txA.packets.clear();
        txB.packets.clear();
    }
    CHECK(audioAllocations == 0);
    // The test is only meaningful if audio really crossed the network
    CHECK(nodeB.bus().masterPeak() > 0.1f);
    CHECK(nodeB.session().stats().packetsReceived > 1000);
    nodeA.stop();
    nodeB.stop();
}
