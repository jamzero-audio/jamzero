#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "jamzero/crypto/crypto.hpp"

namespace jamzero::network {

// Data plane of the room encryption (see room_security.hpp): every datagram between members (AoO, room announces, clock
// pings) travels in one envelope, sealed once whatever the number of recipients, so a copy forwarded, duplicated for
// redundancy or sent over another path opens the same way (the first copy is taken, the others are replays).
//
// Envelope: "JZE" | version (1) | key id (u32 BE) | sender (u64 BE) | sequence (48 bits BE) | ciphertext | tag (16)
// The 22-byte header is authenticated (AEAD additional data), not encrypted. The key is the sender's own:
// HKDF-SHA256(salt = "JamZero room v1" | key id, secret = the room secret of that key, info = "sender" | sender), and the
// sender is drawn at random each time a node starts sending under a key, so a sequence never restarts under a key that
// was used (a node that reboots, or takes the same room key again, sends as a new sender). Nonce = 6 zero bytes | sequence.
constexpr uint8_t kEnvelopeVersion = 2;  // 2: ChaCha12-Poly1305 (1 was ChaCha20)
constexpr size_t kEnvelopeHeaderBytes = 22;
constexpr size_t kEnvelopeOverhead = kEnvelopeHeaderBytes + crypto::kTagBytes;
constexpr size_t kEnvelopeMaxBytes = 2048;  // a sealed datagram (AoO's are about 450 bytes with stereo 24-bit blocks of 64)

// A room key: what a coordinator distributes (room_security.hpp); the data plane only needs id and secret
struct RoomKey {
    uint32_t id = 0;  // 0 = none
    uint32_t epoch = 0;
    std::array<uint8_t, 32> secret{};
};

bool isEnvelope(const uint8_t* data, size_t size) noexcept;
// The sender key of `sender` under `key`
bool deriveSenderKey(const RoomKey& key, uint64_t sender, uint8_t out[crypto::kKeyBytes]) noexcept;

// Sequence numbers already taken: a sliding window of kSize behind the highest (older ones are refused)
class ReplayWindow {
public:
    static constexpr uint64_t kSize = 1024;
    bool fresh(uint64_t seq) const noexcept;
    void mark(uint64_t seq) noexcept;
    void reset() noexcept { *this = ReplayWindow(); }

private:
    uint64_t highest_ = 0;
    bool any_ = false;
    std::array<uint64_t, kSize / 64> bits_{};
};

// Network thread: seals what this node sends
class EnvelopeSealer {
public:
    // Starts sending under `key` as a new random sender, sequence from 0; false if the platform's random source failed
    bool setKey(const RoomKey& key) noexcept;
    void clear() noexcept;
    bool hasKey() const noexcept { return aead_.hasKey(); }
    uint32_t keyId() const noexcept { return keyId_; }
    uint64_t sender() const noexcept { return sender_; }
    // Writes the envelope of `in` into `out`; returns its size, 0 without a key or room
    size_t seal(const uint8_t* in, size_t size, uint8_t* out, size_t capacity) noexcept;

private:
    crypto::Aead aead_;
    uint32_t keyId_ = 0;
    uint64_t sender_ = 0;
    uint64_t seq_ = 0;
};

// Network thread: opens what the members send. Keeps the sender keys it derived (kMaxSenders, least recently used first);
// a sender not known yet costs one derivation, at most kDerivationsPerSecond (a flood of forged senders cannot take the
// network thread).
class EnvelopeOpener {
public:
    enum class Result : uint8_t { Ok, Malformed, UnknownKey, Forged, Replayed, Throttled };
    static constexpr size_t kMaxKeys = 4;
    static constexpr size_t kMaxSenders = 16;
    static constexpr uint32_t kDerivationsPerSecond = 20;

    struct Stats {
        uint64_t opened = 0, malformed = 0, unknownKey = 0, forged = 0, replayed = 0, throttled = 0, derivations = 0;
    };

    EnvelopeOpener();
    ~EnvelopeOpener();
    // The keys that open envelopes; the senders of keys no longer listed are forgotten
    void setKeys(const RoomKey* keys, size_t count) noexcept;
    // Opens `in` into `out` (the plaintext, outSize bytes); out may not alias in
    Result open(const uint8_t* in, size_t size, uint8_t* out, size_t capacity, size_t& outSize, uint64_t nowMs) noexcept;
    const Stats& stats() const noexcept { return stats_; }

private:
    struct Sender;
    std::array<RoomKey, kMaxKeys> keys_{};
    size_t keyCount_ = 0;
    std::unique_ptr<Sender[]> senders_;
    uint64_t useClock_ = 0;
    uint64_t budgetMs_ = 0;
    uint32_t budget_ = kDerivationsPerSecond;
    Stats stats_;
};

}  // namespace jamzero::network
