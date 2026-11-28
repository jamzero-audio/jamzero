#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "jamzero/network/endpoint.hpp"

namespace jamzero::network {

// Rooms on the local network, without a server. Every node broadcasts a short announce: its room, a random instance id and,
// for each member it holds a receive slot for, the sink it reserved for that member. A node hearing another instance of its
// room gives it a free slot (its sink is then listed in our announces); once the other's announce lists a sink for us, our
// stream goes there. A member silent for the timeout leaves and its slot is freed. A node with no free slot ignores the
// newcomer entirely (it neither hears nor sends to it), so both sides stay consistent. Nothing here touches a socket.

// Announce datagram (version 2): "JZLAN" | version | instance (u32 BE) | room length (u8) | room id (1..32 bytes, [a-z0-9_-])
// | route count (u8, at most kLanMaxRoutes) | per route: member instance (u32 BE), sink reserved for it (u16 BE, not 0)
constexpr uint8_t kLanAnnounceVersion = 2;
constexpr size_t kLanMaxRoutes = 8;
constexpr size_t kLanAnnounceMaxBytes = 5 + 1 + 4 + 1 + 32 + 1 + kLanMaxRoutes * 6;

struct LanAnnounce {
    struct Route {
        uint32_t instance = 0;  // a member of the room
        uint32_t sink = 0;      // the announcer's sink for that member's stream
    };
    uint32_t instance = 0;
    std::string room;
    std::vector<Route> routes;
};

// True when the datagram starts with the announce magic (it is then never handed to AoO)
bool isLanAnnounce(const uint8_t* data, uint32_t size) noexcept;
// Writes the announce; returns its size, 0 if the room id or a route is invalid, or the buffer too small
size_t encodeLanAnnounce(const LanAnnounce& announce, uint8_t* out, size_t capacity);
// Validates and reads an announce; false for anything malformed (version, lengths, characters, sink 0, too many routes)
bool decodeLanAnnounce(const uint8_t* data, uint32_t size, LanAnnounce& out);

class LanDiscovery {
public:
    struct Event {
        // Joined: a member took a slot (we can hear it). Route: the sink it reserved for us changed (remoteSink, 0 = none;
        // previousSink was the old one). Moved: same member, new address (remoteSink unchanged). Left: the member fell silent.
        enum class Kind { Joined, Route, Moved, Left } kind = Kind::Joined;
        size_t slot = 0;
        Endpoint peer;          // the member's address (Moved: the new one)
        Endpoint previous;      // Moved: the old address
        uint32_t remoteSink = 0;    // the member's sink for our stream (0 = not known or none)
        uint32_t previousSink = 0;  // Route: the sink before this change
    };
    static constexpr size_t kMaxEventsPerAnnounce = 3;

    // One slot per entry of `localSinks` (our sink for the member in that slot; 0 = we do not receive in that slot, the
    // member still counts for sending). A member leaves after `timeoutMs` without an announce.
    LanDiscovery(uint32_t instance, std::string room, std::vector<uint32_t> localSinks, uint32_t periodMs = 1000,
                 uint32_t timeoutMs = 3000);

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
    uint64_t announcesIgnored() const noexcept { return ignored_; }  // other rooms, our own echo, or no free slot

private:
    struct Slot {
        bool used = false;
        uint32_t instance = 0;
        Endpoint peer;
        uint64_t lastSeenMs = 0;
        uint32_t remoteSink = 0;
    };

    uint32_t instance_;
    std::string room_;
    std::vector<uint32_t> localSinks_;
    std::vector<Slot> slots_;
    uint32_t periodMs_;
    uint32_t timeoutMs_;
    uint64_t nextAnnounceMs_ = 0;
    uint64_t ignored_ = 0;
};

}  // namespace jamzero::network
