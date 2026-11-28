#include <doctest.h>

#include <cstring>

#include "jamzero/network/lan_discovery.hpp"

using namespace jamzero::network;

TEST_CASE("Announces round-trip and malformed ones are rejected") {
    uint8_t buf[kLanAnnounceMaxBytes];
    const size_t n = encodeLanAnnounce({0xA1B2C3D4u, "jam-room_2"}, buf, sizeof(buf));
    REQUIRE(n == 11 + 10);
    CHECK(isLanAnnounce(buf, static_cast<uint32_t>(n)));
    LanAnnounce a;
    REQUIRE(decodeLanAnnounce(buf, static_cast<uint32_t>(n), a));
    CHECK(a.instance == 0xA1B2C3D4u);
    CHECK(a.room == "jam-room_2");

    CHECK(encodeLanAnnounce({1, ""}, buf, sizeof(buf)) == 0);
    CHECK(encodeLanAnnounce({1, "Bad Room"}, buf, sizeof(buf)) == 0);
    CHECK(encodeLanAnnounce({1, std::string(33, 'a')}, buf, sizeof(buf)) == 0);
    CHECK(encodeLanAnnounce({1, "room"}, buf, 10) == 0);

    uint8_t bad[kLanAnnounceMaxBytes];
    const size_t m = encodeLanAnnounce({7, "room"}, bad, sizeof(bad));
    CHECK_FALSE(decodeLanAnnounce(bad, static_cast<uint32_t>(m - 1), a));  // truncated
    bad[5] = 2;                                                           // unknown version
    CHECK_FALSE(decodeLanAnnounce(bad, static_cast<uint32_t>(m), a));
    bad[5] = kLanAnnounceVersion;
    bad[11] = 'R';  // upper case is not a room id
    CHECK_FALSE(decodeLanAnnounce(bad, static_cast<uint32_t>(m), a));
    bad[11] = 'r';
    bad[10] = 40;  // length beyond the datagram
    CHECK_FALSE(decodeLanAnnounce(bad, static_cast<uint32_t>(m), a));

    const uint8_t aoo[] = {'/', 'a', 'o', 'o', '/'};
    CHECK_FALSE(isLanAnnounce(aoo, sizeof(aoo)));
    CHECK_FALSE(isLanAnnounce(buf, 4));
}

TEST_CASE("Discovery fills slots with members of its room and releases silent ones") {
    LanDiscovery d(100, "lan", 2, 1000, 3000);
    const Endpoint b = Endpoint::make(169, 254, 1, 2, 9000), c = Endpoint::make(169, 254, 7, 9, 9000), e = Endpoint::make(169, 254, 3, 3, 9000);
    LanDiscovery::Event ev;

    uint8_t buf[kLanAnnounceMaxBytes];
    CHECK(d.announceDue(0, buf, sizeof(buf)) > 0);
    CHECK(d.announceDue(500, buf, sizeof(buf)) == 0);
    CHECK(d.announceDue(1000, buf, sizeof(buf)) > 0);

    CHECK_FALSE(d.onAnnounce({100, "lan"}, b, 0, ev));    // our own echo
    CHECK_FALSE(d.onAnnounce({200, "other"}, b, 0, ev));  // another room
    CHECK(d.announcesIgnored() == 2);

    REQUIRE(d.onAnnounce({200, "lan"}, b, 0, ev));
    CHECK(ev.kind == LanDiscovery::Event::Kind::Joined);
    CHECK(ev.slot == 0);
    CHECK(ev.peer == b);
    CHECK_FALSE(d.onAnnounce({200, "lan"}, b, 900, ev));  // already a member
    REQUIRE(d.onAnnounce({300, "lan"}, c, 1000, ev));
    CHECK(ev.slot == 1);
    CHECK_FALSE(d.onAnnounce({400, "lan"}, e, 1000, ev));  // no free slot
    CHECK(d.members() == 2);

    // A new address for the same instance moves its slot
    REQUIRE(d.onAnnounce({200, "lan"}, e, 2000, ev));
    CHECK(ev.kind == LanDiscovery::Event::Kind::Moved);
    CHECK(ev.previous == b);
    CHECK(ev.peer == e);

    // 300 was last heard at 1000: gone after 4000, its slot is free again
    CHECK_FALSE(d.expire(4000, ev));
    REQUIRE(d.expire(4001, ev));
    CHECK(ev.kind == LanDiscovery::Event::Kind::Left);
    CHECK(ev.slot == 1);
    CHECK(ev.peer == c);
    CHECK_FALSE(d.expire(4001, ev));
    CHECK(d.members() == 1);
    REQUIRE(d.onAnnounce({400, "lan"}, e, 4100, ev));
    CHECK(ev.slot == 1);
}
