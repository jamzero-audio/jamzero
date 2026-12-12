#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "jamzero/network/endpoint.hpp"

namespace jamzero::network {

// Rooms on the local network, without a server. Every node broadcasts a short announce: its room, a random instance id, the
// player name the others show for it and,
// for each member it holds a receive slot for, the sink it reserved for that member. A node hearing another instance of its
// room gives it a free slot (its sink is then listed in our announces); once the other's announce lists a sink for us, our
// stream goes there. A member silent for the timeout leaves and its slot is freed. A node with no free slot ignores the
// newcomer entirely (it neither hears nor sends to it), so both sides stay consistent. Nothing here touches a socket.

// Announce datagram: "JZLAN" | version | instance (u32 BE) | room length (u8) | room id (1..32 bytes, [a-z0-9_-])
// | name length (u8) | player name (0..24 bytes, printable ASCII)
// | route count (u8, at most kLanMaxRoutes) | per route: member instance (u32 BE), sink reserved for it (u16 BE, not 0)
// | address count (u8, at most kLanMaxAddresses) | per address: IPv6 (16 bytes), UDP port (u16 BE, not 0)
// The addresses are the announcer's other paths (PathSelector): global IPv6 only (not link-local, multicast, loopback,
// unspecified or IPv4-mapped). Version 2 added the name, 3 the addresses; an older announce is refused (both ends run the
// same firmware).
constexpr uint8_t kLanAnnounceVersion = 3;
constexpr size_t kLanMaxRoutes = 8;
constexpr size_t kLanMaxName = 24;
constexpr size_t kLanMaxAddresses = 2;
constexpr size_t kLanAnnounceMaxBytes = 5 + 1 + 4 + 1 + 32 + 1 + kLanMaxName + 1 + kLanMaxRoutes * 6 + 1 + kLanMaxAddresses * 18;

// Whether an IPv6 endpoint may be announced and used as a path (global: see above; port not 0)
bool isAnnounceableIpv6(const Endpoint& e) noexcept;

struct LanAnnounce {
    struct Route {
        uint32_t instance = 0;  // a member of the room
        uint32_t sink = 0;      // the announcer's sink for that member's stream
    };
    uint32_t instance = 0;
    std::string room;
    std::string name;  // the announcer's player name ("" = none given)
    std::vector<Route> routes;
    std::vector<Endpoint> addresses{};  // the announcer's IPv6 paths (a default: older initializers leave it out)
};

// True when the datagram starts with the announce magic (it is then never handed to AoO)
bool isLanAnnounce(const uint8_t* data, uint32_t size) noexcept;
// Writes the announce; returns its size, 0 if the room id, the name or a route is invalid, or the buffer too small
size_t encodeLanAnnounce(const LanAnnounce& announce, uint8_t* out, size_t capacity);
// Validates and reads an announce; false for anything malformed (version, lengths, characters, sink 0, too many routes)
bool decodeLanAnnounce(const uint8_t* data, uint32_t size, LanAnnounce& out);

class LanDiscovery {
public:
    struct Event {
        // Joined: a member took a slot (we can hear it). Route: the sink it reserved for us changed (remoteSink, 0 = none;
        // previousSink was the old one). Moved: same member, new address (remoteSink unchanged). Named: it announces another
        // player name. Left: the member fell silent. Joined and Named carry the member's name.
        enum class Kind { Joined, Route, Moved, Named, Left } kind = Kind::Joined;
        size_t slot = 0;
        Endpoint peer;          // the member's address (Moved: the new one)
        Endpoint previous;      // Moved: the old address
        uint32_t remoteSink = 0;    // the member's sink for our stream (0 = not known or none)
        uint32_t previousSink = 0;  // Route: the sink before this change
        std::string name;           // Joined, Named: the member's player name
    };
    static constexpr size_t kMaxEventsPerAnnounce = 3;

    // One slot per entry of `localSinks` (our sink for the member in that slot; 0 = we do not receive in that slot, the
    // member still counts for sending). A member leaves after `timeoutMs` without an announce.
    LanDiscovery(uint32_t instance, std::string room, std::vector<uint32_t> localSinks, uint32_t periodMs = 1000,
                 uint32_t timeoutMs = 3000, std::string name = {});

    // The player name our announces carry from now on (cut to kLanMaxName; characters outside printable ASCII become '?')
    void setName(std::string name);
    // The IPv6 paths our announces carry from now on (those not announceable are left out, at most kLanMaxAddresses)
    void setAddresses(const std::vector<Endpoint>& addresses);
    const std::vector<Endpoint>& addresses() const noexcept { return addresses_; }
    const std::string& name() const noexcept { return name_; }

    // When an announce is due, writes it (with our routes) to `out` and returns its size (0 otherwise)
    size_t announceDue(uint64_t nowMs, uint8_t* out, size_t capacity);
    // Handles a received announce; writes up to kMaxEventsPerAnnounce events and returns how many
    size_t onAnnounce(const LanAnnounce& announce, const Endpoint& from, uint64_t nowMs, Event* events);
    // Releases one slot whose member fell silent (call until it returns false)
    bool expire(uint64_t nowMs, Event& event);

    uint32_t instance() const noexcept { return instance_; }
    const std::string& room() const noexcept { return room_; }
    size_t members() const noexcept;
    uint32_t remoteSink(size_t slot) const noexcept { return slots_[slot].remoteSink; }
    // Whether a member still in a slot sends us its stream at that address and sink: a member that restarted at the same
    // address can hold the route of the instance that is leaving
    bool routeInUse(const Endpoint& peer, uint32_t sink) const noexcept {
        for (const Slot& s : slots_) {
            if (s.used && s.peer == peer && s.remoteSink == sink) return true;
        }
        return false;
    }
    // Whether a member in a slot is at this address
    bool isMember(const Endpoint& peer) const noexcept {
        for (const Slot& s : slots_) {
            if (s.used && s.peer == peer) return true;
        }
        return false;
    }
    uint64_t announcesIgnored() const noexcept { return ignored_; }  // other rooms, our own echo, or no free slot

private:
    struct Slot {
        bool used = false;
        uint32_t instance = 0;
        Endpoint peer;
        uint64_t lastSeenMs = 0;
        uint32_t remoteSink = 0;
        std::string name;
    };

    uint32_t instance_;
    std::string room_;
    std::string name_;
    std::vector<Endpoint> addresses_;
    std::vector<uint32_t> localSinks_;
    std::vector<Slot> slots_;
    uint32_t periodMs_;
    uint32_t timeoutMs_;
    uint64_t nextAnnounceMs_ = 0;
    uint64_t ignored_ = 0;
};

}  // namespace jamzero::network
