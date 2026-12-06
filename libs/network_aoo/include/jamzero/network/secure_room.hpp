#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "jamzero/network/packet_transport.hpp"
#include "jamzero/network/room_security.hpp"
#include "jamzero/network/secure_envelope.hpp"

namespace jamzero::network {

struct SecureRoomStatus {
    RoomSecurityStatus security;
    EnvelopeOpener::Stats open;
    uint64_t sealed = 0;
    uint64_t unsealed = 0;     // datagrams not sent: no room key yet (not admitted), or too large
    uint64_t plaintextDropped = 0;  // datagrams that were neither an envelope nor ours (another node's plain AoO, say)
    uint64_t controlDropped = 0;    // security datagrams dropped because the queue to the security thread was full
    uint32_t sendKey = 0;
    double sealMaxUs = 0.0, openMaxUs = 0.0;  // the slowest seal and open since the start (steady clock)
    uint64_t sealNs = 0, openNs = 0, openedCount = 0;  // time spent sealing and opening since the start, envelopes opened
};

// Called on the thread that is about to start the security thread (a platform sets its stack and core there)
void setSecureRoomThreadHook(void (*hook)());

// The room encryption at the node's socket: what the node sends goes out sealed (secure_envelope.hpp), what arrives is
// opened before it reaches AoO, the room announces or the clock, and the security datagrams (room_security.hpp) go to the
// security engine. The network thread only seals and opens (no handshake, no key derivation but a new sender's): the
// handshakes (X25519, ML-KEM, several ms on the ESP32-P4) run on the security thread, which hands back its datagrams and
// the keys through queues. Threaded = false runs the engine on the network thread (the deterministic simulator).
//
// IPacketTransport: the AoO session and the clock send through it (sealed); ready() and wake() are the inner transport's.
class SecureRoom final : public IPacketTransport {
public:
    SecureRoom(const RoomSecurityConfig& config, IPacketTransport& inner, bool threaded);
    ~SecureRoom() override;
    SecureRoom(const SecureRoom&) = delete;
    SecureRoom& operator=(const SecureRoom&) = delete;

    bool valid() const noexcept { return valid_; }

    // --- Network thread ---
    void sendPacket(const uint8_t* data, uint32_t size, const Endpoint& to) noexcept override;
    bool ready() const noexcept override { return inner_.ready(); }
    void wake() noexcept override { inner_.wake(); }
    // Seals once and sends the same envelope to every endpoint
    void sendToAll(const uint8_t* data, uint32_t size, const Endpoint* to, size_t count) noexcept;

    enum class Inbound : uint8_t { Opened, Control, Dropped };
    // A datagram from the socket: Opened (the plaintext is in `out`, outSize bytes), Control (taken by the security
    // engine) or Dropped (anything else: plaintext, forged, replayed, a key we do not hold)
    Inbound receive(const uint8_t* data, uint32_t size, const Endpoint& from, uint64_t nowMs, uint8_t* out, size_t capacity,
                    size_t& outSize) noexcept;
    // Timers and handoffs; `members`: where beacons go besides the broadcast address (the room server's members)
    void pump(uint64_t nowMs, const Endpoint* members, size_t count);

    // Any thread
    SecureRoomStatus status() const;
    bool hasSendKey() const noexcept { return sendKeyId_.load(std::memory_order_relaxed) != 0; }

private:
    struct Datagram {
        Endpoint peer;
        uint64_t nowMs = 0;
        std::vector<uint8_t> bytes;
    };
    void threadMain();
    void drainEngine();
    void applyKeys(const RoomKeys& keys);

    IPacketTransport& inner_;
    bool threaded_;
    bool valid_ = false;
    std::unique_ptr<RoomSecurity> engine_;  // the security thread's (or the network thread's when not threaded)

    // Network thread
    EnvelopeSealer sealer_;
    EnvelopeOpener opener_;
    uint64_t keysVersion_ = 0;
    uint8_t buffer_[kEnvelopeMaxBytes];
    uint64_t lastNowMs_ = 0;

    // Shared with the security thread
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Datagram> in_;
    std::deque<Datagram> out_;
    RoomKeys keys_;
    std::vector<Endpoint> members_;
    uint64_t nowMs_ = 0;
    bool stop_ = false;
    RoomSecurityStatus security_;
    std::thread thread_;

    std::atomic<uint32_t> sendKeyId_{0};
    std::atomic<uint64_t> sealed_{0}, unsealed_{0}, plaintextDropped_{0}, controlDropped_{0};
    std::atomic<uint64_t> sealMaxNs_{0}, openMaxNs_{0};
    std::atomic<uint64_t> sealNs_{0}, openNs_{0}, opened_{0};  // time spent sealing and opening, envelopes opened
    mutable std::mutex statsMutex_;
    EnvelopeOpener::Stats openStats_;
};

}  // namespace jamzero::network
