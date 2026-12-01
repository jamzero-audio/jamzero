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
};

}  // namespace jamzero::network
