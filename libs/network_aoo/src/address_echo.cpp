#include "jamzero/network/address_echo.hpp"

#include <cstring>

#include "jamzero/network/sockets.hpp"
#if !defined(_WIN32)
#include <netdb.h>
#endif

namespace jamzero::network {

bool parseAddressEcho(const std::string& reply, Endpoint& out) {
    static const std::string kPrefix = "JZADDR 1 ";
    if (reply.size() < kPrefix.size() + 3 || reply.size() > 80 || reply.compare(0, kPrefix.size(), kPrefix) != 0 ||
        reply.back() != '\n') {
        return false;
    }
    const std::string text = reply.substr(kPrefix.size(), reply.size() - kPrefix.size() - 1);
    Endpoint e;
    if (!Endpoint::parse(text.c_str(), 0, e)) return false;
    out = e;
    return true;
}

bool queryPublicIpv6(const std::string& host, uint16_t port, int timeoutMs, Endpoint& out, std::string* error) {
    const auto fail = [&](const char* what) {
        if (error) *error = what;
        return false;
    };
    if (!startSockets()) return fail("no sockets on this system");
    addrinfo hints{};
    hints.ai_family = AF_INET6;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    const std::string service = std::to_string(port);
    if (::getaddrinfo(host.c_str(), service.c_str(), &hints, &found) != 0 || found == nullptr) return fail("no IPv6 address for the host");
    sockaddr_in6 to{};
    std::memcpy(&to, found->ai_addr, sizeof(to) < found->ai_addrlen ? sizeof(to) : found->ai_addrlen);
    ::freeaddrinfo(found);

    const SocketHandle fd = ::socket(AF_INET6, SOCK_STREAM, 0);
    if (fd == kNoSocket) return fail("no IPv6 socket");
    setNonBlocking(fd);
    bool ok = false;
    std::string reply;
    do {
        if (::connect(fd, reinterpret_cast<sockaddr*>(&to), sizeof(to)) != 0 && !errorIsConnecting(lastSocketError())) {
            fail("no IPv6 route to the host");
            break;
        }
        pollfd p{fd, POLLOUT, 0};
        if (pollSockets(&p, 1, timeoutMs) != 1) {
            fail("IPv6 connect timed out");
            break;
        }
        if (pendingSocketError(fd) != 0) {
            fail("IPv6 connect refused");
            break;
        }
        // Read until the server closes (a few dozen bytes)
        for (;;) {
            p = {fd, POLLIN, 0};
            if (pollSockets(&p, 1, timeoutMs) != 1) break;
            char buf[96];
            const auto n = receiveBytes(fd, buf, sizeof(buf));
            if (n <= 0) break;
            reply.append(buf, static_cast<size_t>(n));
            if (reply.size() > 80) break;
        }
        Endpoint e;
        if (!parseAddressEcho(reply, e) || !e.isV6()) {
            fail("no address echo answer");
            break;
        }
        out = e;
        ok = true;
    } while (false);
    closeSocket(fd);
    return ok;
}

}  // namespace jamzero::network
