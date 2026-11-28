#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "jamzero/network/endpoint.hpp"

namespace jamzero::network {

// Presence of the nodes of one room on the local network, without a server: every node broadcasts a short announce
// (room id and a random instance id) and fills fixed peer slots with the other instances it hears; a slot is released
// when its node falls silent. The node runs it on its network thread; nothing here touches a socket.

// Announce datagram: "JZLAN" | version (1) | instance (u32, big endian) | room length (u8) | room id (1..32 bytes, [a-z0-9_-])
constexpr size_t kLanAnnounceMaxBytes = 5 + 1 + 4 + 1 + 32;
constexpr uint8_t kLanAnnounceVersion = 1;

struct LanAnnounce {
    uint32_t instance = 0;
    std::string room;
};

// True when the datagram starts with the announce magic (it is then never handed to AoO)
bool isLanAnnounce(const uint8_t* data, uint32_t size) noexcept;
// Writes the announce; returns its size, 0 if the room id is invalid or the buffer too small
size_t encodeLanAnnounce(const LanAnnounce& announce, uint8_t* out, size_t capacity);
// Validates and reads an announce; false for anything malformed (wrong version, length, characters)
bool decodeLanAnnounce(const uint8_t* data, uint32_t size, LanAnnounce& out);

class LanDiscovery {
public:
    struct Event {
        enum class Kind { Joined, Moved, Left } kind = Kind::Joined;
        size_t slot = 0;
        Endpoint peer;      // the member's address (for Moved: the new one)
        Endpoint previous;  // Moved only: the address to stop sending to
    };

    // `slots` peer slots; an instance is a member once heard, and leaves after `timeoutMs` without an announce
    LanDiscovery(uint32_t instance, std::string room, size_t slots, uint32_t periodMs = 1000, uint32_t timeoutMs = 3000);

    // When an announce is due, writes it to `out` and returns its size (0 otherwise)
    size_t announceDue(uint64_t nowMs, uint8_t* out, size_t capacity);
    // Handles a received announce; a new member of this room taking a free slot gives a Joined event
    bool onAnnounce(const LanAnnounce& announce, const Endpoint& from, uint64_t nowMs, Event& event);
    // Releases one slot whose member fell silent (call until it returns false)
    bool expire(uint64_t nowMs, Event& event);

    uint32_t instance() const noexcept { return instance_; }
    const std::string& room() const noexcept { return room_; }
    size_t members() const noexcept;
    uint64_t announcesIgnored() const noexcept { return ignored_; }  // other rooms, our own echo, or no free slot

private:
    struct Slot {
        bool used = false;
        uint32_t instance = 0;
        Endpoint peer;
        uint64_t lastSeenMs = 0;
    };

    uint32_t instance_;
    std::string room_;
    std::vector<Slot> slots_;
    uint32_t periodMs_;
    uint32_t timeoutMs_;
    uint64_t nextAnnounceMs_ = 0;
    uint64_t ignored_ = 0;
};

}  // namespace jamzero::network
