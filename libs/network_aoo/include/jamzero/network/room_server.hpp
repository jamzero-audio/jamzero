#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "jamzero/network/endpoint.hpp"
#include "jamzero/network/packet_transport.hpp"

namespace jamzero::network {

// Where a room meets over the Internet: an AoO server that only does discovery and NAT traversal (jamzero-relay)
struct RoomServerConfig {
    std::string host;          // e.g. relay.jamzero.audio
    uint16_t port = 7078;      // TCP and UDP
    std::string room;          // the AoO group: the room id (its code in lower case)
    std::string user;          // our name in the group; unique per node (the player name travels in the room announces)
    uint16_t localPort = 0;    // the UDP port of the node's socket, which the client shares
    double retrySeconds = 5.0; // after a failed connection or a lost server
    uint16_t echoPort = 7079;  // the server's address echo (kAddressEchoPort): our public IPv6 address; 0: not asked
};

struct RoomServerStatus {
    enum class State : uint8_t { Off, Connecting, Joined, Failed };
    State state = State::Off;
    uint32_t members = 0;      // other members reached directly (hole punched)
    uint32_t unreachable = 0;  // members whose handshake timed out (their router or ours blocks hole punching)
    uint32_t attempts = 0;     // connections tried
    uint64_t peerIn = 0;       // datagrams from other members (handshakes, pings)
    uint64_t serverIn = 0;     // datagrams from the server (address query, pings)
    uint64_t sent = 0;         // datagrams the client sent (to the server and the members)
    std::string localAddress;  // the node's address when the client connected ("" = not known)
    std::string publicIpv6;    // our IPv6 address as the server's address echo saw it ("" = none: no IPv6, or not asked)
    std::string lastError;
};

const char* roomServerStateName(RoomServerStatus::State state) noexcept;

// Splits "host:port" (port optional: 7078); false on an empty host or a bad port
bool parseRoomServer(const std::string& text, std::string& host, uint16_t& port);

// Called on the thread that is about to start the client's own thread (a platform sets its stack and core there)
void setRoomServerThreadHook(void (*hook)());
// Gives the node's own IPv4 address ("a.b.c.d", empty: unknown), read once a second: when it changes (a board on a
// fallback 169.254 address that then gets a lease) the client connects again, since the members were told the old one
void setRoomServerLocalAddress(std::string (*address)());

// A node's client of the room server: AoO's client on the node's own UDP socket, so the paths it opens through the routers
// (hole punching) are the ones the audio and the room announces then take. It joins the AoO group of the room and lists the
// members it reached; the node sends them its room announces directly (see LanDiscovery), and everything else (slots, sinks,
// names) is the same as on a local network. The audio never goes through the server.
//
// Threads: its own thread connects (DNS, TCP), joins and retries; handlePacket(), pump() and members() run on the node's
// network thread; status() anywhere. The destructor does not wait for a connection in progress: the thread ends by itself.
class RoomServerClient {
public:
    RoomServerClient(const RoomServerConfig& config, IPacketTransport& transport);
    ~RoomServerClient();

    RoomServerClient(const RoomServerClient&) = delete;
    RoomServerClient& operator=(const RoomServerClient&) = delete;

    // False when this build has no AoO client (JAMZERO_AOO_NET off): the node then only meets on its local network
    static bool available() noexcept;

    bool start(std::string* error = nullptr);
    // Leaves the server (any thread); the client's thread ends by itself
    void stop();

    // --- Network thread ---
    // True when the datagram is for the client (server and peer messages), which takes it; false for the node's streams
    bool handlePacket(const uint8_t* data, uint32_t size, const Endpoint& from);
    // Lets the client send its pending messages (server queries, peer handshakes and pings); nowSeconds on any steady clock
    void pump(double nowSeconds);
    // Copies up to `max` members reached directly; returns how many
    size_t members(Endpoint* out, size_t max) const;
    // Our public IPv6 address (port 0) from the server's address echo, asked every 5 minutes while connected (30 s after a
    // failure); false while none is known. Any thread
    bool publicIpv6(Endpoint& out) const;

    RoomServerStatus status() const;

    struct Impl;

private:
    std::shared_ptr<Impl> impl_;
};

}  // namespace jamzero::network
