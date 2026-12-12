#pragma once

#include <cstdint>
#include <string>

#include "jamzero/network/endpoint.hpp"

namespace jamzero::network {

// The room server's address echo (jamzero-relay, TCP port 7079): a connection is answered "JZADDR 1 <address>\n", the IP
// address the server saw it from, and closed. Over IPv6 it gives a node its public IPv6 address (what a NAT66 rewrites it
// to, the one a peer's firewall must see traffic to before it lets that peer's datagrams in).
constexpr uint16_t kAddressEchoPort = 7079;

// The address in an echo reply (port 0); false if malformed
bool parseAddressEcho(const std::string& reply, Endpoint& out);

// Blocking (DNS, TCP connect and read, at most timeoutMs each): our public IPv6 address as `host` sees it over IPv6 (port
// 0); false without IPv6, an AAAA record or an answer. Never on the audio or network thread
bool queryPublicIpv6(const std::string& host, uint16_t port, int timeoutMs, Endpoint& out, std::string* error = nullptr);

}  // namespace jamzero::network
