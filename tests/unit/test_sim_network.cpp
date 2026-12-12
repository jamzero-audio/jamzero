#include <doctest.h>

#include <vector>

#include "jamzero/sim/sim_network.hpp"
#include "jamzero/sim/virtual_scheduler.hpp"

using namespace jamzero::sim;
using jamzero::network::Endpoint;

namespace {

struct Arrival {
    uint64_t timeNs;
    uint8_t tag;
};

struct Fixture {
    VirtualScheduler sched;
    SimNetwork net;
    Endpoint a = Endpoint::make(10, 0, 0, 1, 1000);
    Endpoint b = Endpoint::make(10, 0, 0, 2, 1000);
    std::vector<Arrival> arrivals;

    explicit Fixture(uint64_t seed = 1) : net(sched, seed) {
        net.attach(a, [](const uint8_t*, uint32_t, const Endpoint&) {});
        net.attach(b, [this](const uint8_t* d, uint32_t, const Endpoint&) { arrivals.push_back({sched.nowNs(), d[0]}); });
    }

    // Sends `count` packets spaced by 1 ms from a to b, each carrying its low byte as tag
    void sendStream(int count, uint32_t size = 100) {
        const uint64_t start = sched.nowNs();
        for (int i = 0; i < count; ++i) {
            sched.schedule(start + static_cast<uint64_t>(i) * 1000000ull, [this, i, size] {
                std::vector<uint8_t> p(size, static_cast<uint8_t>(i));
                net.transport(a).sendPacket(p.data(), size, b);
            });
        }
        sched.runUntil(start + static_cast<uint64_t>(count) * 1000000ull + 1000000000ull);
    }
};

}  // namespace

TEST_CASE("scheduler runs tasks in time order with FIFO ties") {
    VirtualScheduler s;
    std::vector<int> order;
    s.schedule(300, [&] { order.push_back(3); });
    s.schedule(100, [&] { order.push_back(1); });
    s.schedule(100, [&] { order.push_back(2); });
    s.schedule(100, [&] { s.schedule(100, [&] { order.push_back(4); }); });
    s.runUntil(200);
    CHECK(order == std::vector<int>{1, 2, 4});
    CHECK(s.nowNs() == 200);
    s.runUntil(1000);
    CHECK(order == std::vector<int>{1, 2, 4, 3});
}

TEST_CASE("an ideal link delivers everything after the base delay") {
    Fixture f;
    LinkConfig cfg;
    cfg.baseDelayMs = 2.5;
    f.net.setDefaultLink(cfg);
    f.sendStream(20);
    REQUIRE(f.arrivals.size() == 20);
    for (size_t i = 0; i < f.arrivals.size(); ++i) {
        CHECK(f.arrivals[i].tag == i);
        CHECK(f.arrivals[i].timeNs == i * 1000000ull + 2500000ull);
    }
    CHECK(f.net.stats(f.a, f.b).delivered == 20);
    CHECK(f.net.totals().lostTotal() == 0);
}

TEST_CASE("random loss follows the configured rate and is reproducible") {
    LinkConfig cfg;
    cfg.lossRate = 0.1;

    Fixture f1(42), f2(42), f3(43);
    for (Fixture* f : {&f1, &f2, &f3}) {
        f->net.setDefaultLink(cfg);
        f->sendStream(5000);
    }
    const auto lost = f1.net.stats(f1.a, f1.b).lostRandom;
    CHECK(lost > 400);
    CHECK(lost < 600);
    CHECK(f1.arrivals.size() == f2.arrivals.size());
    CHECK(f1.net.stats(f1.a, f1.b).lostRandom == f2.net.stats(f2.a, f2.b).lostRandom);
    CHECK(f1.net.stats(f1.a, f1.b).lostRandom != f3.net.stats(f3.a, f3.b).lostRandom);
}

TEST_CASE("burst loss produces consecutive drops") {
    LinkConfig cfg;
    cfg.burstStartProbability = 0.02;
    cfg.burstMeanLength = 6.0;
    Fixture f;
    f.net.setDefaultLink(cfg);
    f.sendStream(5000);
    const LinkStats& s = f.net.stats(f.a, f.b);
    CHECK(s.lostBurst > 0);
    CHECK(s.lostBurst > s.sent / 50);  // bursts lose more than independent starts would
}

TEST_CASE("duplication and reordering are visible to the receiver") {
    LinkConfig cfg;
    cfg.duplicateRate = 0.1;
    cfg.reorderRate = 0.1;
    cfg.reorderExtraDelayMs = 5.0;
    Fixture f;
    f.net.setDefaultLink(cfg);
    f.sendStream(2000);
    const LinkStats& s = f.net.stats(f.a, f.b);
    CHECK(s.duplicated > 0);
    CHECK(s.reordered > 0);
    CHECK(f.arrivals.size() == 2000 + s.duplicated);

    int inversions = 0;
    for (size_t i = 1; i < f.arrivals.size(); ++i) {
        if (f.arrivals[i].tag < f.arrivals[i - 1].tag && f.arrivals[i - 1].tag - f.arrivals[i].tag < 128) ++inversions;
    }
    CHECK(inversions > 0);
}

TEST_CASE("limited bandwidth delays packets and drops on queue overflow") {
    LinkConfig cfg;
    cfg.baseDelayMs = 0.0;
    cfg.bandwidthKbps = 800.0;  // 100 kB/s: a 1000-byte packet takes 10 ms
    cfg.queueLimitBytes = 3000;
    Fixture f;
    f.net.setDefaultLink(cfg);
    f.sendStream(100, 1000);  // offered load is 1 MB/s, 10x the link rate
    const LinkStats& s = f.net.stats(f.a, f.b);
    CHECK(s.lostQueue > 50);
    CHECK(s.delivered < 40);
    CHECK(f.arrivals.size() == s.delivered);
}

TEST_CASE("a downed link drops traffic and recovers") {
    Fixture f;
    f.net.setLinkUp(f.a, f.b, false);
    f.sendStream(10);
    CHECK(f.arrivals.empty());
    CHECK(f.net.stats(f.a, f.b).lostLinkDown == 10);
    f.net.setLinkUp(f.a, f.b, true);
    f.sendStream(10);
    CHECK(f.arrivals.size() == 10);
}

TEST_CASE("packets to an unattached endpoint are counted as lost") {
    Fixture f;
    const Endpoint nobody = Endpoint::make(10, 0, 0, 99, 1);
    f.sched.schedule(0, [&] {
        const uint8_t byte = 1;
        f.net.transport(f.a).sendPacket(&byte, 1, nobody);
    });
    f.sched.runUntil(100000000);
    CHECK(f.net.stats(f.a, nobody).lostNoReceiver == 1);
}

TEST_CASE("a node's IPv6 address has links of its own and never gets the IPv4 broadcast") {
    Fixture f;
    Endpoint a6, b6;
    REQUIRE(Endpoint::parse("2001:db8::1", 1000, a6));
    REQUIRE(Endpoint::parse("2001:db8::2", 1000, b6));
    std::vector<Endpoint> froms;
    f.net.attach(f.b, [&](const uint8_t*, uint32_t, const Endpoint& from) { froms.push_back(from); });
    f.net.addIpv6(f.a, a6);
    f.net.addIpv6(f.b, b6);
    LinkConfig slow;
    slow.baseDelayMs = 6.0;
    LinkConfig fast;
    fast.baseDelayMs = 4.0;
    f.net.setLink(f.a, f.b, slow);
    f.net.setLink(a6, b6, fast);

    const uint8_t p = 1;
    f.net.transport(f.a).sendPacket(&p, 1, b6);
    f.sched.runUntil(4500000);
    REQUIRE(froms.size() == 1);
    CHECK(froms[0] == a6);  // sent from the node's IPv6 address, received by b's receiver
    f.net.transport(f.a).sendPacket(&p, 1, f.b);
    f.sched.runUntil(4500000 + 5500000);
    CHECK(froms.size() == 1);  // the IPv4 link is slower
    f.sched.runUntil(4500000 + 6500000);
    REQUIRE(froms.size() == 2);
    CHECK(froms[1] == f.a);

    // The broadcast reaches b once (its IPv4 endpoint), not its IPv6 one
    f.net.transport(f.a).sendPacket(&p, 1, Endpoint{0xFFFFFFFFu, 1000});
    f.sched.runUntil(30000000);
    CHECK(froms.size() == 3);
    CHECK(f.net.stats(a6, b6).sent == 1);

    // A node without an IPv6 address sends nothing to an IPv6 destination
    Endpoint c = Endpoint::make(10, 0, 0, 3, 1000);
    f.net.attach(c, [](const uint8_t*, uint32_t, const Endpoint&) {});
    f.net.transport(c).sendPacket(&p, 1, b6);
    f.sched.runUntil(60000000);
    CHECK(froms.size() == 3);
}
