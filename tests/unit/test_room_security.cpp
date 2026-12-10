#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <thread>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "jamzero/network/room_security.hpp"
#include "jamzero/network/secure_room.hpp"
#include "jamzero/network/secure_envelope.hpp"

using namespace jamzero;
using namespace jamzero::network;

namespace {

constexpr uint16_t kPort = 9000;
const std::string kCode = "7E1F2A9C11B0";

RoomKey makeKey(uint32_t id, uint8_t fill) {
    RoomKey k;
    k.id = id;
    k.epoch = 1;
    k.secret.fill(fill);
    return k;
}

std::vector<uint8_t> payload(size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 7);
    return v;
}

// Members on one simulated network: datagrams to 255.255.255.255 reach every other member, the others the member at that
// address. Optional loss, and an eavesdropper that keeps a copy of everything.
struct Mesh {
    struct Member {
        std::unique_ptr<RoomSecurity> engine;
        Endpoint at;
        bool online = true;
    };
    std::vector<Member> members;
    std::mt19937 rng{7};
    double loss = 0.0;
    uint64_t now = 1000;
    uint64_t tickLag = 0;  // ticks see an older time than the datagrams (a caller that pumps less often than it receives)
    std::vector<std::vector<uint8_t>> captured;

    size_t add(uint64_t memberId, const std::string& code = kCode) {
        RoomSecurityConfig c;
        c.code = code;
        c.memberId = memberId;
        c.port = kPort;
        members.push_back({std::make_unique<RoomSecurity>(c), Endpoint::make(10, 0, 0, static_cast<uint8_t>(members.size() + 1), kPort), true});
        return members.size() - 1;
    }
    // A member that restarts: a new engine (no keys, no channels) with the same member id
    void restart(size_t i, uint64_t memberId) {
        RoomSecurityConfig c;
        c.code = kCode;
        c.memberId = memberId;
        c.port = kPort;
        members[i].engine = std::make_unique<RoomSecurity>(c);
    }
    void deliver(size_t from, const RoomSecurity::Outgoing& o) {
        captured.push_back(o.bytes);
        for (size_t j = 0; j < members.size(); ++j) {
            if (j == from || !members[j].online) continue;
            const bool to = o.to.ipv4 == 0xFFFFFFFFu ? o.to.port == members[j].at.port : o.to == members[j].at;
            if (!to) continue;
            if (loss > 0.0 && std::uniform_real_distribution<double>(0.0, 1.0)(rng) < loss) continue;
            members[j].engine->onDatagram(o.bytes.data(), o.bytes.size(), members[from].at, now);
        }
    }
    void step(uint64_t ms = 10) {
        now += ms;
        for (size_t i = 0; i < members.size(); ++i) {
            if (!members[i].online) continue;
            members[i].engine->tick(now - tickLag);
            RoomSecurity::Outgoing o;
            while (members[i].engine->popOutgoing(o)) deliver(i, o);
        }
    }
    void run(uint64_t ms) {
        for (uint64_t t = 0; t < ms; t += 10) step();
    }
    const RoomKeys& keys(size_t i) const { return members[i].engine->keys(); }
    RoomSecurityStatus status(size_t i) const { return members[i].engine->status(); }
};

// Whether an envelope sealed by `from` (with its current send key) opens at `to` (with the keys `to` holds)
bool hears(const Mesh& mesh, size_t from, size_t to) {
    const RoomKeys& kf = mesh.keys(from);
    if (kf.send.id == 0) return false;
    EnvelopeSealer sealer;
    REQUIRE(sealer.setKey(kf.send));
    const auto plain = payload(100, 3);
    uint8_t sealed[kEnvelopeMaxBytes], opened[kEnvelopeMaxBytes];
    const size_t n = sealer.seal(plain.data(), plain.size(), sealed, sizeof(sealed));
    REQUIRE(n == plain.size() + kEnvelopeOverhead);
    EnvelopeOpener opener;
    const RoomKeys& kt = mesh.keys(to);
    opener.setKeys(kt.open.data(), kt.openCount);
    size_t outSize = 0;
    return opener.open(sealed, n, opened, sizeof(opened), outSize, 0) == EnvelopeOpener::Result::Ok && outSize == plain.size() &&
           std::memcmp(opened, plain.data(), outSize) == 0;
}

bool allHearEachOther(const Mesh& mesh, const std::vector<size_t>& who) {
    for (size_t a : who) {
        for (size_t b : who) {
            if (a != b && !hears(mesh, a, b)) return false;
        }
    }
    return true;
}

}  // namespace

TEST_CASE("envelope: seal, open, tamper, replay, reorder") {
    const RoomKey key = makeKey(42, 0xA5);
    EnvelopeSealer sealer;
    REQUIRE(sealer.setKey(key));
    EnvelopeOpener opener;
    opener.setKeys(&key, 1);

    std::vector<std::vector<uint8_t>> sealed;
    for (int i = 0; i < 40; ++i) {
        const auto p = payload(200 + i, static_cast<uint8_t>(i));
        std::vector<uint8_t> s(kEnvelopeMaxBytes);
        const size_t n = sealer.seal(p.data(), p.size(), s.data(), s.size());
        REQUIRE(n == p.size() + kEnvelopeOverhead);
        s.resize(n);
        CHECK(isEnvelope(s.data(), s.size()));
        sealed.push_back(s);
    }
    uint8_t out[kEnvelopeMaxBytes];
    size_t outSize = 0;
    // Reordered: the second half first, then the first half
    for (int i = 20; i < 40; ++i) REQUIRE(opener.open(sealed[i].data(), sealed[i].size(), out, sizeof(out), outSize, 0) == EnvelopeOpener::Result::Ok);
    for (int i = 0; i < 20; ++i) {
        REQUIRE(opener.open(sealed[i].data(), sealed[i].size(), out, sizeof(out), outSize, 0) == EnvelopeOpener::Result::Ok);
        CHECK(outSize == 200u + i);
        CHECK(std::memcmp(out, payload(200 + i, static_cast<uint8_t>(i)).data(), outSize) == 0);
    }
    // Every copy again is a replay (a redundant copy over another path is dropped the same way)
    for (const auto& s : sealed) CHECK(opener.open(s.data(), s.size(), out, sizeof(out), outSize, 0) == EnvelopeOpener::Result::Replayed);

    // A flipped bit anywhere (header included: it is authenticated) is refused, and does not burn the sequence number
    const auto p = payload(64, 9);
    std::vector<uint8_t> s(kEnvelopeMaxBytes);
    s.resize(sealer.seal(p.data(), p.size(), s.data(), s.size()));
    for (size_t byte : {size_t(9), size_t(20), size_t(30), s.size() - 1}) {
        auto bad = s;
        bad[byte] ^= 0x10;
        const auto r = opener.open(bad.data(), bad.size(), out, sizeof(out), outSize, 0);
        CHECK((r == EnvelopeOpener::Result::Forged || r == EnvelopeOpener::Result::Throttled || r == EnvelopeOpener::Result::Replayed));
    }
    auto badKeyId = s;
    badKeyId[7] ^= 1;
    CHECK(opener.open(badKeyId.data(), badKeyId.size(), out, sizeof(out), outSize, 0) == EnvelopeOpener::Result::UnknownKey);
    CHECK(opener.open(s.data(), s.size(), out, sizeof(out), outSize, 0) == EnvelopeOpener::Result::Ok);
    CHECK(opener.open(s.data(), 10, out, sizeof(out), outSize, 0) == EnvelopeOpener::Result::Malformed);

    // The plaintext does not appear in the envelope
    const std::string secret = "a guitar riff nobody else may hear";
    s.assign(kEnvelopeMaxBytes, 0);
    s.resize(sealer.seal(reinterpret_cast<const uint8_t*>(secret.data()), secret.size(), s.data(), s.size()));
    CHECK(std::search(s.begin(), s.end(), secret.begin(), secret.end()) == s.end());
}

TEST_CASE("envelope: replay window edges") {
    ReplayWindow w;
    CHECK(w.fresh(0));
    w.mark(0);
    CHECK_FALSE(w.fresh(0));
    w.mark(5000);
    CHECK_FALSE(w.fresh(5000 - ReplayWindow::kSize));  // too old
    CHECK(w.fresh(5000 - ReplayWindow::kSize + 1));
    w.mark(4999);
    CHECK_FALSE(w.fresh(4999));
    w.mark(5070);  // a shift that crosses a word boundary keeps what was marked
    CHECK_FALSE(w.fresh(4999));
    CHECK_FALSE(w.fresh(5000));
    CHECK(w.fresh(5001));
    w.mark(5000 + 3 * ReplayWindow::kSize);
    CHECK_FALSE(w.fresh(5070));
}

TEST_CASE("envelope: a sender that takes a key again is a new sender (no nonce reuse after a reboot)") {
    const RoomKey key = makeKey(7, 0x11);
    EnvelopeSealer a, b;
    REQUIRE(a.setKey(key));
    REQUIRE(b.setKey(key));  // the same node after a reboot, or another member: same room key
    CHECK(a.sender() != b.sender());
    const auto p = payload(32, 1);
    uint8_t sa[256], sb[256];
    const size_t na = a.seal(p.data(), p.size(), sa, sizeof(sa));
    const size_t nb = b.seal(p.data(), p.size(), sb, sizeof(sb));
    REQUIRE(na == nb);
    // Same sequence (0), same plaintext, same room key: different keys, so different ciphertexts
    CHECK(std::memcmp(sa + kEnvelopeHeaderBytes, sb + kEnvelopeHeaderBytes, na - kEnvelopeHeaderBytes) != 0);
    EnvelopeOpener opener;
    opener.setKeys(&key, 1);
    uint8_t out[256];
    size_t outSize = 0;
    CHECK(opener.open(sa, na, out, sizeof(out), outSize, 0) == EnvelopeOpener::Result::Ok);
    CHECK(opener.open(sb, nb, out, sizeof(out), outSize, 0) == EnvelopeOpener::Result::Ok);
}

TEST_CASE("envelope: forged senders are throttled, known senders are not") {
    const RoomKey key = makeKey(9, 0x22);
    EnvelopeSealer good;
    REQUIRE(good.setKey(key));
    EnvelopeOpener opener;
    opener.setKeys(&key, 1);
    const auto p = payload(50, 2);
    uint8_t s[256], out[256];
    size_t outSize = 0;
    size_t n = good.seal(p.data(), p.size(), s, sizeof(s));
    REQUIRE(opener.open(s, n, out, sizeof(out), outSize, 0) == EnvelopeOpener::Result::Ok);
    // 100 forged envelopes, each from a new sender: at most kDerivationsPerSecond cost a derivation
    uint8_t forged[256];
    std::memcpy(forged, s, n);
    for (int i = 0; i < 100; ++i) {
        forged[8] = static_cast<uint8_t>(i);
        forged[15] = static_cast<uint8_t>(i * 3 + 1);
        opener.open(forged, n, out, sizeof(out), outSize, 500);
    }
    CHECK(opener.stats().derivations <= 1 + EnvelopeOpener::kDerivationsPerSecond);
    CHECK(opener.stats().throttled >= 100 - EnvelopeOpener::kDerivationsPerSecond);
    // The genuine sender still gets through at once
    n = good.seal(p.data(), p.size(), s, sizeof(s));
    CHECK(opener.open(s, n, out, sizeof(out), outSize, 600) == EnvelopeOpener::Result::Ok);
    // Keys withdrawn: nothing opens any more
    opener.setKeys(nullptr, 0);
    n = good.seal(p.data(), p.size(), s, sizeof(s));
    CHECK(opener.open(s, n, out, sizeof(out), outSize, 700) == EnvelopeOpener::Result::UnknownKey);
}

TEST_CASE("room security: code, tag and member id") {
    uint16_t tag = 0;
    CHECK(roomTagForCode("7E1F2A9C11B0", tag));
    CHECK(tag == 0x7E1F);
    CHECK_FALSE(roomTagForCode("7E1F2A9C", tag));      // the 8-digit codes of before
    CHECK_FALSE(roomTagForCode("7e1f2a9c11b0", tag));  // stored in upper case
    CHECK_FALSE(roomTagForCode("7E1F2A9C11BG", tag));
    uint8_t secret[32] = {1, 2, 3};
    const uint64_t a = memberIdFor(secret, "7E1F2A9C11B0");
    CHECK(a == memberIdFor(secret, "7E1F2A9C11B0"));
    CHECK(a != memberIdFor(secret, "7E1F2A9C11B1"));  // not linkable across rooms
    secret[0] = 9;
    CHECK(a != memberIdFor(secret, "7E1F2A9C11B0"));
}

TEST_CASE("room security: two members with the code meet, share a key and hear each other") {
    Mesh mesh;
    const size_t a = mesh.add(100), b = mesh.add(200);
    CHECK(mesh.keys(a).send.id == 0);  // alone: nothing to send with
    mesh.run(1500);
    CHECK(mesh.status(a).handshakesOk == 1);
    CHECK(mesh.status(b).handshakesOk == 1);
    CHECK(mesh.status(a).isCoordinator);
    CHECK_FALSE(mesh.status(b).isCoordinator);
    REQUIRE(mesh.keys(a).send.id != 0);
    CHECK(mesh.keys(a).send.id == mesh.keys(b).send.id);
    CHECK(allHearEachOther(mesh, {a, b}));
    CHECK(mesh.status(a).rotations == 1);

    // What went over the network never holds the code, nor its secret part, nor the room key
    const std::string tail = kCode.substr(4);
    const auto& secret = mesh.keys(a).send.secret;
    for (const auto& d : mesh.captured) {
        CHECK(std::search(d.begin(), d.end(), kCode.begin(), kCode.end()) == d.end());
        CHECK(std::search(d.begin(), d.end(), tail.begin(), tail.end()) == d.end());
        CHECK(std::search(d.begin(), d.end(), secret.begin(), secret.end()) == d.end());
    }
}

TEST_CASE("room security: ticks older than the last datagram do not time a handshake out") {
    // The threaded wrapper stamps each datagram when it arrives and ticks with the time of the network thread's last pump:
    // the handshake started at a datagram's time used to time out at once on an older tick (an unsigned difference)
    Mesh mesh;
    mesh.tickLag = 5;
    const size_t a = mesh.add(100), b = mesh.add(200);
    mesh.run(1500);
    CHECK(mesh.status(a).handshakesOk == 1);
    CHECK(mesh.status(b).handshakesOk == 1);
    CHECK(mesh.status(a).handshakesTimedOut == 0);
    CHECK(mesh.status(b).handshakesTimedOut == 0);
    CHECK(allHearEachOther(mesh, {a, b}));
}

TEST_CASE("room security: a wrong code (same tag) is refused on both sides; another tag is ignored") {
    Mesh mesh;
    const size_t a = mesh.add(100);
    const size_t wrong = mesh.add(50, "7E1F00000000");  // a guess with the right tag: it starts the handshakes (smaller id)
    const size_t other = mesh.add(300, "AAAA2A9C11B0");
    mesh.run(3000);
    CHECK(mesh.status(a).handshakesOk == 0);
    CHECK(mesh.status(wrong).handshakesFailed >= 1);  // the guesser learns it was wrong, nothing else
    CHECK(mesh.status(a).members == 0);
    CHECK(mesh.keys(a).send.id == 0);
    CHECK(mesh.keys(wrong).send.id == 0);
    CHECK(mesh.status(other).handshakesOk + mesh.status(other).handshakesFailed == 0);
    // The eavesdropper got all the handshakes and no key: it cannot open what members send once a third member joins
    const size_t c = mesh.add(150);
    mesh.run(2000);
    CHECK(allHearEachOther(mesh, {a, c}));
    CHECK_FALSE(hears(mesh, a, wrong));
}

TEST_CASE("room security: admission is rate limited against online guessing") {
    // An attacker with the right tag who answers every handshake with a new guess: each costs one admission
    Mesh mesh;
    const size_t victim = mesh.add(100);
    std::vector<size_t> guessers;
    for (int i = 0; i < 12; ++i) {
        char code[13];
        std::snprintf(code, sizeof(code), "7E1F%08X", 0x10000000u + i);
        guessers.push_back(mesh.add(1000 + static_cast<uint64_t>(i), code));  // larger ids: the victim starts, and pays
    }
    mesh.run(60000);
    const RoomSecurityStatus s = mesh.status(victim);
    const uint64_t attempts = s.handshakesFailed + s.handshakesTimedOut;
    // At most the burst plus one per refill period (8 + 60 s / 6 s), however many guessers there are
    CHECK(attempts <= 8 + 10 + 1);
    CHECK(s.admissionRefused > 0);
    CHECK(s.handshakesOk == 0);
}

TEST_CASE("room security: a member who leaves cannot open what is said after the rotation") {
    Mesh mesh;
    const size_t a = mesh.add(100), b = mesh.add(200), c = mesh.add(300);
    mesh.run(2000);
    REQUIRE(allHearEachOther(mesh, {a, b, c}));
    const RoomKeys leaverKeys = mesh.keys(c);
    mesh.members[c].online = false;
    mesh.run(5000);
    CHECK(allHearEachOther(mesh, {a, b}));
    CHECK(mesh.keys(a).send.id != leaverKeys.send.id);
    // The leaver's keys no longer open what a and b send
    EnvelopeSealer sealer;
    REQUIRE(sealer.setKey(mesh.keys(a).send));
    const auto p = payload(80, 4);
    uint8_t s[256], out[256];
    size_t outSize = 0;
    const size_t n = sealer.seal(p.data(), p.size(), s, sizeof(s));
    EnvelopeOpener leaver;
    leaver.setKeys(leaverKeys.open.data(), leaverKeys.openCount);
    CHECK(leaver.open(s, n, out, sizeof(out), outSize, 0) == EnvelopeOpener::Result::UnknownKey);
}

TEST_CASE("room security: a newcomer cannot open what was said before it joined") {
    Mesh mesh;
    const size_t a = mesh.add(100), b = mesh.add(200);
    mesh.run(2000);
    const RoomKey before = mesh.keys(a).send;
    REQUIRE(before.id != 0);
    const size_t c = mesh.add(300);
    mesh.run(3000);
    CHECK(allHearEachOther(mesh, {a, b, c}));
    const RoomKeys& kc = mesh.keys(c);
    for (size_t i = 0; i < kc.openCount; ++i) CHECK(kc.open[i].id != before.id);
}

TEST_CASE("room security: the coordinator leaving is no problem: the next one takes over") {
    Mesh mesh;
    const size_t a = mesh.add(100), b = mesh.add(200), c = mesh.add(300);
    mesh.run(2000);
    REQUIRE(mesh.status(a).isCoordinator);
    const uint32_t old = mesh.keys(b).send.id;
    mesh.members[a].online = false;
    // While the others have not noticed yet, they keep hearing each other on the old key (no gap)
    mesh.run(1000);
    CHECK(allHearEachOther(mesh, {b, c}));
    mesh.run(4000);
    CHECK(mesh.status(b).isCoordinator);
    CHECK(mesh.keys(b).send.id != old);
    CHECK(allHearEachOther(mesh, {b, c}));
    // The old coordinator comes back: it is coordinator again (smallest id) and everyone ends on its new key
    mesh.members[a].online = true;
    mesh.run(5000);
    CHECK(mesh.status(a).isCoordinator);
    CHECK(mesh.status(c).coordinator == 100);
    CHECK(allHearEachOther(mesh, {a, b, c}));
}

TEST_CASE("room security: four members starting together converge on one key; with 20% loss too") {
    for (double loss : {0.0, 0.2}) {
        CAPTURE(loss);
        Mesh mesh;
        mesh.loss = loss;
        std::vector<size_t> all;
        for (uint64_t id : {400u, 100u, 300u, 200u}) all.push_back(mesh.add(id));
        mesh.run(loss > 0 ? 15000 : 3000);
        CHECK(allHearEachOther(mesh, all));
        const uint32_t key = mesh.keys(all[0]).send.id;
        for (size_t i : all) {
            CHECK(mesh.keys(i).send.id == key);
            CHECK(mesh.status(i).coordinator == 100);
        }
    }
}

TEST_CASE("room security: a member that reboots is admitted again and sends as a new sender") {
    Mesh mesh;
    const size_t a = mesh.add(100), b = mesh.add(200);
    mesh.run(2000);
    REQUIRE(allHearEachOther(mesh, {a, b}));
    mesh.restart(b, 200);  // RAM lost: no channel, no key
    CHECK(mesh.keys(b).send.id == 0);
    mesh.run(6000);
    CHECK(allHearEachOther(mesh, {a, b}));
    CHECK(mesh.status(b).handshakesOk == 1);
}

TEST_CASE("room security: the coordinator reboots, its first key is taken again (its epochs start over)") {
    // Seen between a board and a desktop node: the coordinator came back with the same member id (from its saved device secret)
    // and keys numbered from epoch 1 again, which the other member refused for good (it already sent with an epoch 1 of that
    // coordinator), so it went on sealing with a key nobody held any more and no audio passed either way
    Mesh mesh;
    const size_t a = mesh.add(100), b = mesh.add(200);
    mesh.run(2000);
    REQUIRE(allHearEachOther(mesh, {a, b}));
    REQUIRE(mesh.status(b).coordinator == 100);
    const uint32_t before = mesh.keys(b).send.id;
    mesh.restart(a, 100);
    mesh.run(6000);
    CHECK(mesh.keys(b).send.id != before);
    CHECK(mesh.keys(b).send.id == mesh.keys(a).send.id);
    CHECK(allHearEachOther(mesh, {a, b}));
}

TEST_CASE("room security: replayed handshake messages admit nobody") {
    Mesh mesh;
    const size_t a = mesh.add(100), b = mesh.add(200);
    mesh.run(2000);
    REQUIRE(allHearEachOther(mesh, {a, b}));
    // An attacker replays every recorded datagram to b, from its own address
    const size_t attacker = mesh.add(150, "7E1F99999999");
    mesh.members[attacker].online = false;  // it only replays
    const auto recorded = mesh.captured;
    for (const auto& d : recorded) mesh.members[b].engine->onDatagram(d.data(), d.size(), Endpoint::make(10, 9, 9, 9, kPort), mesh.now);
    mesh.run(3000);
    CHECK(mesh.status(b).members == 1);  // still only a
    CHECK(allHearEachOther(mesh, {a, b}));
    // Malformed and truncated datagrams are counted, never crash
    for (const auto& d : recorded) {
        for (size_t cut : {size_t(3), size_t(5), d.size() / 2}) mesh.members[b].engine->onDatagram(d.data(), std::min(cut, d.size()), Endpoint::make(10, 9, 9, 9, kPort), mesh.now);
    }
    CHECK(mesh.status(b).malformed > 0);
}

TEST_CASE("room security: periodic rotation") {
    Mesh mesh;
    RoomSecurityConfig c;
    const size_t a = mesh.add(100), b = mesh.add(200);
    mesh.run(2000);
    const uint32_t first = mesh.keys(a).send.id;
    // rotationMs is 10 minutes: run a bit more than that
    for (int i = 0; i < 61; ++i) mesh.run(10000);
    CHECK(mesh.keys(a).send.id != first);
    CHECK(mesh.status(a).rotations >= 2);
    CHECK(allHearEachOther(mesh, {a, b}));
}

TEST_CASE("secure room, threaded: two nodes admit each other on their security threads, then exchange sealed datagrams") {
    // Two nodes linked by in-memory queues; the network threads are this test's loop
    struct Wire final : IPacketTransport {
        std::vector<std::pair<Endpoint, std::vector<uint8_t>>> sent;
        void sendPacket(const uint8_t* data, uint32_t size, const Endpoint& to) noexcept override {
            sent.emplace_back(to, std::vector<uint8_t>(data, data + size));
        }
    };
    Wire wa, wb;
    RoomSecurityConfig ca, cb;
    ca.code = cb.code = kCode;
    ca.port = cb.port = kPort;
    ca.memberId = 11;
    cb.memberId = 22;
    SecureRoom a(ca, wa, true), b(cb, wb, true);
    REQUIRE(a.valid());
    REQUIRE(b.valid());
    const Endpoint ea = Endpoint::make(10, 0, 0, 1, kPort), eb = Endpoint::make(10, 0, 0, 2, kPort);
    std::vector<std::vector<uint8_t>> heardByB;
    uint8_t out[kEnvelopeMaxBytes];
    auto exchange = [&](uint64_t nowMs) {
        a.pump(nowMs, nullptr, 0);
        b.pump(nowMs, nullptr, 0);
        for (auto& [to, d] : wa.sent) {
            size_t n = 0;
            if (b.receive(d.data(), static_cast<uint32_t>(d.size()), ea, nowMs, out, sizeof(out), n) == SecureRoom::Inbound::Opened) {
                heardByB.emplace_back(out, out + n);
            }
        }
        for (auto& [to, d] : wb.sent) {
            size_t n = 0;
            a.receive(d.data(), static_cast<uint32_t>(d.size()), eb, nowMs, out, sizeof(out), n);
        }
        wa.sent.clear();
        wb.sent.clear();
    };
    const auto start = std::chrono::steady_clock::now();
    uint64_t nowMs = 1000;
    while (!(a.hasSendKey() && b.hasSendKey()) && std::chrono::steady_clock::now() - start < std::chrono::seconds(10)) {
        exchange(nowMs);
        nowMs += 5;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(a.hasSendKey());
    REQUIRE(b.hasSendKey());
    // A datagram for every member is sealed once and opens at the other node; a plain one is not taken
    const std::string message = "a block of audio";
    const Endpoint both[] = {eb, eb};
    a.sendToAll(reinterpret_cast<const uint8_t*>(message.data()), static_cast<uint32_t>(message.size()), both, 2);
    REQUIRE(wa.sent.size() == 2);
    CHECK(wa.sent[0].second == wa.sent[1].second);  // the same envelope to every recipient
    exchange(nowMs);
    REQUIRE(heardByB.size() == 1);  // the copy is a replay
    CHECK(std::string(heardByB[0].begin(), heardByB[0].end()) == message);
    size_t n = 0;
    CHECK(b.receive(reinterpret_cast<const uint8_t*>(message.data()), static_cast<uint32_t>(message.size()), ea, nowMs, out, sizeof(out), n) ==
          SecureRoom::Inbound::Dropped);
    b.pump(nowMs, nullptr, 0);  // the opener's counters are published at each pump
    const SecureRoomStatus s = b.status();
    CHECK(s.plaintextDropped == 1);
    CHECK(s.open.replayed >= 1);
    CHECK(s.security.handshakesOk == 1);
}

TEST_CASE("secure room: datagrams that differ in a few bytes leave as one envelope, each member gets its own") {
    struct Wire final : IPacketTransport {
        std::vector<std::pair<Endpoint, std::vector<uint8_t>>> sent;
        void sendPacket(const uint8_t* data, uint32_t size, const Endpoint& to) noexcept override {
            sent.emplace_back(to, std::vector<uint8_t>(data, data + size));
        }
    };
    constexpr size_t kNodes = 3;
    Wire wire[kNodes];
    std::vector<std::unique_ptr<SecureRoom>> room;
    Endpoint at[kNodes];
    for (size_t i = 0; i < kNodes; ++i) {
        RoomSecurityConfig c;
        c.code = kCode;
        c.port = kPort;
        c.memberId = 100 + i;
        at[i] = Endpoint::make(10, 0, 0, static_cast<uint8_t>(i + 1), kPort);
        room.push_back(std::make_unique<SecureRoom>(c, wire[i], false));
    }
    std::vector<std::vector<uint8_t>> heard[kNodes];
    uint8_t out[kEnvelopeMaxBytes];
    uint64_t nowMs = 1000;
    auto exchange = [&] {
        for (size_t i = 0; i < kNodes; ++i) room[i]->pump(nowMs, nullptr, 0);
        for (size_t i = 0; i < kNodes; ++i) {
            auto sent = std::move(wire[i].sent);
            wire[i].sent.clear();
            for (auto& [to, d] : sent) {
                for (size_t j = 0; j < kNodes; ++j) {
                    if (j == i || !(to == at[j] || (to.ipv4 == 0xFFFFFFFFu && to.port == kPort))) continue;
                    size_t n = 0;
                    if (room[j]->receive(d.data(), static_cast<uint32_t>(d.size()), at[i], nowMs, out, sizeof(out), n) ==
                        SecureRoom::Inbound::Opened) {
                        heard[j].emplace_back(out, out + n);
                    }
                }
            }
        }
        nowMs += 10;
    };
    for (int k = 0; k < 400; ++k) exchange();
    for (auto& r : room) REQUIRE(r->hasSendKey());
    for (auto& h : heard) h.clear();
    // AoO's block to two sinks: the same bytes but for the header; and a datagram to an address no member has
    std::vector<uint8_t> toB(300), toC;
    for (size_t i = 0; i < toB.size(); ++i) toB[i] = static_cast<uint8_t>(i * 7);
    toC = toB;
    toC[2] = 9;
    toC[4] ^= 0x55;
    toC[12] = 1;
    const std::vector<uint8_t> other = {1, 2, 3};
    const Endpoint stranger = Endpoint::make(10, 0, 0, 99, kPort);
    room[0]->beginBatch();
    room[0]->sendPacket(toB.data(), static_cast<uint32_t>(toB.size()), at[1]);
    room[0]->sendPacket(other.data(), static_cast<uint32_t>(other.size()), stranger);
    room[0]->sendPacket(toC.data(), static_cast<uint32_t>(toC.size()), at[2]);
    CHECK(wire[0].sent.empty());  // held until the batch ends
    room[0]->endBatch();
    REQUIRE(wire[0].sent.size() == 3);
    CHECK(wire[0].sent[0].second == wire[0].sent[1].second);  // one envelope for both members
    CHECK(wire[0].sent[0].first == at[1]);
    CHECK(wire[0].sent[1].first == at[2]);
    CHECK(wire[0].sent[2].first == stranger);
    exchange();
    REQUIRE(heard[1].size() == 1);
    REQUIRE(heard[2].size() == 1);
    CHECK(heard[1][0] == toB);
    CHECK(heard[2][0] == toC);
    const SecureRoomStatus s = room[0]->status();
    CHECK(s.shared == 1);
    CHECK(s.sharedSends == 2);
    // Datagrams that differ too much leave apart
    std::vector<uint8_t> far = toB;
    for (size_t i = 0; i < 40; ++i) far[100 + i] ^= 0xFF;
    room[0]->beginBatch();
    room[0]->sendPacket(toB.data(), static_cast<uint32_t>(toB.size()), at[1]);
    room[0]->sendPacket(far.data(), static_cast<uint32_t>(far.size()), at[2]);
    room[0]->endBatch();
    REQUIRE(wire[0].sent.size() == 2);
    CHECK(wire[0].sent[0].second != wire[0].sent[1].second);
    exchange();
    REQUIRE(heard[2].size() == 2);
    CHECK(heard[2][1] == far);
}
