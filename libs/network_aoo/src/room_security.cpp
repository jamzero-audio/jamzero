#include "jamzero/network/room_security.hpp"

#include <algorithm>
#include <cstring>

#include "jamzero/crypto/crypto.hpp"

namespace jamzero::network {

namespace {

constexpr uint8_t kMagic[3] = {'J', 'Z', 'S'};
constexpr uint8_t kVersion = 2;  // 2: channels in ChaCha12-Poly1305 (1 was ChaCha20)
constexpr size_t kHeader = 5;  // magic, version, type
constexpr size_t kMaxPeers = 16;
constexpr size_t kMaxMembersPerKey = 8;

enum Type : uint8_t { Beacon = 1, Hello1 = 2, Hello2 = 3, Hello3 = 4, Channel = 5 };
enum Body : uint8_t { KeyOffer = 1, KeyAck = 2, Activate = 3, ActivateAck = 4, Ping = 5 };

constexpr size_t kNonce = 16;
constexpr size_t kBeaconSize = kHeader + 2 + 8;
constexpr size_t kHello1Size = kHeader + 2 + 8 + 8 + kNonce + 32 + crypto::mlkem768::kPublicKeyBytes;
constexpr size_t kHello2Size = kHeader + 2 + 8 + 8 + kNonce + 32 + crypto::mlkem768::kCiphertextBytes + 32;
constexpr size_t kHello3Size = kHeader + 2 + 8 + 8 + kNonce + 32;
constexpr size_t kChannelHeader = kHeader + 8 + 8 + 8;

void put16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x));
}
void put32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (24 - 8 * i)));
}
void put64(std::vector<uint8_t>& v, uint64_t x) {
    for (int i = 0; i < 8; ++i) v.push_back(static_cast<uint8_t>(x >> (56 - 8 * i)));
}
void putBytes(std::vector<uint8_t>& v, const uint8_t* p, size_t n) { v.insert(v.end(), p, p + n); }
uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
uint32_t get32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
uint64_t get64(const uint8_t* p) { return (uint64_t(get32(p)) << 32) | get32(p + 4); }

std::vector<uint8_t> header(Type type) { return {kMagic[0], kMagic[1], kMagic[2], kVersion, type}; }

bool allZero(const uint8_t* p, size_t n) {
    uint8_t acc = 0;
    for (size_t i = 0; i < n; ++i) acc |= p[i];
    return acc == 0;
}

// CPace generator of one handshake: Elligator 2 of SHA-256 over the code, the tag, the pair and the initiator's nonce
void generator(const std::string& code, uint16_t tag, uint64_t initiator, uint64_t responder, const uint8_t nonce[kNonce], uint8_t g[32]) {
    std::vector<uint8_t> in;
    const char* dsi = "JamZero CPace v1";
    putBytes(in, reinterpret_cast<const uint8_t*>(dsi), std::strlen(dsi));
    in.push_back(static_cast<uint8_t>(code.size()));
    putBytes(in, reinterpret_cast<const uint8_t*>(code.data()), code.size());
    put16(in, tag);
    put64(in, initiator);
    put64(in, responder);
    putBytes(in, nonce, kNonce);
    uint8_t h[32];
    crypto::sha256(in.data(), in.size(), h);
    crypto::elligatorMap(g, h);
    crypto::wipe(in.data(), in.size());
    crypto::wipe(h, sizeof(h));
}

// The four pairwise secrets of a handshake: the two confirmation keys and the two channel keys (initiator to responder,
// responder to initiator), from both shared secrets with the transcript hash as salt
struct PairKeys {
    uint8_t confirmR[32], confirmI[32], keyIR[32], keyRI[32];
    ~PairKeys() { crypto::wipe(this, sizeof(*this)); }
};

bool pairKeys(const uint8_t ssX[32], const uint8_t ssK[32], const uint8_t th2[32], PairKeys& out) {
    uint8_t ikm[64];
    std::memcpy(ikm, ssX, 32);
    std::memcpy(ikm + 32, ssK, 32);
    const char* info = "JamZero pair v1";
    const bool ok = crypto::hkdfSha256(th2, 32, ikm, sizeof(ikm), reinterpret_cast<const uint8_t*>(info), std::strlen(info),
                                       reinterpret_cast<uint8_t*>(&out), 128);
    crypto::wipe(ikm, sizeof(ikm));
    return ok;
}

void confirmMac(const uint8_t key[32], const char* role, const uint8_t th2[32], uint8_t mac[32]) {
    const crypto::Bytes parts[] = {{reinterpret_cast<const uint8_t*>(role), std::strlen(role)}, {th2, 32}};
    crypto::hmacSha256(key, 32, parts, 2, mac);
}

void channelNonce(uint64_t seq, uint8_t nonce[crypto::kNonceBytes]) {
    std::memset(nonce, 0, 4);
    for (int i = 0; i < 8; ++i) nonce[4 + i] = static_cast<uint8_t>(seq >> (56 - 8 * i));
}

}  // namespace

bool roomTagForCode(const std::string& code, uint16_t& tag) {
    if (code.size() != kRoomCodeDigits) return false;
    uint32_t v = 0;
    for (size_t i = 0; i < code.size(); ++i) {
        const char c = code[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        if (i < 4) v = (v << 4) | static_cast<uint32_t>(d);
    }
    tag = static_cast<uint16_t>(v);
    return true;
}

uint64_t memberIdFor(const uint8_t deviceSecret[32], const std::string& code) {
    const crypto::Bytes parts[] = {{reinterpret_cast<const uint8_t*>("member"), 6},
                                   {reinterpret_cast<const uint8_t*>(code.data()), code.size()}};
    uint8_t mac[32];
    crypto::hmacSha256(deviceSecret, 32, parts, 2, mac);
    uint64_t id = get64(mac);
    return id == 0 ? 1 : id;
}

bool isSecurityDatagram(const uint8_t* data, size_t size) noexcept {
    return size >= kHeader && std::memcmp(data, kMagic, 3) == 0;
}

struct RoomSecurity::Peer {
    uint64_t id = 0;
    Endpoint endpoint;
    uint64_t lastHeardMs = 0;  // established: an authenticated channel message; otherwise any datagram of it
    uint64_t backoffUntilMs = 0;
    uint32_t failures = 0;

    enum class Hs : uint8_t { None, Initiating, Responding } hs = Hs::None;
    uint8_t nonce[kNonce] = {};
    uint8_t scalar[32] = {};
    std::vector<uint8_t> dk;     // initiator: ML-KEM decapsulation key
    std::vector<uint8_t> hello;  // the last handshake message sent (Hello1 or Hello2), sent again on a retry or a duplicate
    uint8_t th1[32] = {};
    uint64_t hsStartMs = 0;
    uint64_t hsSentMs = 0;
    uint8_t expectedMacI[32] = {};  // responder
    uint8_t pendingTx[32] = {}, pendingRx[32] = {};

    bool established = false;
    uint64_t establishedMs = 0;
    crypto::Aead tx, rx;
    uint64_t txSeq = 0;
    ReplayWindow rxWindow;
    std::vector<uint8_t> hello3;  // initiator: sent again when a duplicate Hello2 arrives
    uint8_t hello3Nonce[kNonce] = {};
    uint64_t lastPingMs = 0;

    std::vector<uint32_t> acked;  // keys the peer holds
    uint32_t activated = 0;       // the key the peer confirmed sending with
    uint64_t lastOfferMs = 0;
    uint64_t lastActivateMs = 0;

    void wipeHandshake() {
        crypto::wipe(scalar, sizeof(scalar));
        if (!dk.empty()) crypto::wipe(dk.data(), dk.size());
        dk.clear();
        crypto::wipe(expectedMacI, sizeof(expectedMacI));
        crypto::wipe(pendingTx, sizeof(pendingTx));
        crypto::wipe(pendingRx, sizeof(pendingRx));
        hello.clear();
        hs = Hs::None;
    }
    ~Peer() { wipeHandshake(); }
};

struct RoomSecurity::Known {
    RoomKey key;
    uint64_t coordinator = 0;
    std::vector<uint64_t> members;  // who it was made for (the coordinator excluded)
    uint64_t createdMs = 0;
    uint64_t retireAtMs = 0;  // 0: in use
    ~Known() { crypto::wipe(key.secret.data(), key.secret.size()); }
};

RoomSecurity::RoomSecurity(const RoomSecurityConfig& config) : config_(config) {
    valid_ = roomTagForCode(config_.code, tag_) && config_.memberId != 0;
    tokens_ = config_.admissionBurst;
    stats_.memberId = config_.memberId;
}

RoomSecurity::~RoomSecurity() { crypto::wipe(config_.code.data(), config_.code.size()); }

void RoomSecurity::send(const Endpoint& to, std::vector<uint8_t> bytes) {
    if (out_.size() >= 256) out_.pop_front();  // nobody drains: the oldest go
    out_.push_back({to, std::move(bytes)});
}

bool RoomSecurity::popOutgoing(Outgoing& out) {
    if (out_.empty()) return false;
    out = std::move(out_.front());
    out_.pop_front();
    return true;
}

RoomSecurity::Peer* RoomSecurity::findPeer(uint64_t id) {
    for (auto& p : peers_) {
        if (p->id == id) return p.get();
    }
    return nullptr;
}

RoomSecurity::Peer* RoomSecurity::addPeer(uint64_t id, const Endpoint& from, uint64_t nowMs) {
    if (Peer* p = findPeer(id)) return p;
    if (peers_.size() >= kMaxPeers) {
        // Room for a newcomer: the stalest peer without a channel or a handshake goes (beacons are not authenticated)
        auto victim = peers_.end();
        for (auto it = peers_.begin(); it != peers_.end(); ++it) {
            if ((*it)->established || (*it)->hs != Peer::Hs::None) continue;
            if (victim == peers_.end() || (*it)->lastHeardMs < (*victim)->lastHeardMs) victim = it;
        }
        if (victim == peers_.end()) return nullptr;
        peers_.erase(victim);
    }
    auto p = std::make_unique<Peer>();
    p->id = id;
    p->endpoint = from;
    p->lastHeardMs = nowMs;
    peers_.push_back(std::move(p));
    return peers_.back().get();
}

bool RoomSecurity::admit(uint64_t nowMs) {
    if (nowMs > tokensAtMs_) {
        tokens_ = std::min<double>(config_.admissionBurst, tokens_ + double(nowMs - tokensAtMs_) / config_.admissionRefillMs);
        tokensAtMs_ = nowMs;
    }
    if (tokens_ < 1.0) {
        ++stats_.admissionRefused;
        return false;
    }
    tokens_ -= 1.0;
    return true;
}

// A handshake that succeeded gives its admission back: only failed ones (wrong codes, guesses) wear the budget down
void RoomSecurity::refund() { tokens_ = std::min<double>(config_.admissionBurst, tokens_ + 1.0); }

void RoomSecurity::onDatagram(const uint8_t* data, size_t size, const Endpoint& from, uint64_t nowMs) {
    nowMs = monotonic(nowMs);
    if (!valid_ || !isSecurityDatagram(data, size) || data[3] != kVersion) {
        ++stats_.malformed;
        return;
    }
    switch (data[4]) {
        case Beacon: onBeacon(data, size, from, nowMs); break;
        case Hello1: onHello1(data, size, from, nowMs); break;
        case Hello2: onHello2(data, size, from, nowMs); break;
        case Hello3: onHello3(data, size, from, nowMs); break;
        case Channel: onChannel(data, size, from, nowMs); break;
        default: ++stats_.malformed; break;
    }
}

void RoomSecurity::onBeacon(const uint8_t* p, size_t n, const Endpoint& from, uint64_t nowMs) {
    if (n != kBeaconSize) {
        ++stats_.malformed;
        return;
    }
    if (get16(p + kHeader) != tag_) return;  // another room
    const uint64_t id = get64(p + kHeader + 2);
    if (id == config_.memberId || id == 0) return;
    Peer* peer = addPeer(id, from, nowMs);
    if (!peer || peer->established) return;  // an established member's address and liveness come from its channel only
    peer->endpoint = from;
    peer->lastHeardMs = nowMs;
}

void RoomSecurity::startHandshake(Peer& peer, uint64_t nowMs) {
    peer.wipeHandshake();
    uint8_t g[32], ya[32];
    std::vector<uint8_t> ek(crypto::mlkem768::kPublicKeyBytes);
    peer.dk.assign(crypto::mlkem768::kSecretKeyBytes, 0);
    if (!crypto::randomBytes(peer.nonce, kNonce) || !crypto::randomBytes(peer.scalar, 32) ||
        !crypto::mlkem768::keypair(ek.data(), peer.dk.data())) {
        peer.wipeHandshake();
        return;
    }
    generator(config_.code, tag_, config_.memberId, peer.id, peer.nonce, g);
    crypto::x25519(ya, peer.scalar, g);
    std::vector<uint8_t> m = header(Hello1);
    m.reserve(kHello1Size);
    put16(m, tag_);
    put64(m, config_.memberId);
    put64(m, peer.id);
    putBytes(m, peer.nonce, kNonce);
    putBytes(m, ya, 32);
    putBytes(m, ek.data(), ek.size());
    crypto::sha256(m.data(), m.size(), peer.th1);
    peer.hello = m;
    peer.hs = Peer::Hs::Initiating;
    peer.hsStartMs = peer.hsSentMs = nowMs;
    send(peer.endpoint, std::move(m));
}

void RoomSecurity::onHello1(const uint8_t* p, size_t n, const Endpoint& from, uint64_t nowMs) {
    if (n != kHello1Size) {
        ++stats_.malformed;
        return;
    }
    const uint8_t* q = p + kHeader;
    if (get16(q) != tag_) return;
    const uint64_t initiator = get64(q + 2);
    const uint64_t responder = get64(q + 10);
    const uint8_t* nonce = q + 18;
    const uint8_t* ya = nonce + kNonce;
    const uint8_t* ek = ya + 32;
    if (responder != config_.memberId || initiator == 0 || initiator >= config_.memberId) return;  // the smaller id starts
    Peer* peer = addPeer(initiator, from, nowMs);
    if (!peer) return;
    if (!peer->established) peer->lastHeardMs = nowMs;
    if (peer->hs == Peer::Hs::Responding && std::memcmp(peer->nonce, nonce, kNonce) == 0) {
        send(from, peer->hello);  // our Hello2 was lost: the same answer again
        return;
    }
    if (!admit(nowMs)) return;

    peer->wipeHandshake();
    uint8_t g[32], yb[32], ssX[32], ssK[32], th2[32];
    std::vector<uint8_t> ct(crypto::mlkem768::kCiphertextBytes);
    generator(config_.code, tag_, initiator, config_.memberId, nonce, g);
    if (!crypto::randomBytes(peer->scalar, 32)) return;
    crypto::x25519(yb, peer->scalar, g);
    crypto::x25519(ssX, peer->scalar, ya);
    crypto::wipe(peer->scalar, 32);
    if (allZero(ssX, 32) || !crypto::mlkem768::encapsulate(ct.data(), ssK, ek)) {
        ++stats_.malformed;  // a low-order point or a malformed encapsulation key
        return;
    }
    uint8_t th1[32];
    crypto::sha256(p, n, th1);
    std::vector<uint8_t> m = header(Hello2);
    m.reserve(kHello2Size);
    put16(m, tag_);
    put64(m, config_.memberId);
    put64(m, initiator);
    putBytes(m, nonce, kNonce);
    putBytes(m, yb, 32);
    putBytes(m, ct.data(), ct.size());
    std::vector<uint8_t> t(th1, th1 + 32);
    putBytes(t, m.data(), m.size());
    crypto::sha256(t.data(), t.size(), th2);
    PairKeys keys;
    const bool ok = pairKeys(ssX, ssK, th2, keys);
    crypto::wipe(ssX, 32);
    crypto::wipe(ssK, 32);
    if (!ok) return;
    uint8_t macR[32];
    confirmMac(keys.confirmR, "responder", th2, macR);
    confirmMac(keys.confirmI, "initiator", th2, peer->expectedMacI);
    std::memcpy(peer->pendingTx, keys.keyRI, 32);
    std::memcpy(peer->pendingRx, keys.keyIR, 32);
    putBytes(m, macR, 32);
    std::memcpy(peer->nonce, nonce, kNonce);
    peer->hello = m;
    peer->hs = Peer::Hs::Responding;
    peer->hsStartMs = peer->hsSentMs = nowMs;
    if (!peer->established) peer->endpoint = from;
    send(from, std::move(m));
}

void RoomSecurity::onHello2(const uint8_t* p, size_t n, const Endpoint& from, uint64_t nowMs) {
    if (n != kHello2Size) {
        ++stats_.malformed;
        return;
    }
    const uint8_t* q = p + kHeader;
    if (get16(q) != tag_) return;
    const uint64_t responder = get64(q + 2);
    const uint64_t initiator = get64(q + 10);
    const uint8_t* nonce = q + 18;
    const uint8_t* yb = nonce + kNonce;
    const uint8_t* ct = yb + 32;
    const uint8_t* macR = ct + crypto::mlkem768::kCiphertextBytes;
    if (initiator != config_.memberId) return;
    Peer* peer = findPeer(responder);
    if (!peer) return;
    if (peer->hs != Peer::Hs::Initiating || std::memcmp(peer->nonce, nonce, kNonce) != 0) {
        // Our Hello3 was lost: the responder asks again with the same Hello2
        if (peer->established && !peer->hello3.empty() && std::memcmp(peer->hello3Nonce, nonce, kNonce) == 0) send(from, peer->hello3);
        return;
    }
    uint8_t ssX[32], ssK[32], th2[32];
    crypto::x25519(ssX, peer->scalar, yb);
    if (allZero(ssX, 32) || !crypto::mlkem768::decapsulate(ssK, ct, peer->dk.data())) {
        ++stats_.malformed;
        return;
    }
    std::vector<uint8_t> t(peer->th1, peer->th1 + 32);
    putBytes(t, p, n - 32);
    crypto::sha256(t.data(), t.size(), th2);
    PairKeys keys;
    const bool ok = pairKeys(ssX, ssK, th2, keys);
    crypto::wipe(ssX, 32);
    crypto::wipe(ssK, 32);
    uint8_t expected[32];
    if (ok) confirmMac(keys.confirmR, "responder", th2, expected);
    if (!ok || !crypto::equal(expected, macR, 32)) {
        // A different code (or an attacker's guess): nothing more is sent, the admission it cost is not given back
        ++stats_.handshakesFailed;
        ++peer->failures;
        peer->backoffUntilMs = nowMs + std::min<uint64_t>(30000, uint64_t(1000) << std::min<uint32_t>(peer->failures, 5));
        peer->wipeHandshake();
        return;
    }
    uint8_t macI[32];
    confirmMac(keys.confirmI, "initiator", th2, macI);
    std::vector<uint8_t> m = header(Hello3);
    put16(m, tag_);
    put64(m, config_.memberId);
    put64(m, responder);
    putBytes(m, nonce, kNonce);
    putBytes(m, macI, 32);
    peer->hello3 = m;
    std::memcpy(peer->hello3Nonce, nonce, kNonce);
    peer->endpoint = from;
    std::memcpy(peer->pendingTx, keys.keyIR, 32);
    std::memcpy(peer->pendingRx, keys.keyRI, 32);
    send(from, std::move(m));
    establish(*peer, nowMs);
}

void RoomSecurity::onHello3(const uint8_t* p, size_t n, const Endpoint& from, uint64_t nowMs) {
    if (n != kHello3Size) {
        ++stats_.malformed;
        return;
    }
    const uint8_t* q = p + kHeader;
    if (get16(q) != tag_) return;
    const uint64_t initiator = get64(q + 2);
    const uint64_t responder = get64(q + 10);
    const uint8_t* nonce = q + 18;
    const uint8_t* mac = nonce + kNonce;
    if (responder != config_.memberId) return;
    Peer* peer = findPeer(initiator);
    if (!peer || peer->hs != Peer::Hs::Responding || std::memcmp(peer->nonce, nonce, kNonce) != 0) return;
    if (!crypto::equal(mac, peer->expectedMacI, 32)) {
        ++stats_.handshakesFailed;
        peer->wipeHandshake();
        return;
    }
    peer->endpoint = from;
    establish(*peer, nowMs);
}

void RoomSecurity::establish(Peer& peer, uint64_t nowMs) {
    peer.tx.setKey(peer.pendingTx);
    peer.rx.setKey(peer.pendingRx);
    peer.txSeq = 0;
    peer.rxWindow.reset();
    peer.established = true;
    peer.establishedMs = nowMs;
    peer.lastHeardMs = nowMs;
    peer.failures = 0;
    peer.acked.clear();
    peer.activated = 0;
    peer.lastOfferMs = peer.lastActivateMs = 0;
    peer.lastPingMs = 0;
    peer.wipeHandshake();
    // A new channel with the coordinator we follow: it may have restarted (same member id, epochs counted from 1 again), so its
    // next key is taken whatever its epoch. The guard only kept an older Activate of the old channel from undoing a newer one;
    // nothing of the old channel can be replayed into this one (new keys)
    if (peer.id == sendKeyCoordinator_) sendKeyCoordinator_ = 0;
    ++stats_.handshakesOk;
    refund();
}

void RoomSecurity::dropChannel(Peer& peer) {
    peer.established = false;
    peer.tx.clear();
    peer.rx.clear();
    peer.hello3.clear();
    peer.acked.clear();
    peer.activated = 0;
    peer.wipeHandshake();
}

void RoomSecurity::sendChannel(Peer& peer, const uint8_t* body, size_t n) {
    if (!peer.established) return;
    std::vector<uint8_t> m = header(Channel);
    put64(m, config_.memberId);
    put64(m, peer.id);
    const uint64_t seq = peer.txSeq++;
    put64(m, seq);
    m.resize(kChannelHeader + n + crypto::kTagBytes);
    uint8_t nonce[crypto::kNonceBytes];
    channelNonce(seq, nonce);
    if (!peer.tx.seal(nonce, m.data(), kChannelHeader, body, n, m.data() + kChannelHeader)) return;
    send(peer.endpoint, std::move(m));
}

void RoomSecurity::onChannel(const uint8_t* p, size_t n, const Endpoint& from, uint64_t nowMs) {
    if (n < kChannelHeader + crypto::kTagBytes + 1 || n > kChannelHeader + 512) {
        ++stats_.malformed;
        return;
    }
    const uint64_t sender = get64(p + kHeader);
    const uint64_t to = get64(p + kHeader + 8);
    const uint64_t seq = get64(p + kHeader + 16);
    if (to != config_.memberId) return;
    Peer* peer = findPeer(sender);
    if (!peer) return;
    uint8_t nonce[crypto::kNonceBytes];
    channelNonce(seq, nonce);
    uint8_t body[512];
    const size_t bodySize = n - kChannelHeader - crypto::kTagBytes;
    if (!peer->established && peer->hs == Peer::Hs::Responding) {
        // The initiator's Hello3 was lost but its channel already speaks: that proves it holds the keys (and the code)
        crypto::Aead rx;
        rx.setKey(peer->pendingRx);
        if (!rx.open(nonce, p, kChannelHeader, p + kChannelHeader, n - kChannelHeader, body)) {
            ++stats_.malformed;
            return;
        }
        peer->endpoint = from;
        establish(*peer, nowMs);
        peer->rxWindow.mark(seq);
        onBody(*peer, body, bodySize, nowMs);
        return;
    }
    if (!peer->established) return;
    if (!peer->rxWindow.fresh(seq) || !peer->rx.open(nonce, p, kChannelHeader, p + kChannelHeader, n - kChannelHeader, body)) {
        ++stats_.malformed;
        return;
    }
    peer->rxWindow.mark(seq);
    peer->lastHeardMs = nowMs;
    peer->endpoint = from;  // authenticated: a member that moved (a new lease, another path) is followed
    onBody(*peer, body, bodySize, nowMs);
}

void RoomSecurity::offer(Peer& peer, const Known& k) {
    std::vector<uint8_t> b;
    b.push_back(KeyOffer);
    put32(b, k.key.id);
    put32(b, k.key.epoch);
    put64(b, k.coordinator);
    b.push_back(static_cast<uint8_t>(k.members.size()));
    for (uint64_t m : k.members) put64(b, m);
    putBytes(b, k.key.secret.data(), 32);
    sendChannel(peer, b.data(), b.size());
    crypto::wipe(b.data(), b.size());
}

void RoomSecurity::onBody(Peer& peer, const uint8_t* b, size_t n, uint64_t nowMs) {
    if (n < 1) return;
    switch (b[0]) {
        case KeyOffer: {
            if (n < 18) break;
            const size_t count = b[17];
            if (count > kMaxMembersPerKey || n != 18 + count * 8 + 32) break;
            RoomKey key;
            key.id = get32(b + 1);
            key.epoch = get32(b + 5);
            const uint64_t coordinator = get64(b + 9);
            std::vector<uint64_t> members;
            bool forUs = false;
            for (size_t i = 0; i < count; ++i) {
                members.push_back(get64(b + 18 + i * 8));
                forUs = forUs || members.back() == config_.memberId;
            }
            if (key.id == 0 || !forUs) break;
            std::memcpy(key.secret.data(), b + 18 + count * 8, 32);
            if (!findKey(key.id)) addKey(key, coordinator, members, nowMs);
            crypto::wipe(key.secret.data(), 32);
            uint8_t ack[5] = {KeyAck};
            for (int i = 0; i < 4; ++i) ack[1 + i] = b[1 + i];
            sendChannel(peer, ack, sizeof(ack));
            break;
        }
        case KeyAck:
            if (n == 5 && std::find(peer.acked.begin(), peer.acked.end(), get32(b + 1)) == peer.acked.end()) {
                peer.acked.push_back(get32(b + 1));
                if (peer.acked.size() > 8) peer.acked.erase(peer.acked.begin());
            }
            break;
        case Activate: {
            if (n != 9) break;
            const uint32_t id = get32(b + 1);
            const uint32_t epoch = get32(b + 5);
            Known* k = findKey(id);
            // Only the coordinator we follow moves our sending key, and never back to an older one of its. A key that leaves
            // out a member we hear (the coordinator has not reached it yet: simultaneous joins) is taken only once the
            // coordinator insists for longer than a member takes to leave, so a join does not cut that member off meanwhile.
            bool coversUs = k != nullptr;
            for (uint64_t m : aliveMembers(nowMs)) {
                if (k && m != k->coordinator && !std::binary_search(k->members.begin(), k->members.end(), m)) coversUs = false;
            }
            if (activateSeenKey_ != id) {
                activateSeenKey_ = id;
                activateSeenMs_ = nowMs;
            }
            const bool insisted = nowMs - activateSeenMs_ >= config_.peerTimeoutMs;
            if (k && peer.id == coordinatorId(nowMs) && k->coordinator == peer.id && (coversUs || insisted) &&
                (sendKey_ == 0 || sendKeyCoordinator_ != peer.id || epoch > sendEpoch_)) {
                activate(id, nowMs);
            }
            if (sendKey_ == id) {
                uint8_t ack[5] = {ActivateAck};
                for (int i = 0; i < 4; ++i) ack[1 + i] = b[1 + i];
                sendChannel(peer, ack, sizeof(ack));
            }
            break;
        }
        case ActivateAck:
            if (n == 5) peer.activated = get32(b + 1);
            break;
        case Ping: break;
        default: break;
    }
}

RoomSecurity::Known* RoomSecurity::findKey(uint32_t id) {
    for (auto& k : known_) {
        if (k->key.id == id) return k.get();
    }
    return nullptr;
}

RoomSecurity::Known* RoomSecurity::addKey(const RoomKey& key, uint64_t coordinator, const std::vector<uint64_t>& members, uint64_t nowMs) {
    if (known_.size() >= EnvelopeOpener::kMaxKeys) {
        // The oldest key that is neither sent with nor being handed out makes way
        auto victim = known_.end();
        for (auto it = known_.begin(); it != known_.end(); ++it) {
            if ((*it)->key.id == sendKey_ || (*it)->key.id == pendingKey_) continue;
            if (victim == known_.end() || (*it)->createdMs < (*victim)->createdMs) victim = it;
        }
        if (victim == known_.end()) return nullptr;
        known_.erase(victim);
    }
    auto k = std::make_unique<Known>();
    k->key = key;
    k->coordinator = coordinator;
    k->members = members;
    std::sort(k->members.begin(), k->members.end());
    k->createdMs = nowMs;
    known_.push_back(std::move(k));
    publishKeys();
    return known_.back().get();
}

void RoomSecurity::activate(uint32_t keyId, uint64_t nowMs) {
    Known* k = findKey(keyId);
    if (!k) return;
    sendKey_ = keyId;
    sendEpoch_ = k->key.epoch;
    sendKeyCoordinator_ = k->coordinator;
    k->retireAtMs = 0;
    for (auto& other : known_) {
        if (other->key.id != keyId && other->retireAtMs == 0) other->retireAtMs = nowMs + config_.retireMs;
    }
    ++stats_.activations;
    publishKeys();
}

void RoomSecurity::retireKeys(uint64_t nowMs) {
    const size_t before = known_.size();
    known_.erase(std::remove_if(known_.begin(), known_.end(),
                                [&](const std::unique_ptr<Known>& k) {
                                    return k->retireAtMs != 0 && nowMs >= k->retireAtMs && k->key.id != sendKey_ && k->key.id != pendingKey_;
                                }),
                 known_.end());
    if (known_.size() != before) publishKeys();
}

void RoomSecurity::publishKeys() {
    RoomKeys next;
    next.version = keys_.version;
    if (Known* k = findKey(sendKey_)) next.send = k->key;
    for (const auto& k : known_) {
        if (next.openCount < next.open.size()) next.open[next.openCount++] = k->key;
    }
    for (const auto& p : peers_) {
        if (p->established && next.memberCount < next.members.size()) next.members[next.memberCount++] = {p->id, p->endpoint};
    }
    bool same = next.send.id == keys_.send.id && next.openCount == keys_.openCount && next.memberCount == keys_.memberCount;
    for (size_t i = 0; same && i < next.openCount; ++i) same = next.open[i].id == keys_.open[i].id;
    for (size_t i = 0; same && i < next.memberCount; ++i) {
        same = next.members[i].id == keys_.members[i].id && next.members[i].endpoint == keys_.members[i].endpoint;
    }
    if (same) return;
    next.version = keys_.version + 1;
    keys_ = next;
}

std::vector<uint64_t> RoomSecurity::aliveMembers(uint64_t nowMs) const {
    std::vector<uint64_t> ids;
    for (const auto& p : peers_) {
        if (p->established && p->lastHeardMs + config_.peerTimeoutMs > nowMs) ids.push_back(p->id);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

uint64_t RoomSecurity::coordinatorId(uint64_t nowMs) const {
    uint64_t c = config_.memberId;
    for (uint64_t id : aliveMembers(nowMs)) c = std::min(c, id);
    return c;
}

void RoomSecurity::coordinate(uint64_t nowMs) {
    const std::vector<uint64_t> members = aliveMembers(nowMs);
    if (members != lastMembers_) {
        lastMembers_ = members;
        membersChangedMs_ = nowMs;
    }
    if (coordinatorId(nowMs) != config_.memberId) {
        pendingKey_ = 0;
        return;
    }
    if (members.empty()) {
        // Alone: nothing to send to, and nobody who left may read what we would send
        pendingKey_ = 0;
        if (sendKey_ != 0) {
            sendKey_ = 0;
            for (auto& k : known_) {
                if (k->retireAtMs == 0) k->retireAtMs = nowMs + config_.retireMs;
            }
            publishKeys();
        }
        return;
    }
    const Known* active = findKey(sendKey_);
    const bool stale = !active || active->coordinator != config_.memberId || active->members != members ||
                       nowMs - active->createdMs >= config_.rotationMs;
    Known* pending = pendingKey_ ? findKey(pendingKey_) : nullptr;
    if (pending && pending->members != members) pending = nullptr;  // the members changed again: start over
    if (!pending) pendingKey_ = 0;
    if (stale && !pending && nowMs - membersChangedMs_ >= config_.rotationDebounceMs) {
        RoomKey key;
        uint32_t epoch = sendEpoch_;
        for (const auto& k : known_) epoch = std::max(epoch, k->key.epoch);
        key.epoch = epoch + 1;
        do {
            uint8_t b[4];
            if (!crypto::randomBytes(b, 4)) return;
            key.id = get32(b);
        } while (key.id == 0 || findKey(key.id));
        if (!crypto::randomBytes(key.secret.data(), key.secret.size())) return;
        pending = addKey(key, config_.memberId, members, nowMs);
        crypto::wipe(key.secret.data(), key.secret.size());
        if (!pending) return;
        pendingKey_ = key.id;
        pendingSinceMs_ = nowMs;
        pendingActive_ = false;
        ++stats_.rotations;
    }
    if (!pending) return;

    bool allHold = true, allSend = true;
    for (uint64_t id : pending->members) {
        Peer* p = findPeer(id);
        if (!p || !p->established) continue;
        const bool holds = std::find(p->acked.begin(), p->acked.end(), pending->key.id) != p->acked.end();
        allHold = allHold && holds;
        allSend = allSend && p->activated == pending->key.id;
        if (!holds && nowMs - p->lastOfferMs >= config_.offerRetryMs) {
            p->lastOfferMs = nowMs;
            offer(*p, *pending);
        }
    }
    if (!pendingActive_ && (allHold || nowMs - pendingSinceMs_ >= config_.offerTimeoutMs)) {
        activate(pending->key.id, nowMs);
        pendingActive_ = true;
        pendingSinceMs_ = nowMs;
    }
    if (pendingActive_) {
        for (uint64_t id : pending->members) {
            Peer* p = findPeer(id);
            if (!p || !p->established || p->activated == pending->key.id) continue;
            if (nowMs - p->lastActivateMs >= config_.offerRetryMs) {
                p->lastActivateMs = nowMs;
                uint8_t b[9] = {Activate};
                for (int i = 0; i < 4; ++i) b[1 + i] = static_cast<uint8_t>(pending->key.id >> (24 - 8 * i));
                for (int i = 0; i < 4; ++i) b[5 + i] = static_cast<uint8_t>(pending->key.epoch >> (24 - 8 * i));
                sendChannel(*p, b, sizeof(b));
            }
        }
        if (allSend || nowMs - pendingSinceMs_ >= 2 * config_.offerTimeoutMs) pendingKey_ = 0;
    }
}

// Each member makes sure the members a key was made for hold the key it sends with (a member that missed the coordinator's
// offer, or reached us and not the coordinator, still opens our envelopes)
void RoomSecurity::relayKeys(uint64_t nowMs) {
    const Known* k = findKey(sendKey_);
    if (!k) return;
    for (auto& p : peers_) {
        if (!p->established || k->key.id == pendingKey_) continue;
        if (!std::binary_search(k->members.begin(), k->members.end(), p->id) && k->coordinator != p->id) continue;
        if (std::find(p->acked.begin(), p->acked.end(), k->key.id) != p->acked.end()) continue;
        if (nowMs - p->lastOfferMs < config_.offerRetryMs) continue;
        p->lastOfferMs = nowMs;
        offer(*p, *k);
    }
}

void RoomSecurity::tick(uint64_t nowMs, const Endpoint* extra, size_t extraCount) {
    nowMs = monotonic(nowMs);
    if (!valid_) return;
    lastTickMs_ = nowMs;
    if (!beaconSent_ || nowMs - lastBeaconMs_ >= config_.beaconMs) {
        beaconSent_ = true;
        lastBeaconMs_ = nowMs;
        std::vector<uint8_t> b = header(Beacon);
        put16(b, tag_);
        put64(b, config_.memberId);
        send(Endpoint{0xFFFFFFFFu, config_.port}, b);
        for (size_t i = 0; i < extraCount; ++i) send(extra[i], b);
    }

    for (auto it = peers_.begin(); it != peers_.end();) {
        Peer& p = **it;
        const uint64_t silent = nowMs > p.lastHeardMs ? nowMs - p.lastHeardMs : 0;
        if (p.established && silent >= config_.peerTimeoutMs) dropChannel(p);  // left, rebooted or cut off
        if (p.hs != Peer::Hs::None && nowMs - p.hsStartMs >= config_.handshakeTimeoutMs) {
            ++stats_.handshakesTimedOut;
            ++p.failures;
            p.backoffUntilMs = nowMs + std::min<uint64_t>(30000, uint64_t(500) << std::min<uint32_t>(p.failures, 6));
            p.wipeHandshake();
        }
        if (!p.established && p.hs == Peer::Hs::None && silent >= 3 * uint64_t(config_.peerTimeoutMs)) {
            it = peers_.erase(it);
            continue;
        }
        if (p.hs == Peer::Hs::Initiating && nowMs - p.hsSentMs >= config_.handshakeRetryMs) {
            p.hsSentMs = nowMs;
            send(p.endpoint, p.hello);
        }
        // The member with the smaller id starts the handshake with a member it heard and holds no channel with
        if (!p.established && p.hs == Peer::Hs::None && config_.memberId < p.id && nowMs >= p.backoffUntilMs &&
            silent < config_.peerTimeoutMs && admit(nowMs)) {
            startHandshake(p, nowMs);
        }
        if (p.established && nowMs - p.lastPingMs >= config_.beaconMs) {
            p.lastPingMs = nowMs;
            const uint8_t ping = Ping;
            sendChannel(p, &ping, 1);
        }
        ++it;
    }

    coordinate(nowMs);
    relayKeys(nowMs);
    retireKeys(nowMs);
    publishKeys();  // the members and their addresses
}

RoomSecurityStatus RoomSecurity::status() const {
    RoomSecurityStatus s = stats_;
    const uint64_t now = lastTickMs_;
    s.members = static_cast<uint32_t>(aliveMembers(now).size());
    s.coordinator = coordinatorId(now);
    s.isCoordinator = s.coordinator == config_.memberId;
    s.sendKey = sendKey_;
    s.epoch = sendEpoch_;
    return s;
}

}  // namespace jamzero::network
