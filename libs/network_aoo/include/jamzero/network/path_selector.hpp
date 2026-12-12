#pragma once

#include <cstddef>
#include <cstdint>

#include "jamzero/network/packet_transport.hpp"

namespace jamzero::network {

// Path probes: "JZPTH" | version (1) | kind (0 probe, 1 echo) | nonce (8, as received) = 15 bytes. Plain (an encrypted
// room's envelope does not carry them): they hold no audio and no secret, an echo is only taken for a nonce we sent on
// that path, and an attacker on a path can at worst make it look slower or dead, never get traffic it could read
constexpr uint32_t kPathDatagramBytes = 15;
bool isPathDatagram(const uint8_t* data, uint32_t size) noexcept;

struct PathSelectorConfig {
    int64_t probeIntervalUs = 200000;  // 5 probes a second on every path of a member
    int64_t windowUs = 5000000;        // a path's round trip is the shortest of its last 5 s (ASSUMED)
    // A path without an echo for this long is dead (5 probes; ASSUMED). Well under the room security's peer timeout (3 s,
    // with a ping each second), or a member would leave over a path that died
    int64_t lossUs = 1000000;
    int64_t marginUs = 500;            // a path wins by at least this much on its shortest round trip (ASSUMED)
    int64_t stableUs = 10000000;       // ... without a break for this long (ASSUMED)
    uint32_t echoesPerSecond = 200;    // at most this many probes answered a second (a flood is not echoed)
};

// Per member of a room, the paths it can be reached on (its IPv4 address and its IPv6 ones), the shortest one chosen by
// measurement. Sits between the room's layers and the socket: above it, a member is one address, its identity (the one
// AoO, the clock and the room security know, so that switching paths never restarts an AoO stream); below it, each
// datagram goes out on the member's active path, and what arrives on any of its paths is handed up as from the identity.
//
// The identity is a path too, and the active one at first. A switch goes to a path whose shortest round trip is shorter
// by the margin for the whole stable time, or at once when the active path died (it echoed before and stopped) while
// another lives. A member that never echoes (an older node) keeps its identity. Network thread only; no allocation.
class PathSelector final : public IPacketTransport {
public:
    static constexpr size_t kMaxMembers = 16;
    static constexpr size_t kMaxPaths = 3;  // the identity and two more

    struct PathStatus {
        Endpoint address;
        int64_t rttUs = -1;  // shortest round trip of the window; -1 none
        bool alive = false;
    };
    struct MemberStatus {
        Endpoint identity;
        size_t paths = 0;
        size_t active = 0;  // index in path[]
        uint32_t switches = 0;
        PathStatus path[kMaxPaths];
    };

    PathSelector(IPacketTransport& inner, uint64_t seed, PathSelectorConfig config = {});

    // The other paths of `identity` (replacing the ones given before; the identity's own measurements are kept, and so are
    // those of a path given again). False if the table is full; extra paths, and the identity itself, are ignored
    bool setPaths(const Endpoint& identity, const Endpoint* others, size_t count) noexcept;
    void removeMember(const Endpoint& identity) noexcept;

    // A received datagram: true if it was a path probe or echo (taken here); otherwise `from` becomes the member's identity
    // when it came on one of its paths
    bool onDatagram(const uint8_t* data, uint32_t size, Endpoint& from, int64_t nowUs) noexcept;
    // Probes, measurements and switches
    void pump(int64_t nowUs) noexcept;

    void sendPacket(const uint8_t* data, uint32_t size, const Endpoint& to) noexcept override;
    bool ready() const noexcept override { return inner_.ready(); }
    void wake() noexcept override { inner_.wake(); }
    void beginBatch() noexcept override { inner_.beginBatch(); }
    void endBatch() noexcept override { inner_.endBatch(); }

    // The address `identity`'s datagrams go to now (the identity itself when it is not a member)
    Endpoint activePath(const Endpoint& identity) const noexcept;
    size_t status(MemberStatus* out, size_t max) const noexcept;
    uint64_t probesSent() const noexcept { return probesSent_; }
    uint64_t echoesSent() const noexcept { return echoesSent_; }

private:
    static constexpr size_t kPending = 8;
    static constexpr size_t kBuckets = 8;  // one per second of the window (at most 8 s)

    struct Path {
        Endpoint address;
        uint64_t pendingNonce[kPending] = {};
        int64_t pendingAt[kPending] = {};
        size_t pendingNext = 0;
        int64_t bucketMin[kBuckets] = {};  // per second of the window: shortest round trip, 0 none
        int64_t bucketSecond[kBuckets] = {};
        int64_t lastEchoUs = -1;  // -1: never
        int64_t firstProbeUs = -1;  // -1: never probed
        void clearMeasurements() noexcept;
        int64_t rtt(int64_t nowUs, int64_t windowUs) const noexcept;
        bool alive(int64_t nowUs, int64_t lossUs) const noexcept { return lastEchoUs >= 0 && nowUs - lastEchoUs <= lossUs; }
    };
    struct Member {
        bool used = false;
        Endpoint identity;
        Path path[kMaxPaths];
        size_t paths = 0;
        size_t active = 0;
        size_t candidate = kMaxPaths;  // the path that has been winning since candidateSince
        int64_t candidateSince = 0;
        uint32_t switches = 0;
    };

    Member* find(const Endpoint& identity) noexcept;
    const Member* find(const Endpoint& identity) const noexcept;
    void probe(Path& path, int64_t nowUs) noexcept;
    void choose(Member& m, int64_t nowUs) noexcept;
    uint64_t nextRandom() noexcept;

    IPacketTransport& inner_;
    PathSelectorConfig config_;
    uint64_t rng_;
    Member members_[kMaxMembers];
    int64_t lastProbeUs_ = -1;
    int64_t echoSecond_ = -1;
    uint32_t echoesThisSecond_ = 0;
    uint64_t probesSent_ = 0;
    uint64_t echoesSent_ = 0;
};

}  // namespace jamzero::network
