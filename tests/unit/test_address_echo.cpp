#include <doctest.h>

#include <chrono>
#include <string>
#include <thread>

#include "jamzero/network/address_echo.hpp"
#include "jamzero/network/sockets.hpp"

using namespace jamzero;
using network::Endpoint;

TEST_CASE("Address echo replies are read strictly") {
    Endpoint e;
    REQUIRE(network::parseAddressEcho("JZADDR 1 2001:861:5871:3a80:8678:48ff:fe9c:5d1b\n", e));
    CHECK(e.isV6());
    CHECK(e.addressString() == "2001:861:5871:3a80:8678:48ff:fe9c:5d1b");
    CHECK(e.port == 0);
    REQUIRE(network::parseAddressEcho("JZADDR 1 90.93.196.197\n", e));
    CHECK(e == Endpoint::make(90, 93, 196, 197, 0));
    const Endpoint before = e;
    for (const char* bad : {"", "JZADDR 1 ::1", "JZADDR 2 ::1\n", "JZADDR 1 nonsense\n", "HTTP/1.1 400 Bad Request\r\n", "JZADDR 1 \n"}) {
        CHECK_MESSAGE(!network::parseAddressEcho(bad, e), bad);
        CHECK(e == before);
    }
}

TEST_CASE("queryPublicIpv6 asks an echo over IPv6 and gives up on a silent or missing one") {
    REQUIRE(network::startSockets());
    const network::SocketHandle fd = ::socket(AF_INET6, SOCK_STREAM, 0);
    REQUIRE(fd != network::kNoSocket);
    sockaddr_in6 a{};
    a.sin6_family = AF_INET6;
    a.sin6_addr = in6addr_loopback;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        MESSAGE("no IPv6 loopback: skipped");
        network::closeSocket(fd);
        return;
    }
    REQUIRE(::listen(fd, 4) == 0);
    socklen_t len = sizeof(a);
    REQUIRE(::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len) == 0);
    const uint16_t port = ntohs(a.sin6_port);
    std::thread server([fd] {
        for (int i = 0; i < 2; ++i) {
            const network::SocketHandle c = ::accept(fd, nullptr, nullptr);
            if (c == network::kNoSocket) return;
            if (i == 0) {
                const std::string r = "JZADDR 1 2001:db8::77\n";
                (void)network::sendBytes(c, r.data(), r.size());
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(600));  // says nothing
            }
            network::closeSocket(c);
        }
    });
    Endpoint e;
    std::string why;
    REQUIRE_MESSAGE(network::queryPublicIpv6("::1", port, 1000, e, &why), why);
    CHECK(e.addressString() == "2001:db8::77");
    CHECK_FALSE(network::queryPublicIpv6("::1", port, 300, e, &why));
    server.join();
    network::closeSocket(fd);
    CHECK_FALSE(network::queryPublicIpv6("::1", port, 300, e, &why));  // nobody listens any more
    CHECK_FALSE(network::queryPublicIpv6("127.0.0.1", port, 300, e, &why));  // an IPv4 host has no IPv6 address
}
