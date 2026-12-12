#include <doctest.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <string>

#include "jamzero/domain/room_code.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/node/node_controller.hpp"
#include "jamzero/node/node_host.hpp"
#include "jamzero/sim/sim_network.hpp"
#include "jamzero/sim/virtual_audio.hpp"
#include "jamzero/sim/virtual_scheduler.hpp"
#include "package_fixtures.hpp"

using namespace jamzero;
using domain::Command;
using domain::CommandStatus;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;

class ZeroClock final : public IClock {
public:
    uint64_t nowNs() const noexcept override { return 0; }
    uint64_t cycles() const noexcept override { return 0; }
};

// Room codes from a fixed sequence, so a test knows what it gets
std::function<uint32_t()> counter(uint32_t start) {
    auto n = std::make_shared<uint32_t>(start);
    return [n] { return (*n)++; };
}

// One device: a controller over the standard package, on the simulated network, with its own settings store
struct Device {
    std::shared_ptr<config::MemoryFileSource> source;
    sim::SineInput input;
    sim::CaptureOutput output{2, kRate * 30};
    node::NodeHost host{output, kBlock};
    std::unique_ptr<node::NodeController> controller;
    network::Endpoint ep;
    std::shared_ptr<std::atomic<bool>> link = std::make_shared<std::atomic<bool>>(true);  // the platform's network link

    Device(sim::SimNetwork& net, const IClock& clock, uint8_t hostId, double hz, std::shared_ptr<node::ISettingsStore> store, uint32_t codeSeed,
           network::IPacketTransport* transport = nullptr)
        : input(1, hz, 0.3, kRate), ep(network::Endpoint::make(10, 0, 0, hostId, 9000)) {
        testing::PackageBuilder pkg;
        testing::makeStandardPackage(pkg);
        source = std::make_shared<config::MemoryFileSource>(pkg.source);
        node::ControllerSettings s;
        s.nodeId = hostId;
        s.instanceId = 0x1000u + hostId;
        s.overrideMode = true;
        s.mode = domain::DeviceMode::Guitar;
        s.store = std::move(store);
        s.random = counter(codeSeed);
        s.linkUp = [l = link] { return l->load(); };
        controller = std::make_unique<node::NodeController>(host, input, transport ? *transport : net.transport(ep), clock, s);
        net.attach(ep, [this](const uint8_t* d, uint32_t n, const network::Endpoint& from) {
            if (auto c = host.current()) c->node->onPacket(d, n, from);
        });
        std::string err;
        REQUIRE_MESSAGE(controller->importPackage(source, &err), err);
    }

    std::shared_ptr<const domain::DeviceState> state() const { return host.current()->node->device().snapshot(); }
    CommandStatus submit(const Command& c) { return controller->submit(c); }

    // The stream of a room slot, by bus input id
    const domain::StreamState* slot(size_t index) const {
        const auto s = state();
        static domain::StreamState copy;
        const domain::StreamState* found = s->findStream(node::kFirstPeerInputId + static_cast<audiobus::StreamId>(index));
        if (!found) return nullptr;
        copy = *found;
        return &copy;
    }
};

// Keeps a copy of every datagram a device sends (what anyone on the path, or a relay, would see)
struct Tap final : network::IPacketTransport {
    explicit Tap(network::IPacketTransport& inner) : inner(inner) {}
    void sendPacket(const uint8_t* data, uint32_t size, const network::Endpoint& to) noexcept override {
        sent.emplace_back(data, data + size);
        inner.sendPacket(data, size, to);
    }
    network::IPacketTransport& inner;
    std::vector<std::vector<uint8_t>> sent;
};

bool contains(const std::vector<uint8_t>& d, const std::string& s) { return std::search(d.begin(), d.end(), s.begin(), s.end()) != d.end(); }

struct Lan {
    sim::VirtualScheduler sched;
    sim::SimNetwork net{sched, 3};
    ZeroClock clock;
    uint64_t block = 0;

    Lan() {
        network::initAooRuntime(32u << 20);
        sim::LinkConfig link;
        link.baseDelayMs = 0.2;
        net.setDefaultLink(link);
    }

    void run(std::initializer_list<Device*> devices, double seconds) {
        const double blockNs = kBlock * 1e9 / kRate;
        for (const uint64_t end = block + static_cast<uint64_t>(seconds * kRate / kBlock); block < end; ++block) {
            sched.runUntil(static_cast<uint64_t>(block * blockNs));
            const uint64_t ntp = network::AooSession::ntpFromSeconds(1000.0 + block * blockNs * 1e-9);
            for (Device* d : devices) {
                d->host.processAudioBlock();
                if (auto c = d->host.current()) {
                    c->node->networkPump(ntp);
                    c->node->networkSend();
                }
                d->host.collectRetired();
            }
        }
    }
};

}  // namespace

TEST_CASE("Room codes: twelve hexadecimal digits, typed loosely, shown in three groups") {
    const std::string code = domain::generateRoomCode(counter(0));
    CHECK(code == "0123456789AB");
    std::string out;
    CHECK(domain::normalizeRoomCode("7e1f-2a9c-11b0", out));
    CHECK(out == "7E1F2A9C11B0");
    CHECK(domain::normalizeRoomCode(" 7E1F 2A9C 11B0 ", out));
    CHECK_FALSE(domain::normalizeRoomCode("7E1F2A9C", out));           // the 8-digit codes of before
    CHECK_FALSE(domain::normalizeRoomCode("7E1F2A9C11B", out));    // 11 digits
    CHECK_FALSE(domain::normalizeRoomCode("7E1F2A9C11B00", out));  // 13
    CHECK_FALSE(domain::normalizeRoomCode("7E1F2A9C11BG", out));   // not hexadecimal
    CHECK(domain::formatRoomCode("7E1F2A9C11B0") == "7E1F-2A9C-11B0");
    CHECK(domain::roomIdForCode("7E1F2A9C11B0") == "7e1f2a9c11b0");
    CHECK(domain::normalizePlayerName("  Baptiste ", out));
    CHECK(out == "Baptiste");
    CHECK_FALSE(domain::normalizePlayerName("   ", out));
    CHECK_FALSE(domain::normalizePlayerName(std::string(domain::kMaxPlayerNameLength + 1, 'a'), out));
    CHECK_FALSE(domain::normalizePlayerName("tab\there", out));
    CHECK(domain::normalizeRoomName("", out));
    CHECK(out.empty());
}

TEST_CASE("A room made on the device is joined, renamed, left and forgotten, and everything survives a restart") {
    Lan lan;
    auto store = std::make_shared<node::MemorySettingsStore>();
    auto a = std::make_unique<Device>(lan.net, lan.clock, 1, 220.0, store, 0);
    auto s = a->state();
    CHECK(s->roomsEditable);
    CHECK(s->playerName == "JamZero");
    REQUIRE(s->rooms.size() == 1);  // the package's studio, joined by the package
    CHECK(s->rooms[0].code.empty());
    CHECK(s->roomIndex == 0);

    REQUIRE(a->submit(Command::createRoom()) == CommandStatus::Ok);
    s = a->state();
    REQUIRE(s->rooms.size() == 2);
    const domain::RoomInfo made = s->rooms[1];
    CHECK(made.code == "0123456789AB");
    CHECK(made.id == "0123456789ab");
    CHECK(made.name == "0123-4567-89AB");  // no local name: the code
    CHECK(s->roomIndex == 1);
    // Three slots wait for members, none present yet
    for (size_t i = 0; i < node::kRoomSlots; ++i) {
        const domain::StreamState* st = a->slot(i);
        REQUIRE(st != nullptr);
        CHECK(st->remote);
        CHECK_FALSE(st->present);
    }

    REQUIRE(a->submit(Command::renameRoom(1, " Rehearsal ")) == CommandStatus::Ok);
    s = a->state();
    CHECK(s->rooms[1].name == "Rehearsal");
    CHECK(s->rooms[1].localName == "Rehearsal");
    CHECK(s->roomIndex == 1);  // renaming does not leave
    CHECK(a->submit(Command::renameRoom(0, "Mine")) == CommandStatus::InvalidArgument);  // a package room is not the device's
    CHECK(a->submit(Command::renameRoom(1, std::string(40, 'x'))) == CommandStatus::InvalidArgument);

    REQUIRE(a->submit(Command::setPlayerName("Alice")) == CommandStatus::Ok);
    CHECK(a->state()->playerName == "Alice");
    CHECK(a->submit(Command::setPlayerName("  ")) == CommandStatus::InvalidArgument);

    // A code from someone else: remembered first among the device's rooms and joined
    CHECK(a->submit(Command::joinRoom("0123456789AG")) == CommandStatus::InvalidArgument);
    REQUIRE(a->submit(Command::joinRoom("ab23-cd45-ef01")) == CommandStatus::Ok);
    s = a->state();
    REQUIRE(s->rooms.size() == 3);
    CHECK(s->rooms[1].code == "AB23CD45EF01");
    CHECK(s->rooms[2].code == "0123456789AB");
    CHECK(s->roomIndex == 1);
    REQUIRE(a->submit(Command::joinRoom("AB23CD45EF01")) == CommandStatus::Ok);  // again: nothing added
    CHECK(a->state()->rooms.size() == 3);

    // Forgetting the active room leaves it
    REQUIRE(a->submit(Command::forgetRoom(1)) == CommandStatus::Ok);
    s = a->state();
    REQUIRE(s->rooms.size() == 2);
    CHECK(s->roomIndex == -1);
    CHECK(a->controller->room().empty());
    CHECK(a->submit(Command::forgetRoom(0)) == CommandStatus::InvalidArgument);  // the package's room stays

    REQUIRE(a->submit(Command::selectRoom(1)) == CommandStatus::Ok);
    CHECK(a->state()->roomIndex == 1);
    REQUIRE(a->submit(Command::leaveRoom()) == CommandStatus::Ok);
    CHECK(a->state()->roomIndex == -1);
    REQUIRE(a->submit(Command::selectRoom(1)) == CommandStatus::Ok);

    // A restart: the player name, the rooms and the room come back from the store
    a.reset();
    Device again(lan.net, lan.clock, 1, 220.0, store, 100);
    s = again.state();
    CHECK(s->playerName == "Alice");
    REQUIRE(s->rooms.size() == 2);
    CHECK(s->rooms[1].code == "0123456789AB");
    CHECK(s->rooms[1].name == "Rehearsal");
    CHECK(s->roomIndex == 1);
}

TEST_CASE("A device that cannot make rooms refuses the room commands") {
    Lan lan;
    testing::PackageBuilder pkg;
    testing::makeStandardPackage(pkg);
    sim::SineInput input(1, 220.0, 0.3, kRate);
    sim::CaptureOutput output(2, kRate);
    node::NodeHost host(output, kBlock);
    node::ControllerSettings settings;
    settings.rooms = false;  // a plugin
    node::NodeController controller(host, input, lan.net.transport(network::Endpoint::make(10, 0, 0, 9, 9000)), lan.clock, settings);
    REQUIRE(controller.importPackage(std::make_shared<config::MemoryFileSource>(pkg.source)));
    CHECK_FALSE(host.current()->node->device().snapshot()->roomsEditable);
    CHECK(controller.submit(Command::createRoom()) == CommandStatus::Unsupported);
    CHECK(controller.submit(Command::joinRoom("AB23CD45EF01")) == CommandStatus::Unsupported);
    CHECK(controller.submit(Command::setPlayerName("Bob")) == CommandStatus::Unsupported);
}

TEST_CASE("Two devices on one code find each other, show each other's player name and follow a new one") {
    Lan lan;
    Device a(lan.net, lan.clock, 1, 220.0, std::make_shared<node::MemorySettingsStore>(), 0);
    Device b(lan.net, lan.clock, 5, 330.0, std::make_shared<node::MemorySettingsStore>(), 50);
    REQUIRE(a.submit(Command::setPlayerName("Alice")) == CommandStatus::Ok);
    REQUIRE(b.submit(Command::setPlayerName("Bob")) == CommandStatus::Ok);
    REQUIRE(a.submit(Command::createRoom("Friday")) == CommandStatus::Ok);
    const std::string code = a.state()->rooms[static_cast<size_t>(a.state()->roomIndex)].code;
    REQUIRE(b.submit(Command::joinRoom(domain::formatRoomCode(code))) == CommandStatus::Ok);
    lan.run({&a, &b}, 3.0);

    const domain::StreamState* bobOnA = a.slot(0);
    REQUIRE(bobOnA != nullptr);
    CHECK(bobOnA->present);
    CHECK(bobOnA->name == "Bob");
    CHECK_FALSE(a.slot(1)->present);
    const domain::StreamState* aliceOnB = b.slot(0);
    REQUIRE(aliceOnB != nullptr);
    CHECK(aliceOnB->present);
    CHECK(aliceOnB->name == "Alice");
    CHECK(a.state()->connection == domain::ConnectionState::Connected);
    CHECK(a.host.current()->node->session().stats().activeStreams == 1);  // Bob's audio arrives
    CHECK(b.host.current()->node->session().stats().activeStreams == 1);
    // The local name stays on the device that gave it
    CHECK(a.state()->rooms[static_cast<size_t>(a.state()->roomIndex)].name == "Friday");
    CHECK(b.state()->rooms[static_cast<size_t>(b.state()->roomIndex)].name == domain::formatRoomCode(code));

    REQUIRE(b.submit(Command::setPlayerName("Robert")) == CommandStatus::Ok);
    lan.run({&a, &b}, 1.5);
    CHECK(a.slot(0)->name == "Robert");

    // Bob leaves: his slot on Alice's device is empty again after the timeout
    REQUIRE(b.submit(Command::leaveRoom()) == CommandStatus::Ok);
    lan.run({&a, &b}, 4.0);
    CHECK_FALSE(a.slot(0)->present);
    CHECK(a.slot(0)->name == "Player 2");
}

TEST_CASE("A device whose cable is unplugged says so instead of connecting") {
    Lan lan;
    Device a(lan.net, lan.clock, 1, 220.0, std::make_shared<node::MemorySettingsStore>(), 0);
    REQUIRE(a.submit(Command::leaveRoom()) == CommandStatus::Ok);  // the package's room
    a.link->store(false);
    lan.run({&a}, 0.5);
    CHECK(a.state()->connection == domain::ConnectionState::NoLink);  // the screens say "No room" first
    REQUIRE(a.submit(Command::createRoom("")) == CommandStatus::Ok);
    lan.run({&a}, 0.5);
    CHECK(a.state()->connection == domain::ConnectionState::NoLink);
    a.link->store(true);
    lan.run({&a}, 0.5);
    CHECK(a.state()->connection == domain::ConnectionState::Connecting);  // alone in the room until someone joins
}

TEST_CASE("The screen of a device can be turned upside down, and stays so after a restart") {
    Lan lan;
    testing::PackageBuilder pkg;
    testing::makeStandardPackage(pkg);
    const auto source = std::make_shared<config::MemoryFileSource>(pkg.source);
    sim::SineInput input(1, 220.0, 0.3, kRate);
    sim::CaptureOutput output(2, kRate);
    auto store = std::make_shared<node::MemorySettingsStore>();
    auto& transport = lan.net.transport(network::Endpoint::make(10, 0, 0, 7, 9000));

    {
        // A node without a screen of its own (the desktop) refuses it
        node::NodeHost host(output, kBlock);
        node::NodeController controller(host, input, transport, lan.clock, node::ControllerSettings{});
        REQUIRE(controller.importPackage(source));
        CHECK_FALSE(host.current()->node->device().snapshot()->screenTurnable);
        CHECK(controller.submit(Command::setScreenTurned(true)) == CommandStatus::Unsupported);
    }

    std::vector<bool> applied;  // what the platform was told, in order
    const auto settings = [&] {
        node::ControllerSettings s;
        s.store = store;
        s.onScreenTurned = [&](bool turned) { applied.push_back(turned); };
        return s;
    };
    {
        node::NodeHost host(output, kBlock);
        node::NodeController controller(host, input, transport, lan.clock, settings());
        REQUIRE(controller.importPackage(source));
        CHECK(applied == std::vector<bool>{false});  // the boot applies the saved choice: none yet, the normal way up
        auto s = host.current()->node->device().snapshot();
        CHECK(s->screenTurnable);
        CHECK_FALSE(s->screenTurned);

        REQUIRE(controller.submit(Command::setScreenTurned(true)) == CommandStatus::Ok);
        CHECK(applied == std::vector<bool>{false, true});
        CHECK(host.current()->node->device().snapshot()->screenTurned);
        // A new audio graph (mode change) keeps it, without telling the platform again
        REQUIRE(controller.submit(Command::changeMode(domain::DeviceMode::Audio)) == CommandStatus::Ok);
        CHECK(host.current()->node->device().snapshot()->screenTurned);
        CHECK(applied.size() == 2);
    }

    // A restart: the saved choice comes back and the platform is told at boot
    applied.clear();
    node::NodeHost host(output, kBlock);
    node::NodeController controller(host, input, transport, lan.clock, settings());
    REQUIRE(controller.importPackage(source));
    CHECK(applied == std::vector<bool>{true});
    CHECK(host.current()->node->device().snapshot()->screenTurned);

    // The text form keeps it on a line of its own
    node::SavedSettings saved;
    REQUIRE(store->load(saved));
    CHECK(saved.screenTurned);
    node::SavedSettings decoded;
    REQUIRE(node::decodeSettings(node::encodeSettings(saved), decoded));
    CHECK(decoded.screenTurned);
    CHECK(node::encodeSettings(saved).find("screen=turned\n") != std::string::npos);
}

TEST_CASE("An encrypted room: the wire carries only envelopes and handshakes, never the code, the names or the audio") {
    Lan lan;
    Tap tapA(lan.net.transport(network::Endpoint::make(10, 0, 0, 1, 9000)));
    Tap tapB(lan.net.transport(network::Endpoint::make(10, 0, 0, 5, 9000)));
    Device a(lan.net, lan.clock, 1, 220.0, std::make_shared<node::MemorySettingsStore>(), 0, &tapA);
    Device b(lan.net, lan.clock, 5, 330.0, std::make_shared<node::MemorySettingsStore>(), 50, &tapB);
    REQUIRE(a.submit(Command::setPlayerName("Alice Martin")) == CommandStatus::Ok);
    REQUIRE(b.submit(Command::setPlayerName("Bob Durand")) == CommandStatus::Ok);
    REQUIRE(a.submit(Command::createRoom("Friday night")) == CommandStatus::Ok);
    const std::string code = a.state()->rooms[static_cast<size_t>(a.state()->roomIndex)].code;
    REQUIRE(code.size() == 12);
    REQUIRE(b.submit(Command::joinRoom(code)) == CommandStatus::Ok);
    tapA.sent.clear();
    tapB.sent.clear();
    lan.run({&a, &b}, 3.0);
    REQUIRE(a.slot(0)->present);
    CHECK(a.slot(0)->name == "Bob Durand");
    CHECK(a.host.current()->node->session().stats().activeStreams == 1);  // the audio arrives, decrypted
    CHECK(b.host.current()->node->session().stats().activeStreams == 1);

    size_t envelopes = 0, handshakes = 0;
    for (const Tap* t : {&tapA, &tapB}) {
        for (const auto& d : t->sent) {
            const bool envelope = network::isEnvelope(d.data(), d.size());
            const bool handshake = network::isSecurityDatagram(d.data(), d.size());
            CHECK((envelope || handshake));
            envelopes += envelope;
            handshakes += handshake;
            // Strings long enough that random ciphertext does not hold them by chance (3 bytes did, about once in 50 runs)
            for (const char* clear : {"JZLAN", "JZCLK", "/aoo/", "Alice Martin", "Bob Durand", "Friday night"}) CHECK_FALSE(contains(d, clear));
            CHECK_FALSE(contains(d, code));
            CHECK_FALSE(contains(d, code.substr(4)));  // the secret part of the code, in any form an observer could read
        }
    }
    CHECK(envelopes > 1000);  // AoO blocks, announces and clock pings
    CHECK(handshakes > 0);
    network::SecureRoomStatus sa;
    REQUIRE(a.host.current()->node->securityStatus(sa));
    CHECK(sa.security.members == 1);
    CHECK(sa.sendKey != 0);
    CHECK(sa.open.forged == 0);
    CHECK(sa.open.replayed == 0);
}

TEST_CASE("A device with a wrong code (same tag) gets no slot, hears nothing and is heard by nobody") {
    Lan lan;
    Device a(lan.net, lan.clock, 1, 220.0, std::make_shared<node::MemorySettingsStore>(), 0);
    Device b(lan.net, lan.clock, 5, 330.0, std::make_shared<node::MemorySettingsStore>(), 50);
    Device c(lan.net, lan.clock, 9, 440.0, std::make_shared<node::MemorySettingsStore>(), 90);
    REQUIRE(a.submit(Command::createRoom("")) == CommandStatus::Ok);
    const std::string code = a.state()->rooms[static_cast<size_t>(a.state()->roomIndex)].code;
    REQUIRE(b.submit(Command::joinRoom(code)) == CommandStatus::Ok);
    REQUIRE(c.submit(Command::joinRoom(code.substr(0, 4) + "FFFFFFFF")) == CommandStatus::Ok);
    lan.run({&a, &b, &c}, 5.0);
    CHECK(a.slot(0)->present);       // b
    CHECK_FALSE(a.slot(1)->present);  // c never took a slot
    CHECK(a.host.current()->node->session().stats().activeStreams == 1);
    CHECK(c.host.current()->node->session().stats().activeStreams == 0);
    CHECK_FALSE(c.slot(0)->present);
    network::SecureRoomStatus sc;
    REQUIRE(c.host.current()->node->securityStatus(sc));
    CHECK(sc.security.members == 0);
    CHECK(sc.sendKey == 0);
    CHECK(sc.security.handshakesFailed + sc.security.handshakesTimedOut > 0);
}

TEST_CASE("An encrypted room moves to the shorter IPv6 path without a gap, and back to IPv4 when IPv6 dies") {
    Lan lan;
    Device a(lan.net, lan.clock, 1, 220.0, std::make_shared<node::MemorySettingsStore>(), 0);
    Device b(lan.net, lan.clock, 5, 330.0, std::make_shared<node::MemorySettingsStore>(), 50);
    network::Endpoint a6, b6;
    REQUIRE(network::Endpoint::parse("2001:db8:a::1", 9000, a6));
    REQUIRE(network::Endpoint::parse("2001:db8:b::5", 9000, b6));
    lan.net.addIpv6(a.ep, a6);
    lan.net.addIpv6(b.ep, b6);
    sim::LinkConfig l4, l6;
    l4.baseDelayMs = 6.0;
    l6.baseDelayMs = 4.0;
    for (auto [x, y] : {std::pair{a.ep, b.ep}, std::pair{b.ep, a.ep}}) lan.net.setLink(x, y, l4);
    for (auto [x, y] : {std::pair{a6, b6}, std::pair{b6, a6}}) lan.net.setLink(x, y, l6);
    a.controller->setIpv6Addresses({a6});
    b.controller->setIpv6Addresses({b6});

    REQUIRE(a.submit(Command::createRoom("Friday")) == CommandStatus::Ok);
    const std::string code = a.state()->rooms[static_cast<size_t>(a.state()->roomIndex)].code;
    REQUIRE(b.submit(Command::joinRoom(code)) == CommandStatus::Ok);  // a node rebuilt: the addresses carry over
    lan.run({&a, &b}, 5.0);
    node::AudioNode& na = *a.host.current()->node;
    node::AudioNode& nb = *b.host.current()->node;
    REQUIRE(na.session().stats().activeStreams == 1);
    REQUIRE(nb.session().stats().activeStreams == 1);
    auto paths = na.pathStatus();
    REQUIRE(paths.size() == 1);
    CHECK(paths[0].identity == b.ep);
    CHECK(paths[0].path[1].address == b6);
    CHECK(paths[0].active == 0);  // measured, not yet held for 10 s
    const network::NetworkStats before = nb.session().stats();

    lan.run({&a, &b}, 12.0);
    paths = na.pathStatus();
    REQUIRE(paths.size() == 1);
    CHECK(paths[0].active == 1);
    CHECK(paths[0].switches == 1);
    // Round trips 12 and 8 ms; arrivals are stamped with the last pump's time here, up to a block early
    CHECK(paths[0].path[0].rttUs - paths[0].path[1].rttUs == doctest::Approx(4000).epsilon(0.1));
    CHECK(paths[0].path[1].rttUs > 6500);
    REQUIRE(nb.pathStatus().size() == 1);
    CHECK(nb.pathStatus()[0].active == 1);
    const uint64_t v6Delivered = lan.net.stats(a6, b6).delivered;
    lan.run({&a, &b}, 3.0);
    CHECK(lan.net.stats(a6, b6).delivered - v6Delivered > 1500);  // the audio (750 blocks a second) now goes over IPv6

    // The same AoO stream throughout: no restart, no underrun, nothing dropped, still one stream; the room is still sealed
    const network::NetworkStats after = nb.session().stats();
    CHECK(after.activeStreams == 1);
    CHECK(after.streamStarts == before.streamStarts);
    CHECK(after.bufferUnderruns == before.bufferUnderruns);
    CHECK(after.rxQueueUnderruns == before.rxQueueUnderruns);
    CHECK(after.blocksDropped == before.blocksDropped);
    network::SecureRoomStatus sb;
    REQUIRE(nb.securityStatus(sb));
    CHECK(sb.security.members == 1);
    CHECK(sb.open.forged == 0);

    // IPv6 dies: back to the IPv4 identity within the loss time, the stream goes on
    lan.net.setLinkUp(a6, b6, false);
    lan.net.setLinkUp(b6, a6, false);
    lan.run({&a, &b}, 1.5);
    paths = na.pathStatus();
    REQUIRE(paths.size() == 1);
    CHECK(paths[0].active == 0);
    CHECK(paths[0].switches == 2);
    lan.run({&a, &b}, 3.0);
    // About a second of audio was lost on the way (the stream is still the same one); the room's members stayed
    network::SecureRoomStatus sa2;
    REQUIRE(na.securityStatus(sa2));
    CHECK(sa2.security.members == 1);
    CHECK(sa2.security.handshakesOk == 1);
    CHECK(nb.session().stats().activeStreams == 1);
    CHECK(nb.session().stats().streamStarts == before.streamStarts);
}

TEST_CASE("An encrypted room hears again after a network outage longer than the peer timeout") {
    Lan lan;
    Device a(lan.net, lan.clock, 1, 220.0, std::make_shared<node::MemorySettingsStore>(), 0);
    Device b(lan.net, lan.clock, 5, 330.0, std::make_shared<node::MemorySettingsStore>(), 50);
    REQUIRE(a.submit(Command::createRoom("Friday")) == CommandStatus::Ok);
    const std::string code = a.state()->rooms[static_cast<size_t>(a.state()->roomIndex)].code;
    REQUIRE(b.submit(Command::joinRoom(code)) == CommandStatus::Ok);
    lan.run({&a, &b}, 5.0);
    node::AudioNode& na = *a.host.current()->node;
    node::AudioNode& nb = *b.host.current()->node;
    REQUIRE(na.session().stats().activeStreams == 1);
    REQUIRE(nb.session().stats().activeStreams == 1);
    // 30 s without a datagram either way: every member leaves, every route and channel is dropped
    lan.net.setLinkUp(a.ep, b.ep, false);
    lan.net.setLinkUp(b.ep, a.ep, false);
    lan.run({&a, &b}, 30.0);
    lan.net.setLinkUp(a.ep, b.ep, true);
    lan.net.setLinkUp(b.ep, a.ep, true);
    lan.run({&a, &b}, 10.0);
    const uint64_t inA = na.session().stats().packetsReceived, inB = nb.session().stats().packetsReceived;
    lan.run({&a, &b}, 2.0);
    CHECK(na.session().stats().packetsReceived - inA > 1000);
    CHECK(nb.session().stats().packetsReceived - inB > 1000);
    CHECK(na.session().stats().activeStreams == 1);
    CHECK(nb.session().stats().activeStreams == 1);
    network::SecureRoomStatus s;
    REQUIRE(na.securityStatus(s));
    CHECK(s.security.members == 1);
}
