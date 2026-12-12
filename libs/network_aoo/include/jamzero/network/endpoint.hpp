#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <tuple>

namespace jamzero::network {

// Transport endpoint, IPv4 or IPv6; the same type is used by simulated and real UDP transports. An IPv4 endpoint keeps its
// address in `ipv4` (and `Endpoint{address, port}` still makes one); an IPv6 endpoint has `v6` set and its address in `ip6`
struct Endpoint {
    uint32_t ipv4 = 0;  // host byte order (IPv4 only)
    uint16_t port = 0;
    bool v6 = false;
    std::array<uint8_t, 16> ip6{};  // network byte order (IPv6 only)

    static Endpoint make(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port) {
        return Endpoint{(uint32_t(a) << 24) | (uint32_t(b) << 16) | (uint32_t(c) << 8) | d, port};
    }
    static Endpoint fromV6(const uint8_t bytes[16], uint16_t port) {
        Endpoint e;
        e.port = port;
        e.v6 = true;
        for (int i = 0; i < 16; ++i) e.ip6[i] = bytes[i];
        return e;
    }

    bool isV4() const noexcept { return !v6; }
    bool isV6() const noexcept { return v6; }

    // "a.b.c.d:port", or "[x:x::x]:port" (RFC 5952: lower case, the longest run of two or more zero groups as "::")
    std::string toString() const {
        char buf[64];
        if (!v6) {
            std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u:%u", static_cast<unsigned>((ipv4 >> 24) & 0xFF),
                          static_cast<unsigned>((ipv4 >> 16) & 0xFF), static_cast<unsigned>((ipv4 >> 8) & 0xFF),
                          static_cast<unsigned>(ipv4 & 0xFF), static_cast<unsigned>(port));
            return buf;
        }
        unsigned g[8];
        for (int i = 0; i < 8; ++i) g[i] = (unsigned(ip6[2 * i]) << 8) | ip6[2 * i + 1];
        int bestAt = -1, bestLen = 1;
        for (int i = 0; i < 8;) {
            if (g[i] != 0) {
                ++i;
                continue;
            }
            int j = i;
            while (j < 8 && g[j] == 0) ++j;
            if (j - i > bestLen) {
                bestAt = i;
                bestLen = j - i;
            }
            i = j;
        }
        std::string s = "[";
        for (int i = 0; i < 8; ++i) {
            if (i == bestAt) {
                s += "::";
                i += bestLen - 1;
                continue;
            }
            if (i > 0 && i != bestAt + bestLen) s += ':';
            std::snprintf(buf, sizeof(buf), "%x", g[i]);
            s += buf;
        }
        std::snprintf(buf, sizeof(buf), "]:%u", static_cast<unsigned>(port));
        return s + buf;
    }

    friend bool operator==(const Endpoint& a, const Endpoint& b) {
        if (a.v6 != b.v6 || a.port != b.port) return false;
        return a.v6 ? a.ip6 == b.ip6 : a.ipv4 == b.ipv4;
    }
    friend bool operator!=(const Endpoint& a, const Endpoint& b) { return !(a == b); }
    // IPv4 endpoints first, then IPv6; by address, then port
    friend bool operator<(const Endpoint& a, const Endpoint& b) {
        if (a.v6 != b.v6) return !a.v6;
        if (a.v6) return std::tie(a.ip6, a.port) < std::tie(b.ip6, b.port);
        return std::tie(a.ipv4, a.port) < std::tie(b.ipv4, b.port);
    }
};

}  // namespace jamzero::network
