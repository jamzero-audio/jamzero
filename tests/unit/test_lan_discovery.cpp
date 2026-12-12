#include <doctest.h>

#include <map>
#include <memory>
#include <vector>

#include "jamzero/network/lan_discovery.hpp"

using namespace jamzero::network;
using Kind = LanDiscovery::Event::Kind;

TEST_CASE("Announces round-trip and malformed ones are rejected") {
    uint8_t buf[kLanAnnounceMaxBytes];
    const size_t n = encodeLanAnnounce({0xA1B2C3D4u, "jam-room_2", "Baptiste", {{7, 1}, {9, 300}}}, buf, sizeof(buf));
    REQUIRE(n == 11 + 10 + 1 + 8 + 1 + 12 + 1);
    CHECK(isLanAnnounce(buf, static_cast<uint32_t>(n)));
    LanAnnounce a;
    REQUIRE(decodeLanAnnounce(buf, static_cast<uint32_t>(n), a));
    CHECK(a.instance == 0xA1B2C3D4u);
    CHECK(a.room == "jam-room_2");
    CHECK(a.name == "Baptiste");
    REQUIRE(a.routes.size() == 2);
    CHECK(a.routes[1].instance == 9);
    CHECK(a.routes[1].sink == 300);

    CHECK(encodeLanAnnounce({1, "", "", {}}, buf, sizeof(buf)) == 0);
    CHECK(encodeLanAnnounce({1, "Bad Room", "", {}}, buf, sizeof(buf)) == 0);
    CHECK(encodeLanAnnounce({1, std::string(33, 'a'), "", {}}, buf, sizeof(buf)) == 0);
    CHECK(encodeLanAnnounce({1, "room", std::string(kLanMaxName + 1, 'a'), {}}, buf, sizeof(buf)) == 0);  // name too long
    CHECK(encodeLanAnnounce({1, "room", "tab\there", {}}, buf, sizeof(buf)) == 0);                          // not printable
    CHECK(encodeLanAnnounce({1, "room", "", {{2, 0}}}, buf, sizeof(buf)) == 0);   // sink 0
    CHECK(encodeLanAnnounce({1, "room", "", std::vector<LanAnnounce::Route>(kLanMaxRoutes + 1, {2, 1})}, buf, sizeof(buf)) == 0);
    CHECK(encodeLanAnnounce({1, "room", "", {}}, buf, 10) == 0);
    // The longest announce fits the buffer size the node uses
    Endpoint g1, g2;
    REQUIRE(Endpoint::parse("2001:db8::1", 9000, g1));
    REQUIRE(Endpoint::parse("2a01:cb05::2", 9001, g2));
    CHECK(encodeLanAnnounce({1, std::string(32, 'a'), std::string(kLanMaxName, 'n'), std::vector<LanAnnounce::Route>(kLanMaxRoutes, {2, 1}),
                             {g1, g2}},
                            buf, sizeof(buf)) == kLanAnnounceMaxBytes);

    // Layout of {7, "room", "Al", {{3, 5}}}: magic 0-4, version 5, instance 6-9, room length 10, room 11-14, name length 15,
    // name 16-17, route count 18, route 19-24 (instance 19-22, sink 23-24), address count 25
    uint8_t bad[kLanAnnounceMaxBytes];
    const size_t m = encodeLanAnnounce({7, "room", "Al", {{3, 5}}}, bad, sizeof(bad));
    REQUIRE(m == 26);
    REQUIRE(decodeLanAnnounce(bad, static_cast<uint32_t>(m), a));
    CHECK(a.name == "Al");
    CHECK_FALSE(decodeLanAnnounce(bad, static_cast<uint32_t>(m - 1), a));  // truncated
    bad[5] = 2;                                                           // the version before the addresses
    CHECK_FALSE(decodeLanAnnounce(bad, static_cast<uint32_t>(m), a));
    bad[5] = kLanAnnounceVersion;
    bad[11] = 'R';  // upper case is not a room id
    CHECK_FALSE(decodeLanAnnounce(bad, static_cast<uint32_t>(m), a));
    bad[11] = 'r';
    bad[16] = 0x07;  // a control character in the name
    CHECK_FALSE(decodeLanAnnounce(bad, static_cast<uint32_t>(m), a));
    bad[16] = 'A';
    bad[15] = 30;  // a name longer than the datagram
    CHECK_FALSE(decodeLanAnnounce(bad, static_cast<uint32_t>(m), a));
    bad[15] = 2;
    bad[18] = 9;  // more routes than the datagram holds
    CHECK_FALSE(decodeLanAnnounce(bad, static_cast<uint32_t>(m), a));
    bad[18] = 1;
    bad[23] = 0;
    bad[24] = 0;  // sink 0
    CHECK_FALSE(decodeLanAnnounce(bad, static_cast<uint32_t>(m), a));

    bad[24] = 5;
    bad[25] = 1;  // an address the datagram does not hold
    CHECK_FALSE(decodeLanAnnounce(bad, static_cast<uint32_t>(m), a));

    const uint8_t aoo[] = {'/', 'a', 'o', 'o', '/'};
    CHECK_FALSE(isLanAnnounce(aoo, sizeof(aoo)));
}

namespace {

// Nodes exchanging their announces directly (no network), with the destinations each one would send to
struct Room {
    struct Node {
        std::unique_ptr<LanDiscovery> d;
        Endpoint ep;
        bool alive = true;
        std::map<Endpoint, uint32_t> sendTo;    // member -> its sink for our stream
        std::map<size_t, Endpoint> slotOwner;  // our slot -> member
    };
    std::vector<Node> nodes;

    void add(uint32_t instance, std::vector<uint32_t> sinks) {
        Node n;
        n.d = std::make_unique<LanDiscovery>(instance, "band", std::move(sinks));
        n.ep = Endpoint::make(169, 254, 0, static_cast<uint8_t>(nodes.size() + 1), 9000);
        nodes.push_back(std::move(n));
    }

    void apply(Node& n, const LanDiscovery::Event& e) {
        switch (e.kind) {
            case Kind::Joined: n.slotOwner[e.slot] = e.peer; break;
            case Kind::Route:
                if (e.remoteSink) n.sendTo[e.peer] = e.remoteSink;
                else n.sendTo.erase(e.peer);
                break;
            case Kind::Moved: break;
            case Kind::Named: break;
            case Kind::Left:
                n.sendTo.erase(e.peer);
                n.slotOwner.erase(e.slot);
                break;
        }
    }

    // Runs every node's announces and expiries for `ms`, 100 ms steps
    void run(uint64_t& now, uint64_t ms) {
        for (const uint64_t end = now + ms; now < end; now += 100) {
            for (Node& from : nodes) {
                if (!from.alive) continue;
                uint8_t buf[kLanAnnounceMaxBytes];
                const size_t size = from.d->announceDue(now, buf, sizeof(buf));
                if (size == 0) continue;
                LanAnnounce a;
                REQUIRE(decodeLanAnnounce(buf, static_cast<uint32_t>(size), a));
                for (Node& to : nodes) {
                    if (&to == &from || !to.alive) continue;
                    LanDiscovery::Event ev[LanDiscovery::kMaxEventsPerAnnounce];
                    const size_t k = to.d->onAnnounce(a, from.ep, now, ev);
                    for (size_t i = 0; i < k; ++i) apply(to, ev[i]);
                }
            }
            for (Node& n : nodes) {
                LanDiscovery::Event e;
                while (n.d->expire(now, e)) apply(n, e);
            }
        }
    }

    // j's sink for i's stream (0 if j holds no slot for i)
    uint32_t sinkOf(const Node& j, const Node& i, const std::vector<uint32_t>& sinksOfJ) const {
        for (const auto& [slot, owner] : j.slotOwner) {
            if (owner == i.ep) return sinksOfJ[slot];
        }
        return 0;
    }
};

}  // namespace

TEST_CASE("Three nodes send each other's stream to the sink the receiver reserved") {
    Room room;
    const std::vector<uint32_t> sinks{1, 2};
    room.add(100, sinks);
    room.add(200, sinks);
    room.add(300, sinks);
    uint64_t now = 0;
    room.run(now, 2500);
    for (const auto& i : room.nodes) {
        CHECK(i.d->members() == 2);
        for (const auto& j : room.nodes) {
            if (&i == &j) continue;
            const uint32_t expected = room.sinkOf(j, i, sinks);
            CHECK(expected != 0);
            REQUIRE(i.sendTo.count(j.ep) == 1);
            CHECK(i.sendTo.at(j.ep) == expected);  // i sends to the sink j holds for i, never to one j gave a third node
        }
    }
}

TEST_CASE("A full room ignores a newcomer on both sides until a slot is freed") {
    Room room;
    const std::vector<uint32_t> one{5};
    room.add(100, one);
    room.add(200, one);
    uint64_t now = 0;
    room.run(now, 2500);
    REQUIRE(room.nodes[0].sendTo.at(room.nodes[1].ep) == 5);

    room.add(300, one);  // both members are full
    room.run(now, 2500);
    const auto& late = room.nodes[2];
    CHECK(late.sendTo.empty());  // nobody lists it: it sends to no one
    CHECK(room.nodes[0].sendTo.count(late.ep) == 0);
    CHECK(room.nodes[0].d->announcesIgnored() > 0);

    room.nodes[1].alive = false;  // 200 leaves: its slot on 100 is freed after the timeout, and 300 takes it
    room.run(now, 5000);
    CHECK(room.nodes[0].sendTo.count(room.nodes[1].ep) == 0);
    CHECK(room.nodes[0].sendTo.at(late.ep) == 5);
    CHECK(late.sendTo.at(room.nodes[0].ep) == 5);
}

TEST_CASE("A member that stops receiving is no longer sent to") {
    LanDiscovery d(100, "band", {1});
    const Endpoint b = Endpoint::make(169, 254, 1, 2, 9000);
    LanDiscovery::Event ev[LanDiscovery::kMaxEventsPerAnnounce];
    REQUIRE(d.onAnnounce({200, "band", "", {{100, 4}}}, b, 0, ev) == 2);
    CHECK(ev[0].kind == Kind::Joined);
    CHECK(ev[1].kind == Kind::Route);
    CHECK(ev[1].remoteSink == 4);
    CHECK(d.onAnnounce({200, "band", "", {{100, 4}}}, b, 500, ev) == 0);
    REQUIRE(d.onAnnounce({200, "band", "", {}}, b, 1000, ev) == 1);  // its slot for us is gone
    CHECK(ev[0].kind == Kind::Route);
    CHECK(ev[0].remoteSink == 0);
    CHECK(ev[0].previousSink == 4);
    const Endpoint moved = Endpoint::make(169, 254, 9, 9, 9000);
    REQUIRE(d.onAnnounce({200, "band", "", {{100, 6}}}, moved, 1500, ev) == 2);
    CHECK(ev[0].kind == Kind::Moved);
    CHECK(ev[0].previous == b);
    CHECK(ev[1].kind == Kind::Route);
    CHECK(ev[1].peer == moved);
    CHECK(ev[1].remoteSink == 6);
    CHECK_FALSE(d.onAnnounce({100, "band", "", {}}, b, 1600, ev));    // our own echo
    CHECK_FALSE(d.onAnnounce({300, "other", "", {}}, b, 1600, ev));   // another room
}

TEST_CASE("A member's player name comes with it and follows its changes") {
    LanDiscovery d(100, "band", {1, 2}, 1000, 3000, "Alice");
    const Endpoint b = Endpoint::make(169, 254, 1, 2, 9000);
    LanDiscovery::Event ev[LanDiscovery::kMaxEventsPerAnnounce];
    REQUIRE(d.onAnnounce({200, "band", "Bob", {}}, b, 0, ev) == 1);
    CHECK(ev[0].kind == Kind::Joined);
    CHECK(ev[0].name == "Bob");
    CHECK(d.onAnnounce({200, "band", "Bob", {}}, b, 500, ev) == 0);
    REQUIRE(d.onAnnounce({200, "band", "Bobby", {}}, b, 1000, ev) == 1);
    CHECK(ev[0].kind == Kind::Named);
    CHECK(ev[0].slot == 0);
    CHECK(ev[0].name == "Bobby");

    // Our announces carry our name, and a new one from the next announce on
    uint8_t buf[kLanAnnounceMaxBytes];
    LanAnnounce a;
    REQUIRE(decodeLanAnnounce(buf, static_cast<uint32_t>(d.announceDue(0, buf, sizeof(buf))), a));
    CHECK(a.name == "Alice");
    d.setName("Al\x01" "ce with a name far too long for the announce");
    CHECK(d.name().size() == kLanMaxName);
    CHECK(d.name().substr(0, 4) == "Al?c");
    REQUIRE(decodeLanAnnounce(buf, static_cast<uint32_t>(d.announceDue(1000, buf, sizeof(buf))), a));
    CHECK(a.name == d.name());
}

TEST_CASE("Announces carry the announcer's global IPv6 paths, and only those") {
    Endpoint g, h;
    REQUIRE(Endpoint::parse("2001:861:5871:3a80:8678:48ff:fe9c:5d1b", 9000, g));
    REQUIRE(Endpoint::parse("fd3c:303a:2e4e:430a::1", 9000, h));  // unique local: allowed (another site's own prefix)
    uint8_t buf[kLanAnnounceMaxBytes];
    const size_t n = encodeLanAnnounce({5, "room", "", {}, {g, h}}, buf, sizeof(buf));
    REQUIRE(n == 11 + 4 + 1 + 1 + 1 + 36);
    LanAnnounce a;
    REQUIRE(decodeLanAnnounce(buf, static_cast<uint32_t>(n), a));
    REQUIRE(a.addresses.size() == 2);
    CHECK(a.addresses[0] == g);
    CHECK(a.addresses[1] == h);

    const auto ep = [](const char* text, uint16_t port) {
        Endpoint e;
        REQUIRE(Endpoint::parse(text, port, e));
        return e;
    };
    for (const Endpoint& bad : {ep("fe80::1", 9000), ep("ff02::1", 9000), ep("::1", 9000), ep("::", 9000), ep("::1.2.3.4", 9000),
                                ep("2001:db8::1", 0), Endpoint::make(10, 0, 0, 1, 9000)}) {
        CHECK_FALSE(isAnnounceableIpv6(bad));
        CHECK(encodeLanAnnounce({5, "room", "", {}, {bad}}, buf, sizeof(buf)) == 0);
    }
    CHECK(encodeLanAnnounce({5, "room", "", {}, {g, g, g}}, buf, sizeof(buf)) == 0);  // too many
    // A link-local address written into a valid announce is refused at decode
    REQUIRE(encodeLanAnnounce({5, "room", "", {}, {g}}, buf, sizeof(buf)) == n - 18);
    buf[n - 18 - 18 + 0] = 0xFE;
    buf[n - 18 - 18 + 1] = 0x80;
    CHECK_FALSE(decodeLanAnnounce(buf, static_cast<uint32_t>(n - 18), a));

    // setAddresses keeps the announceable ones, at most two, in our announces
    LanDiscovery d(3, "room", {1});
    d.setAddresses({ep("fe80::1", 9000), g, h, g});
    REQUIRE(d.addresses().size() == 2);
    const size_t k = d.announceDue(0, buf, sizeof(buf));
    REQUIRE(k > 0);
    REQUIRE(decodeLanAnnounce(buf, static_cast<uint32_t>(k), a));
    CHECK(a.addresses == std::vector<Endpoint>{g, h});
}
