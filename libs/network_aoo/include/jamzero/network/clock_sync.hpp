#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "jamzero/network/endpoint.hpp"
#include "jamzero/network/packet_transport.hpp"

namespace jamzero::network {

// Least-squares line through the clock offsets to one reference: its time and rate seen from our clock. The rate a node
// follows bends smoothly towards the fit (never a step), so AoO's rate estimator sees a smooth clock.
class ReferenceFit {
public:
    static constexpr size_t kSamples = 128;       // one per second: about two minutes
    static constexpr double kSlewSeconds = 20.0;  // time to close a remaining error (ASSUMED: slow next to AoO's DLL)
    static constexpr double kMaxPpm = 500.0;      // a rate further from 1 is not a quartz: refused

    void reset() noexcept;
    // One offset (local minus reference) measured at local time `localUs`, from a round trip of `rttUs`
    void addSample(int64_t localUs, int64_t offsetUs, int64_t rttUs) noexcept;
    bool locked() const noexcept { return locked_; }
    // Reference seconds per local second, minus 1, in ppm (the rate to follow)
    double ppm() const noexcept { return (rate_ - 1.0) * 1e6; }
    // Rate of the last fit alone (ppm), and the time error the follower was still closing then
    double fitPpm() const noexcept { return fitPpm_; }
    int64_t errorUs() const noexcept { return error_; }

private:
    struct Sample {
        int64_t local;
        int64_t offset;
        int64_t rtt;
    };
    std::array<Sample, kSamples> s_{};
    size_t count_ = 0, next_ = 0;
    bool locked_ = false;
    int64_t anchorLocal_ = 0;
    double anchorRef_ = 0.0;
    double rate_ = 1.0;
    double fitPpm_ = 0.0;
    int64_t error_ = 0;
};

// Wire format (beside AoO on the same socket, never handed to AoO): magic "JZCLK", version 1, type (0 ping, 1 pong),
// sender instance (u32), sequence (u32), t1 (ping: its send time; pong: the ping's t1, i64 us), t2 (pong: the time the ping
// arrived, i64 us). Little endian. 31 bytes.
constexpr size_t kClockDatagramSize = 31;
bool isClockDatagram(const uint8_t* data, uint32_t size) noexcept;

struct ClockSyncStatus {
    uint32_t instance = 0;   // ours
    uint32_t reference = 0;  // the instance followed (ours when we are the reference)
    bool isReference = true;
    bool locked = false;     // following a reference with a fitted rate
    double ppm = 0.0;        // rate followed, against our own clock
    uint32_t peers = 0;      // nodes heard in the last kPeerTimeoutUs
    int64_t rttUs = 0;       // shortest round trip to the reference in the last second
    uint64_t references = 0; // reference changes
};

// Relayed clock: every node of a room stamps AoO's audio at the rate of one reference, the member with the smallest
// instance heard, so AoO's dynamic resampling sees the real drift between the members' sample clocks (whose own clocks come
// from the same quartz as their audio, so each alone sees no drift). Works without any server: the time is exchanged
// between members (NTP-style ping and pong), on the local network as through the room server's punched paths.
// Only the rate is followed, never the time itself: the stamps start at our own clock and never jump.
// Network thread only; no allocation after construction.
class ClockSync {
public:
    static constexpr int64_t kPingIntervalUs = 50000;  // per peer: 20 per second for the shortest trip (5 gave 13-44 ppm where the truth was 25-36)
    static constexpr int64_t kPeerTimeoutUs = 3000000;
    static constexpr size_t kMaxPeers = 16;

    explicit ClockSync(uint32_t instance) noexcept;

    // A clock datagram from `from`, received at local time `nowUs`: answers a ping, takes a pong's measurement
    void onDatagram(const uint8_t* data, uint32_t size, const Endpoint& from, int64_t nowUs, IPacketTransport& transport) noexcept;
    // Pings the peers (the nodes whose audio we hear, plus those that ping us), closes each second's measurement and
    // chooses the reference
    void pump(int64_t nowUs, const Endpoint* audioPeers, size_t count, IPacketTransport& transport) noexcept;
    // The time to stamp AoO's audio with, for a local time (call with increasing times)
    int64_t aooTimeUs(int64_t localUs) noexcept;

    ClockSyncStatus status() const noexcept;

private:
    struct Peer {
        Endpoint addr;
        uint32_t instance = 0;   // 0: not heard yet
        int64_t heardUs = 0;     // last clock datagram from it
        int64_t audioUs = 0;     // last time it was among the audio peers
        int64_t nextPingUs = 0;
        int64_t bestRtt = -1;    // the shortest round trip of the current second, and its offset
        int64_t bestOffset = 0;
        bool used = false;
    };
    Peer* find(const Endpoint& e) noexcept;
    Peer* add(const Endpoint& e, int64_t nowUs) noexcept;
    void send(uint8_t type, uint32_t seq, int64_t t1, int64_t t2, const Endpoint& to, IPacketTransport& transport) noexcept;

    uint32_t instance_;
    uint32_t seq_ = 0;
    std::array<Peer, kMaxPeers> peers_{};
    uint32_t reference_ = 0;  // 0: ourselves
    int64_t secondStartUs_ = 0;
    int64_t lastRttUs_ = 0;
    uint64_t referenceChanges_ = 0;
    ReferenceFit fit_;
    // The AoO time in integers (no double arithmetic at every pump: a library call each on the ESP32-P4): whole
    // microseconds and the parts per billion not yet carried; the rate is set once a second, when the fit changes
    int64_t aooLastLocal_ = 0;
    int64_t aooTimeUs_ = 0;
    int64_t aooCarry_ = 0;
    int64_t ratePpb_ = 0;
};

}  // namespace jamzero::network
