#include <doctest.h>

#include <memory>
#include <vector>

#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/node/audio_node.hpp"
#include "jamzero/sim/sim_network.hpp"
#include "jamzero/sim/virtual_audio.hpp"
#include "jamzero/sim/virtual_scheduler.hpp"
#include "jamzero/testkit/analysis.hpp"

using namespace jamzero;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;
constexpr uint16_t kPort = 9000;

class ZeroClock final : public IClock {
public:
    uint64_t nowNs() const noexcept override { return 0; }
    uint64_t cycles() const noexcept override { return 0; }
};

// One room member: its tone goes to whoever reserved a sink for it; it hears up to two members on sinks 1 and 2
struct Member {
    network::Endpoint ep;
    double hz;
    sim::SineInput input;
    sim::SineInput track{2, 900.0, 0.4, kRate};  // a file playing on this member, when it has a player
    sim::CaptureOutput output{2, 64 * kRate};
    std::unique_ptr<node::AudioNode> node;
    bool running = true;

    Member(sim::SimNetwork& net, const ZeroClock& clock, uint8_t host, uint32_t instance, double toneHz, bool player = false)
        : ep(network::Endpoint::make(10, 0, 0, host, kPort)), hz(toneHz), input(1, toneHz, 0.5, kRate) {
        node::NodeConfig c;
        c.nodeId = host;
        c.captureChannels = 1;
        audiobus::InputSpec local;
        local.id = 1;
        local.name = "guitar";
        local.sendToNetwork = true;
        local.monitor = false;  // the output holds only what the room sends
        c.routing.inputs.push_back(local);
        c.localInputs = {{1, 0}};
        c.sendStreams = {{1, 1, {}}};
        if (player) {
            // The track player as the node controller builds it: monitored locally, mixed into the stream the room gets
            audiobus::InputSpec t;
            t.id = 50;
            t.name = "track";
            t.channels = 2;
            t.gainDb = -6.0f;
            t.monitor = false;
            c.routing.inputs.push_back(t);
            c.trackInputId = 50;
            c.sendStreams[0].mixInputId = 50;
        }
        for (uint32_t slot = 0; slot < 2; ++slot) {
            audiobus::InputSpec remote;
            remote.id = static_cast<audiobus::StreamId>(100 + slot);
            remote.name = "slot";
            remote.origin = audiobus::InputOrigin::Network;
            c.routing.inputs.push_back(remote);
            c.receiveStreams.push_back({slot + 1, 1, remote.id});
        }
        c.discovery.room = "band";
        c.discovery.port = kPort;
        c.discovery.instance = instance;
        c.discovery.sendStreamId = 1;
        c.discovery.localSinks = {1, 2};
        node = std::make_unique<node::AudioNode>(c, net.transport(ep), input, output, clock);
        if (player) node->setTrackSource(&track);
        net.attach(ep, [this](const uint8_t* d, uint32_t n, const network::Endpoint& from) {
            if (running) node->onPacket(d, n, from);
        });
        std::string err;
        REQUIRE_MESSAGE(node->prepare(&err), err);
        REQUIRE(node->start());
    }

    // Level of a tone in the last second of the output
    double heard(double toneHz) const {
        const auto& s = output.channel(0);
        const size_t end = output.frames();
        return testkit::toneAmplitude(s, toneHz, kRate, end - kRate, end);
    }
};

struct Band {
    sim::VirtualScheduler sched;
    sim::SimNetwork net{sched, 7};
    ZeroClock clock;
    std::vector<std::unique_ptr<Member>> members;
    uint64_t block = 0;

    Band() {
        network::initAooRuntime(16u << 20);
        sim::LinkConfig link;
        link.baseDelayMs = 0.2;
        link.jitterMs = 0.1;
        net.setDefaultLink(link);
    }

    Member& add(uint8_t host, uint32_t instance, double hz, bool player = false) {
        members.push_back(std::make_unique<Member>(net, clock, host, instance, hz, player));
        return *members.back();
    }

    void run(double seconds) {
        const double blockNs = kBlock * 1e9 / kRate;
        for (const uint64_t end = block + static_cast<uint64_t>(seconds * kRate / kBlock); block < end; ++block) {
            sched.runUntil(static_cast<uint64_t>(block * blockNs));
            const uint64_t ntp = network::AooSession::ntpFromSeconds(1000.0 + block * blockNs * 1e-9);
            for (auto& m : members) {
                if (!m->running) continue;
                m->node->processAudioBlock();
                m->node->networkPump(ntp);
                m->node->networkSend();
            }
        }
    }
};

}  // namespace

TEST_CASE("Three nodes on a local network hear each other through the sinks they reserved") {
    Band band;
    Member& a = band.add(1, 0xA, 300.0);
    Member& b = band.add(2, 0xB, 500.0);
    Member& c = band.add(3, 0xC, 700.0);
    band.run(5.0);

    for (Member* m : {&a, &b, &c}) {
        CAPTURE(m->hz);
        CHECK(m->node->discovery()->members() == 2);
        CHECK(m->heard(m->hz) < 0.01);  // never its own tone (no network loop, no local monitoring here)
        for (Member* other : {&a, &b, &c}) {
            if (other == m) continue;
            CAPTURE(other->hz);
            CHECK(m->heard(other->hz) > 0.2);
        }
        CHECK(m->node->session().stats().malformedPackets == 0);
    }

    // C leaves: after the timeout A and B free its slot and its tone is gone
    c.running = false;
    band.run(5.0);
    CHECK(a.node->discovery()->members() == 1);
    CHECK(a.heard(700.0) < 0.01);
    CHECK(a.heard(500.0) > 0.2);

    // D joins and takes the freed slot on both sides
    Member& d = band.add(4, 0xD, 900.0);
    band.run(4.0);
    CHECK(a.heard(900.0) > 0.2);
    CHECK(b.heard(900.0) > 0.2);
    CHECK(d.heard(300.0) > 0.2);
    CHECK(d.heard(500.0) > 0.2);
}

TEST_CASE("A member that restarts at the same address is heard again and still hears the others") {
    // Seen between a board and a desktop node: the restarted member came back at the same address with a new instance and
    // reserved the same sink for the board; 3 s later the old instance left, and removing its route removed the new one (same
    // address, same sink): the board went on hearing it but never sent to it again
    Band band;
    Member& a = band.add(1, 0xA, 300.0);
    band.add(2, 0xB, 500.0);
    band.run(3.0);
    band.members.back()->running = false;
    Member& b2 = band.add(2, 0xB2, 600.0);  // same host and port, new instance, back before the old one timed out
    band.run(8.0);
    CHECK(a.node->discovery()->members() == 1);
    CHECK(a.heard(600.0) > 0.2);
    CHECK(b2.heard(300.0) > 0.2);
}

TEST_CASE("A full room leaves the newcomer out on both sides") {
    Band band;
    Member& a = band.add(1, 0xA, 300.0);
    Member& b = band.add(2, 0xB, 500.0);
    Member& c = band.add(3, 0xC, 700.0);
    band.run(3.0);
    Member& d = band.add(4, 0xD, 900.0);  // every member already uses its two slots
    band.run(4.0);
    for (Member* m : {&a, &b, &c}) CHECK(m->heard(900.0) < 0.01);
    // D keeps slots for the members it hears (ready for when one of them frees a slot), but none of them lists it:
    // it sends no audio and hears none
    for (double hz : {300.0, 500.0, 700.0}) CHECK(d.heard(hz) < 0.01);
    CHECK(d.node->session().stats().packetsSent < 50);  // announces only
}

TEST_CASE("The room hears a playing file inside the player's stream, at the level it has locally") {
    Band band;
    Member& a = band.add(1, 0xA, 300.0, true);
    Member& b = band.add(2, 0xB, 500.0);
    band.run(4.0);
    CHECK(b.heard(300.0) > 0.4);                      // A's guitar
    CHECK(b.heard(900.0) == doctest::Approx(0.2).epsilon(0.1));  // A's file: 0.4 at -6 dB
    CHECK(a.heard(900.0) < 0.01);                     // nobody sends it back
    a.node->bus().setInputGainDb(50, -60.0f);         // the player's level moves for the room too
    band.run(2.0);
    CHECK(b.heard(900.0) < 0.001);
    CHECK(b.heard(300.0) > 0.4);
}
