#include <doctest.h>

#include <vector>

#include "jamzero/network/path_selector.hpp"
#include "jamzero/sim/sim_network.hpp"
#include "jamzero/sim/virtual_scheduler.hpp"

using namespace jamzero;
using network::Endpoint;
using network::PathSelector;

namespace {

Endpoint v6(const char* text, uint16_t port = 9000) {
    Endpoint e;
    REQUIRE(Endpoint::parse(text, port, e));
    return e;
}

// Two nodes on the simulated network, each with an IPv4 and an IPv6 address; A sends a "block" to B's identity every
// 10 ms. `selectorB` false: B is an older node (no path selector, so it never answers probes)
struct Pair {
    sim::VirtualScheduler sched;
    sim::SimNetwork net{sched, 7};
    Endpoint a4 = Endpoint::make(10, 0, 0, 1, 9000), b4 = Endpoint::make(10, 0, 0, 2, 9000);
    Endpoint a6 = v6("2001:db8::1"), b6 = v6("2001:db8::2");
    PathSelector a{net.transport(a4), 1};
    PathSelector b{net.transport(b4), 2};
    bool selectorB = true;
    std::vector<Endpoint> blocksAtB;  // the sender B's upper layers saw for each block
    uint64_t now() const { return sched.nowNs(); }

    explicit Pair(double delay4Ms, double delay6Ms, bool withSelectorB = true) : selectorB(withSelectorB) {
        net.attach(a4, [this](const uint8_t* d, uint32_t n, const Endpoint& from) {
            Endpoint f = from;
            a.onDatagram(d, n, f, int64_t(sched.nowNs() / 1000));
        });
        net.attach(b4, [this](const uint8_t* d, uint32_t n, const Endpoint& from) {
            Endpoint f = from;
            if (selectorB && b.onDatagram(d, n, f, int64_t(sched.nowNs() / 1000))) return;
            if (!network::isPathDatagram(d, n)) blocksAtB.push_back(f);
        });
        net.addIpv6(a4, a6);
        net.addIpv6(b4, b6);
        sim::LinkConfig l4, l6;
        l4.baseDelayMs = delay4Ms;
        l6.baseDelayMs = delay6Ms;
        for (auto [x, y] : {std::pair{a4, b4}, std::pair{b4, a4}}) net.setLink(x, y, l4);
        for (auto [x, y] : {std::pair{a6, b6}, std::pair{b6, a6}}) net.setLink(x, y, l6);
        REQUIRE(a.setPaths(b4, &b6, 1));
        if (selectorB) REQUIRE(b.setPaths(a4, &a6, 1));
    }

    // Runs `seconds`: both pump every 2 ms, A sends a block every 10 ms
    void run(double seconds) {
        const uint64_t end = sched.nowNs() + uint64_t(seconds * 1e9);
        while (sched.nowNs() < end) {
            const uint64_t t = sched.nowNs() + 2000000;
            const int64_t us = int64_t(t / 1000);
            sched.schedule(t, [this, us] {
                a.pump(us);
                if (selectorB) b.pump(us);
                if ((us / 2000) % 5 == 0) {
                    const uint8_t block[64] = {1};
                    a.sendPacket(block, sizeof(block), b4);
                }
            });
            sched.runUntil(t);
        }
    }

    PathSelector::MemberStatus statusOfB() {
        PathSelector::MemberStatus s[PathSelector::kMaxMembers];
        REQUIRE(a.status(s, PathSelector::kMaxMembers) == 1);
        return s[0];
    }
};

}  // namespace

TEST_CASE("a path shorter by the margin for the stable time takes the traffic; upper layers keep seeing the identity") {
    Pair p(6.0, 4.0);
    p.run(8.0);
    CHECK(p.a.activePath(p.b4) == p.b4);  // measured, but not yet stable for 10 s
    const auto s = p.statusOfB();
    CHECK(s.paths == 2);
    CHECK(s.path[0].rttUs == doctest::Approx(12000).epsilon(0.05));
    CHECK(s.path[1].rttUs == doctest::Approx(8000).epsilon(0.05));
    CHECK(s.path[0].alive);
    CHECK(s.path[1].alive);
    p.run(4.0);
    CHECK(p.a.activePath(p.b4) == p.b6);
    CHECK(p.statusOfB().switches == 1);
    const uint64_t onV6 = p.net.stats(p.a6, p.b6).delivered;
    p.run(2.0);
    CHECK(p.net.stats(p.a6, p.b6).delivered - onV6 >= 190);  // the blocks (and probes) now go over IPv6
    // Every block B received, on either path, came up as from A's identity
    REQUIRE(p.blocksAtB.size() > 1000);
    for (const auto& f : p.blocksAtB) CHECK(f == p.a4);
    // B chose the same for its side
    CHECK(p.b.activePath(p.a4) == p.a6);
}

TEST_CASE("the same paths given again (each announce) keep the time a switch has been held") {
    Pair p(6.0, 4.0);
    for (int i = 0; i < 12; ++i) {
        p.run(1.0);
        REQUIRE(p.a.setPaths(p.b4, &p.b6, 1));
    }
    CHECK(p.a.activePath(p.b4) == p.b6);
}

TEST_CASE("a path shorter by less than the margin is never taken") {
    Pair p(5.0, 4.8);  // 0.4 ms of round trip
    p.run(30.0);
    CHECK(p.a.activePath(p.b4) == p.b4);
    CHECK(p.statusOfB().switches == 0);
}

TEST_CASE("a path that dies hands the traffic to one that lives, and the identity takes it back") {
    Pair p(6.0, 4.0);
    p.run(14.0);
    REQUIRE(p.a.activePath(p.b4) == p.b6);
    p.net.setLinkUp(p.a6, p.b6, false);
    p.net.setLinkUp(p.b6, p.a6, false);
    p.run(0.7);
    CHECK(p.a.activePath(p.b4) == p.b6);  // not dead yet (1 s without an echo)
    p.run(0.5);
    CHECK(p.a.activePath(p.b4) == p.b4);
    // The IPv6 path back: it has to win for the stable time again (its window still holds older measurements)
    p.net.setLinkUp(p.a6, p.b6, true);
    p.net.setLinkUp(p.b6, p.a6, true);
    p.run(5.0);
    CHECK(p.a.activePath(p.b4) == p.b4);
    p.run(8.0);
    CHECK(p.a.activePath(p.b4) == p.b6);
    CHECK(p.statusOfB().switches == 3);
}

TEST_CASE("an identity that never echoes while another path does is dead after the loss time") {
    Pair p(6.0, 8.0);  // IPv6 longer, but IPv4 blocked from the start (a firewall)
    p.net.setLinkUp(p.a4, p.b4, false);
    p.run(0.5);
    CHECK(p.a.activePath(p.b4) == p.b4);
    p.run(1.0);
    CHECK(p.a.activePath(p.b4) == p.b6);
}

TEST_CASE("a member that stops echoing on every path (restarted without probes) gets its identity back") {
    Pair p(6.0, 4.0);
    p.run(14.0);
    REQUIRE(p.a.activePath(p.b4) == p.b6);
    p.selectorB = false;  // B restarts as an older node: its blocks still come in, no echo any more
    p.run(0.7);
    CHECK(p.a.activePath(p.b4) == p.b6);
    p.run(0.5);
    CHECK(p.a.activePath(p.b4) == p.b4);
    CHECK(p.statusOfB().switches == 2);
    p.run(10.0);
    CHECK(p.a.activePath(p.b4) == p.b4);
    CHECK(p.statusOfB().switches == 2);
}

TEST_CASE("a member removed and given its paths again is measured afresh") {
    Pair p(6.0, 4.0);
    p.run(14.0);
    REQUIRE(p.a.activePath(p.b4) == p.b6);
    p.a.removeMember(p.b4);
    REQUIRE(p.a.setPaths(p.b4, &p.b6, 1));
    CHECK(p.a.activePath(p.b4) == p.b4);
    CHECK(p.statusOfB().switches == 0);
    p.run(14.0);
    CHECK(p.a.activePath(p.b4) == p.b6);
}

TEST_CASE("a member that never answers probes (an older node) keeps its identity") {
    Pair p(6.0, 4.0, false);
    p.run(20.0);
    CHECK(p.a.activePath(p.b4) == p.b4);
    CHECK(p.statusOfB().switches == 0);
    CHECK(p.statusOfB().path[0].rttUs == -1);
}

TEST_CASE("path datagrams: format, foreign echoes, the echo limit") {
    sim::VirtualScheduler sched;
    sim::SimNetwork net(sched, 1);
    const Endpoint me = Endpoint::make(10, 0, 0, 1, 1), peer = Endpoint::make(10, 0, 0, 2, 1);
    std::vector<std::vector<uint8_t>> out;
    net.attach(me, [](const uint8_t*, uint32_t, const Endpoint&) {});
    net.attach(peer, [&](const uint8_t* d, uint32_t n, const Endpoint&) { out.emplace_back(d, d + n); });
    network::PathSelectorConfig cfg;
    cfg.echoesPerSecond = 3;
    PathSelector s(net.transport(me), 3, cfg);

    uint8_t probe[network::kPathDatagramBytes] = {'J', 'Z', 'P', 'T', 'H', 1, 0, 1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(network::isPathDatagram(probe, sizeof(probe)));
    CHECK_FALSE(network::isPathDatagram(probe, sizeof(probe) - 1));
    uint8_t v2[network::kPathDatagramBytes];
    std::copy(probe, probe + sizeof(probe), v2);
    v2[5] = 2;
    CHECK_FALSE(network::isPathDatagram(v2, sizeof(v2)));

    for (int i = 0; i < 5; ++i) {
        Endpoint from = peer;
        CHECK(s.onDatagram(probe, sizeof(probe), from, 1000000));
    }
    sched.runUntil(100000000);
    REQUIRE(out.size() == 3);  // three a second at most
    CHECK(out[0][6] == 1);     // an echo
    CHECK(std::equal(out[0].begin() + 7, out[0].end(), probe + 7));  // of the probe's nonce
    Endpoint from = peer;
    CHECK(s.onDatagram(probe, sizeof(probe), from, 2000000));  // a new second
    sched.runUntil(200000000);
    CHECK(out.size() == 4);

    // An echo nobody asked for changes nothing; an ordinary datagram from an unknown sender passes as it is
    const Endpoint other = Endpoint::make(10, 0, 0, 9, 1);
    REQUIRE(s.setPaths(peer, &other, 1));
    uint8_t echo[network::kPathDatagramBytes];
    std::copy(probe, probe + sizeof(probe), echo);
    echo[6] = 1;
    Endpoint e = other;
    CHECK(s.onDatagram(echo, sizeof(echo), e, 3000000));
    PathSelector::MemberStatus st[1];
    REQUIRE(s.status(st, 1) == 1);
    CHECK(st[0].path[1].rttUs == -1);
    const uint8_t data[4] = {1, 2, 3, 4};
    Endpoint stranger = Endpoint::make(10, 0, 0, 7, 1);
    CHECK_FALSE(s.onDatagram(data, sizeof(data), stranger, 3000000));
    CHECK(stranger == Endpoint::make(10, 0, 0, 7, 1));
    Endpoint viaOther = other;
    CHECK_FALSE(s.onDatagram(data, sizeof(data), viaOther, 3000000));
    CHECK(viaOther == peer);
}

TEST_CASE("setPaths keeps what it measured, ignores repeats and fills up") {
    sim::VirtualScheduler sched;
    sim::SimNetwork net(sched, 1);
    const Endpoint me = Endpoint::make(10, 0, 0, 1, 1);
    net.attach(me, [](const uint8_t*, uint32_t, const Endpoint&) {});
    PathSelector s(net.transport(me), 4);
    const Endpoint id = Endpoint::make(10, 0, 0, 2, 1);
    const Endpoint others[4] = {id, v6("2001:db8::2", 1), v6("2001:db8::2", 1), v6("2001:db8::3", 1)};
    REQUIRE(s.setPaths(id, others, 4));
    PathSelector::MemberStatus st[PathSelector::kMaxMembers];
    REQUIRE(s.status(st, PathSelector::kMaxMembers) == 1);
    CHECK(st[0].paths == 3);  // the identity, ::2 once, ::3
    CHECK(st[0].path[1].address == others[1]);
    CHECK(st[0].path[2].address == others[3]);
    REQUIRE(s.setPaths(id, others + 3, 1));
    REQUIRE(s.status(st, PathSelector::kMaxMembers) == 1);
    CHECK(st[0].paths == 2);
    CHECK(st[0].path[1].address == others[3]);

    for (uint8_t i = 0; i < PathSelector::kMaxMembers - 1; ++i) CHECK(s.setPaths(Endpoint::make(10, 1, 0, i, 1), nullptr, 0));
    CHECK_FALSE(s.setPaths(Endpoint::make(10, 2, 0, 0, 1), nullptr, 0));
    s.removeMember(id);
    CHECK(s.setPaths(Endpoint::make(10, 2, 0, 0, 1), nullptr, 0));
    CHECK(s.activePath(id) == id);  // not a member: as it is
}
