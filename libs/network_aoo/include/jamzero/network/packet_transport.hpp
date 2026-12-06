#pragma once

#include <cstdint>

#include "jamzero/network/endpoint.hpp"

namespace jamzero::network {

// Socket boundary: UDP sockets on the device, a simulated network in the deterministic simulator.
// Incoming packets are pushed into AooSession::onPacket by the transport implementation.
class IPacketTransport {
public:
    virtual ~IPacketTransport() = default;

    // Sends one datagram; called from the network thread only
    virtual void sendPacket(const uint8_t* data, uint32_t size, const Endpoint& to) noexcept = 0;
    // Whether the transport can be used (a socket opened once the network is up); clients of other sockets wait for it
    virtual bool ready() const noexcept { return true; }
    // Audio thread, after it took its received blocks and after it queued its blocks to send: the network thread may run
    // now (real-time safe; a transport whose network thread polls does nothing)
    virtual void wake() noexcept {}
    // Network thread: the datagrams sent between the two may leave together, once both calls are made (an encrypted room
    // seals datagrams that differ in a few bytes once for all their recipients); without them each one leaves at once
    virtual void beginBatch() noexcept {}
    virtual void endBatch() noexcept {}
};

}  // namespace jamzero::network
