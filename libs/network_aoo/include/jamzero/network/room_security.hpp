#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "jamzero/network/endpoint.hpp"
#include "jamzero/network/secure_envelope.hpp"

namespace jamzero::network {

// Control plane of the room encryption: who is a member, and the keys of the data plane (secure_envelope.hpp).
//
// - Credential: the room code (12 hexadecimal digits, 48 bits) and nothing else. Its first 4 digits are the room's tag,
//   public: the LAN beacons and the room server's group carry it so members find each other. The other 32 bits never
//   leave the device in any form an observer could test a guess against.
// - Admission: two members prove to each other that they hold the same code with CPace on Curve25519 (the generator is
//   Elligator 2 of a hash of the code, the pair and a fresh nonce), so a recorded handshake gives no way to test guesses
//   offline, and an active attacker (the room server included) tests one guess per handshake. Each node admits at most
//   kAdmissionBurst handshakes at once, then one every kAdmissionRefillMs, counting the ones it starts and the ones it
//   answers. The same handshake carries an ML-KEM-768 encapsulation; the pairwise keys come from both secrets (HKDF over
//   the transcript), so recorded traffic stays secret against a future quantum computer. Authentication itself is
//   classical (an attacker with a quantum computer during the handshake could test guesses of the code).
// - Pairwise channels (ChaCha12-Poly1305, one key per direction) carry the room keys. The coordinator is the member with the
//   smallest member id among those this node holds a channel with (and itself): nobody has to stay online for the room
//   to go on. When the members it sees change (a join, a leave, a reboot), and every kRotationMs, it draws a new room
//   secret (256 bits, RAM only), offers it to every member, and once they hold it (or kOfferTimeoutMs) tells them to send
//   with it. Every member still opens the previous keys for kRetireMs, so a rotation loses no packet. A key is only ever
//   given to the members it was made for: a newcomer cannot open what was said before it joined, and a member who left
//   cannot open what is said after the next rotation.
// - Member ids: per room, an HMAC of the device's persistent secret and the code (memberIdFor), so they stay the same
//   across reboots (the coordinator does not move) and two rooms cannot be linked by them.
//
// Wire format (beside AoO on the node's socket, never handed to AoO): "JZS" | version 1 | type | ...
//   Beacon (1):  tag (2) | member (8)   (not authenticated: only says where to start a handshake)
//   Hello1 (2):  tag | initiator (8) | responder (8) | nonce (16) | Ya (32) | ML-KEM encapsulation key (1184)
//   Hello2 (3):  tag | responder | initiator | nonce | Yb (32) | ML-KEM ciphertext (1088) | MAC (32)
//   Hello3 (4):  tag | initiator | responder | nonce | MAC (32)
//   Channel (5): from (8) | to (8) | sequence (8) | ChaCha12-Poly1305(body) | tag (16); the header is the additional data
// Integers big endian. The member with the smaller id starts the handshake.
//
// Not thread safe: one thread drives it (SecureRoom does, on a thread of its own or on the network thread).

constexpr size_t kRoomCodeDigits = 12;

// A room code as the device stores it (12 upper-case hexadecimal digits) -> its 16-bit public tag (its first 4 digits);
// false for anything else
bool roomTagForCode(const std::string& code, uint16_t& tag);
// The member id of this device in a room: HMAC-SHA256(device secret, "member" | code), first 8 bytes (never 0)
uint64_t memberIdFor(const uint8_t deviceSecret[32], const std::string& code);
bool isSecurityDatagram(const uint8_t* data, size_t size) noexcept;

struct RoomSecurityConfig {
    std::string code;        // the room code, 12 upper-case hexadecimal digits
    uint64_t memberId = 0;   // memberIdFor(device secret, code)
    uint16_t port = 0;       // beacons go to the broadcast address on this port
    uint32_t beaconMs = 1000;
    uint32_t peerTimeoutMs = 3000;        // a member silent this long has left
    uint32_t handshakeRetryMs = 300;      // a handshake message not answered is sent again
    uint32_t handshakeTimeoutMs = 2500;   // then the attempt is given up
    uint32_t rotationDebounceMs = 250;    // the members seen must hold still this long before a new key (simultaneous joins)
    uint32_t offerRetryMs = 250;
    uint32_t offerTimeoutMs = 1500;       // members that did not take the new key by then are left behind
    uint32_t rotationMs = 10 * 60 * 1000; // periodic rotation
    uint32_t retireMs = 5000;             // older keys still open envelopes this long after a newer one is in use
    uint32_t admissionBurst = 8;          // handshakes admitted at once
    uint32_t admissionRefillMs = 6000;    // then one per this many ms (ASSUMED: see doc/MEASUREMENTS.md, Room encryption)
};

// A member this node holds a channel with, and where it was last heard from
struct RoomMember {
    uint64_t id = 0;
    Endpoint endpoint;
};

// What the data plane needs; `version` changes whenever any of it does
struct RoomKeys {
    static constexpr size_t kMaxMembers = 16;
    uint64_t version = 0;
    RoomKey send;                                        // id 0: nothing may be sent yet
    std::array<RoomKey, EnvelopeOpener::kMaxKeys> open;  // keys whose envelopes are accepted
    size_t openCount = 0;
    std::array<RoomMember, kMaxMembers> members;         // the established members (one envelope for several of them)
    size_t memberCount = 0;
};

struct RoomSecurityStatus {
    uint64_t memberId = 0;
    uint64_t coordinator = 0;
    bool isCoordinator = false;
    uint32_t members = 0;        // channels established with members heard in the last peerTimeoutMs
    uint32_t sendKey = 0;        // id of the key we send with (0: none)
    uint32_t epoch = 0;
    uint64_t handshakesOk = 0;
    uint64_t handshakesFailed = 0;   // a MAC did not match: a wrong code, or an attacker's guess
    uint64_t handshakesTimedOut = 0;
    uint64_t admissionRefused = 0;   // handshakes not started or answered: the admission budget was spent
    uint64_t rotations = 0;          // room keys this node made as coordinator
    uint64_t activations = 0;        // room keys this node started sending with
    uint64_t malformed = 0;          // security datagrams refused (size, tag, forged channel message, replay)
};

class RoomSecurity {
public:
    struct Outgoing {
        Endpoint to;
        std::vector<uint8_t> bytes;
    };

    explicit RoomSecurity(const RoomSecurityConfig& config);
    ~RoomSecurity();
    RoomSecurity(const RoomSecurity&) = delete;
    RoomSecurity& operator=(const RoomSecurity&) = delete;

    bool valid() const noexcept { return valid_; }

    // A datagram for which isSecurityDatagram() is true
    void onDatagram(const uint8_t* data, size_t size, const Endpoint& from, uint64_t nowMs);
    // Timers: beacons (to the broadcast address and to `extra`, the members met through the room server), handshakes,
    // members leaving, the coordinator's rotations
    void tick(uint64_t nowMs, const Endpoint* extra = nullptr, size_t extraCount = 0);
    // Datagrams to send, in order
    bool popOutgoing(Outgoing& out);

    const RoomKeys& keys() const noexcept { return keys_; }
    RoomSecurityStatus status() const;

    struct Peer;
    struct Known;

private:
    void send(const Endpoint& to, std::vector<uint8_t> bytes);
    Peer* findPeer(uint64_t id);
    Peer* addPeer(uint64_t id, const Endpoint& from, uint64_t nowMs);
    bool admit(uint64_t nowMs);
    void refund();
    void onBeacon(const uint8_t* p, size_t n, const Endpoint& from, uint64_t nowMs);
    void onHello1(const uint8_t* p, size_t n, const Endpoint& from, uint64_t nowMs);
    void onHello2(const uint8_t* p, size_t n, const Endpoint& from, uint64_t nowMs);
    void onHello3(const uint8_t* p, size_t n, const Endpoint& from, uint64_t nowMs);
    void onChannel(const uint8_t* p, size_t n, const Endpoint& from, uint64_t nowMs);
    void onBody(Peer& peer, const uint8_t* body, size_t n, uint64_t nowMs);
    void startHandshake(Peer& peer, uint64_t nowMs);
    void establish(Peer& peer, uint64_t nowMs);
    void dropChannel(Peer& peer);
    void sendChannel(Peer& peer, const uint8_t* body, size_t n);
    void offer(Peer& peer, const Known& key);
    std::vector<uint64_t> aliveMembers(uint64_t nowMs) const;
    uint64_t coordinatorId(uint64_t nowMs) const;
    void coordinate(uint64_t nowMs);
    void relayKeys(uint64_t nowMs);
    void activate(uint32_t keyId, uint64_t nowMs);
    Known* findKey(uint32_t id);
    Known* addKey(const RoomKey& key, uint64_t coordinator, const std::vector<uint64_t>& members, uint64_t nowMs);
    void retireKeys(uint64_t nowMs);
    void publishKeys();

    RoomSecurityConfig config_;
    bool valid_ = false;
    uint16_t tag_ = 0;
    uint64_t lastBeaconMs_ = 0;
    uint64_t lastTickMs_ = 0;
    bool beaconSent_ = false;
    double tokens_ = 0.0;
    uint64_t tokensAtMs_ = 0;
    // The engine's time never goes back: a datagram is stamped when it arrived, a tick with the caller's last pump, which can
    // be older (a handshake started at a datagram's time then timed out at once on an older tick: unsigned differences)
    uint64_t latestMs_ = 0;
    uint64_t monotonic(uint64_t nowMs) {
        if (nowMs > latestMs_) latestMs_ = nowMs;
        return latestMs_;
    }
    std::vector<std::unique_ptr<Peer>> peers_;
    std::vector<std::unique_ptr<Known>> known_;
    uint32_t sendKey_ = 0;
    uint64_t sendKeyCoordinator_ = 0;
    uint32_t sendEpoch_ = 0;
    // Coordinator: the key being handed out and the members it was made for
    uint32_t pendingKey_ = 0;
    uint32_t activateSeenKey_ = 0;  // member: the last key a coordinator told us to send with, and since when
    uint64_t activateSeenMs_ = 0;
    uint64_t pendingSinceMs_ = 0;
    bool pendingActive_ = false;
    std::vector<uint64_t> lastMembers_;
    uint64_t membersChangedMs_ = 0;
    RoomKeys keys_;
    std::deque<Outgoing> out_;
    RoomSecurityStatus stats_;
};

}  // namespace jamzero::network
