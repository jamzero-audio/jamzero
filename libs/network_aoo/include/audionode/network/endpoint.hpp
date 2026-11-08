#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <tuple>

namespace audionode::network {

// IPv4 transport endpoint; the same type is used by simulated and real UDP transports
struct Endpoint {
    uint32_t ipv4 = 0;  // host byte order
    uint16_t port = 0;

    static Endpoint make(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port) {
        return Endpoint{(uint32_t(a) << 24) | (uint32_t(b) << 16) | (uint32_t(c) << 8) | d, port};
    }

    std::string toString() const {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u:%u", static_cast<unsigned>((ipv4 >> 24) & 0xFF),
                      static_cast<unsigned>((ipv4 >> 16) & 0xFF), static_cast<unsigned>((ipv4 >> 8) & 0xFF),
                      static_cast<unsigned>(ipv4 & 0xFF), static_cast<unsigned>(port));
        return buf;
    }

    friend bool operator==(const Endpoint& a, const Endpoint& b) { return a.ipv4 == b.ipv4 && a.port == b.port; }
    friend bool operator!=(const Endpoint& a, const Endpoint& b) { return !(a == b); }
    friend bool operator<(const Endpoint& a, const Endpoint& b) {
        return std::tie(a.ipv4, a.port) < std::tie(b.ipv4, b.port);
    }
};

}  // namespace audionode::network
