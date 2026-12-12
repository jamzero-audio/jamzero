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

    // The address alone: "a.b.c.d" or "x:x::x"
    std::string addressString() const {
        const std::string s = toString();
        if (!v6) return s.substr(0, s.rfind(':'));
        return s.substr(1, s.rfind(']') - 1);
    }

    // Parses "a.b.c.d" or an IPv6 address ("x:x::x", optionally in brackets, a trailing dotted IPv4 allowed, a "%zone"
    // dropped); an IPv4-mapped address (::ffff:a.b.c.d) gives an IPv4 endpoint. False (out untouched) if malformed
    static bool parse(const char* text, uint16_t port, Endpoint& out) {
        if (!text) return false;
        std::string t(text);
        if (!t.empty() && t.front() == '[') {
            if (t.back() != ']') return false;
            t = t.substr(1, t.size() - 2);
        }
        const auto zone = t.find('%');
        if (zone != std::string::npos) t.resize(zone);
        uint32_t v4 = 0;
        if (t.find(':') == std::string::npos) {
            if (!parseV4(t, v4)) return false;
            out = Endpoint{v4, port};
            return true;
        }
        uint8_t b[16] = {};
        if (!parseV6(t, b)) return false;
        static constexpr uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
        bool mapped = true;
        for (int i = 0; i < 12; ++i) mapped &= b[i] == kMapped[i];
        out = mapped ? Endpoint{(uint32_t(b[12]) << 24) | (uint32_t(b[13]) << 16) | (uint32_t(b[14]) << 8) | b[15], port}
                     : fromV6(b, port);
        return true;
    }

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

private:
    static bool parseV4(const std::string& t, uint32_t& out) {
        uint32_t value = 0;
        int parts = 0, digits = 0;
        uint32_t part = 0;
        for (size_t i = 0; i <= t.size(); ++i) {
            if (i == t.size() || t[i] == '.') {
                if (digits == 0 || part > 255) return false;
                value = (value << 8) | part;
                ++parts;
                part = 0;
                digits = 0;
                continue;
            }
            if (t[i] < '0' || t[i] > '9' || ++digits > 3) return false;
            part = part * 10 + uint32_t(t[i] - '0');
        }
        if (parts != 4) return false;
        out = value;
        return true;
    }

    static int hexDigit(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    static bool parseV6(const std::string& t, uint8_t out[16]) {
        uint16_t head[8] = {}, tail[8] = {};
        int nHead = 0, nTail = 0;
        bool gap = false;
        size_t i = 0;
        if (t.compare(0, 2, "::") == 0) {
            gap = true;
            i = 2;
        } else if (!t.empty() && t[0] == ':') {
            return false;
        }
        while (i < t.size()) {
            // A trailing dotted IPv4 takes two groups
            const size_t colon = t.find(':', i);
            const std::string piece = t.substr(i, colon == std::string::npos ? std::string::npos : colon - i);
            if (colon == std::string::npos && piece.find('.') != std::string::npos) {
                uint32_t v4 = 0;
                if (!parseV4(piece, v4)) return false;
                uint16_t* dst = gap ? tail : head;
                int& n = gap ? nTail : nHead;
                if (n + 2 > 8) return false;
                dst[n++] = uint16_t(v4 >> 16);
                dst[n++] = uint16_t(v4 & 0xFFFF);
                i = t.size();
                break;
            }
            if (piece.empty() || piece.size() > 4) return false;
            uint32_t g = 0;
            for (char c : piece) {
                const int h = hexDigit(c);
                if (h < 0) return false;
                g = (g << 4) | uint32_t(h);
            }
            uint16_t* dst = gap ? tail : head;
            int& n = gap ? nTail : nHead;
            if (n >= 8) return false;
            dst[n++] = uint16_t(g);
            if (colon == std::string::npos) {
                i = t.size();
                break;
            }
            i = colon + 1;
            if (i < t.size() && t[i] == ':') {
                if (gap) return false;  // a second "::"
                gap = true;
                ++i;
            } else if (i == t.size()) {
                return false;  // a trailing single ':'
            }
        }
        if (gap ? nHead + nTail > 7 : nHead != 8) return false;
        uint16_t g[8] = {};
        for (int k = 0; k < nHead; ++k) g[k] = head[k];
        for (int k = 0; k < nTail; ++k) g[8 - nTail + k] = tail[k];
        for (int k = 0; k < 8; ++k) {
            out[2 * k] = uint8_t(g[k] >> 8);
            out[2 * k + 1] = uint8_t(g[k] & 0xFF);
        }
        return true;
    }

public:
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
