#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

#include "jamzero/network/packet_transport.hpp"
#include "jamzero/network/sockets.hpp"

namespace jamzero::network {

// Real UDP socket behind the packet transport; BSD calls, so the same code runs on a host OS (Winsock through
// sockets.hpp) and on lwIP.
// Header only: the including translation unit brings the socket headers of its platform. Two sockets on the same port:
// IPv4 (which also broadcasts the room announces) and, when the system has it, IPv6 only (IPV6_V6ONLY: a dual-stack
// socket's IPv4 broadcast is not portable). A datagram goes out on the socket of its destination's family.
class UdpSocket final : public IPacketTransport {
public:
#ifdef ESP_PLATFORM
    // The P4 runs on RawUdp (dual-stack); its socket fallback stays as it was measured, IPv4 only
    static constexpr bool kIpv6ByDefault = false;
#else
    static constexpr bool kIpv6ByDefault = true;
#endif
    UdpSocket() = default;
    ~UdpSocket() override { close(); }

    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    // Binds 0.0.0.0:port (0 picks a free port) and, with ipv6, [::]:port on the same port (left closed when the system has
    // no IPv6 or the port is taken there); receive() waits at most the timeout given there (0 = do not wait)
    bool open(uint16_t port, std::string* error = nullptr, bool ipv6 = kIpv6ByDefault) {
        close();
        if (!startSockets()) return fail(error, "no sockets on this system");
        const SocketHandle fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
        if (fd == kNoSocket) return fail(error, "socket() failed");
        // Local-network discovery broadcasts its announces from this socket
        setSocketOption(fd, SOL_SOCKET, SO_BROADCAST, 1);
        prepare(fd);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(port);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            closeSocket(fd);
            return fail(error, "bind() failed on port " + std::to_string(port));
        }
        socklen_t len = sizeof(addr);
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0) port_ = ntohs(addr.sin_port);
        fd_.store(fd, std::memory_order_release);
        if (ipv6) openV6();
        return true;
    }

    void close() {
        const SocketHandle fd = fd_.exchange(kNoSocket, std::memory_order_acq_rel);
        if (fd != kNoSocket) closeSocket(fd);
        const SocketHandle fd6 = fd6_.exchange(kNoSocket, std::memory_order_acq_rel);
        if (fd6 != kNoSocket) closeSocket(fd6);
    }

    bool isOpen() const noexcept { return fd() != kNoSocket; }
    // The descriptor, for a receive loop that waits on it with others (poll); kNoSocket when closed
    SocketHandle fd() const noexcept { return fd_.load(std::memory_order_acquire); }
    // The IPv6 socket's descriptor; kNoSocket when closed or without IPv6
    SocketHandle fd6() const noexcept { return fd6_.load(std::memory_order_acquire); }
    bool hasIpv6() const noexcept { return fd6() != kNoSocket; }
    bool ready() const noexcept override { return isOpen(); }
    uint16_t port() const noexcept { return port_; }
    // What wake() calls on the audio thread (it must be real-time safe); nullptr: nothing
    void setWake(void (*fn)(void*), void* context) noexcept {
        wakeContext_ = context;
        wakeFn_.store(fn, std::memory_order_release);
    }
    void wake() noexcept override {
        if (auto* fn = wakeFn_.load(std::memory_order_acquire)) fn(wakeContext_);
    }

    // Waits up to timeoutMs for one datagram; returns its size, 0 on timeout or when closed. IPv4 first, then IPv6
    uint32_t receive(uint8_t* buffer, uint32_t capacity, Endpoint& from, uint32_t timeoutMs) noexcept {
        const SocketHandle fd = fd_.load(std::memory_order_acquire);
        if (fd == kNoSocket) return 0;
        const SocketHandle fd6 = fd6_.load(std::memory_order_acquire);
        if (fd6 == kNoSocket) return receiveOn(fd, buffer, capacity, from, timeoutMs);
        if (const uint32_t n = receiveOn(fd, buffer, capacity, from, 0)) return n;
        if (const uint32_t n = receiveOn(fd6, buffer, capacity, from, 0)) return n;
        if (timeoutMs == 0) return 0;
        pollfd fds[2] = {{fd, POLLIN, 0}, {fd6, POLLIN, 0}};
        if (pollSockets(fds, 2, static_cast<int>(timeoutMs)) <= 0) return 0;
        if (const uint32_t n = receiveOn(fd, buffer, capacity, from, 0)) return n;
        return receiveOn(fd6, buffer, capacity, from, 0);
    }

    void sendPacket(const uint8_t* data, uint32_t size, const Endpoint& to) noexcept override {
        const SocketHandle fd = fd_.load(std::memory_order_acquire);
        if (fd == kNoSocket) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        sockaddr_storage dst{};
        socklen_t dstLen = 0;
        SocketHandle out = fd;
        if (to.isV6()) {
            out = fd6_.load(std::memory_order_acquire);
            if (out == kNoSocket) {
                dropped_.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            auto* d6 = reinterpret_cast<sockaddr_in6*>(&dst);
            d6->sin6_family = AF_INET6;
            std::memcpy(&d6->sin6_addr, to.ip6.data(), 16);
            d6->sin6_port = htons(to.port);
            dstLen = sizeof(sockaddr_in6);
        } else {
            auto* d4 = reinterpret_cast<sockaddr_in*>(&dst);
            d4->sin_family = AF_INET;
            d4->sin_addr.s_addr = htonl(to.ipv4);
            d4->sin_port = htons(to.port);
            dstLen = sizeof(sockaddr_in);
        }
        const auto t0 = std::chrono::steady_clock::now();
        const auto n = ::sendto(out, reinterpret_cast<const char*>(data), size, 0, reinterpret_cast<sockaddr*>(&dst), dstLen);
        sendNs_.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()),
                          std::memory_order_relaxed);
        (n == static_cast<std::ptrdiff_t>(size) ? sent_ : dropped_).fetch_add(1, std::memory_order_relaxed);
    }

    uint64_t sent() const noexcept { return sent_.load(std::memory_order_relaxed); }
    // Time spent in sendto since the socket was made (steady clock)
    uint64_t sendNs() const noexcept { return sendNs_.load(std::memory_order_relaxed); }
    uint64_t received() const noexcept { return received_.load(std::memory_order_relaxed); }
    // Datagrams that could not be sent (socket closed or the stack refused them)
    uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

private:
    // The IPv6 socket on port_; stays closed on failure (IPv4 only)
    void openV6() {
        const SocketHandle fd = ::socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
        if (fd == kNoSocket) return;
        setSocketOption(fd, IPPROTO_IPV6, IPV6_V6ONLY, 1);
        prepare(fd);
        sockaddr_in6 addr{};
        addr.sin6_family = AF_INET6;
        addr.sin6_addr = in6addr_any;
        addr.sin6_port = htons(port_);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            closeSocket(fd);
            return;
        }
        fd6_.store(fd, std::memory_order_release);
    }

    // Windows: never blocks in a call (no MSG_DONTWAIT there; receive() polls instead) and reports no earlier send's error
    static void prepare(SocketHandle fd) noexcept {
#if defined(_WIN32)
        setNonBlocking(fd);
#endif
        ignoreUdpResets(fd);
    }

    // One datagram from fd; an IPv4-mapped IPv6 source is given as IPv4
    uint32_t receiveOn(SocketHandle fd, uint8_t* buffer, uint32_t capacity, Endpoint& from, uint32_t timeoutMs) noexcept {
        int flags = 0;
#if defined(_WIN32)
        pollfd p{fd, POLLIN, 0};
        if (timeoutMs > 0 && pollSockets(&p, 1, static_cast<int>(timeoutMs)) <= 0) return 0;
#else
        if (timeoutMs == 0) {
            flags = MSG_DONTWAIT;
        } else if (timeoutMs != lastTimeoutMs_) {
            timeval tv{};
            tv.tv_sec = static_cast<decltype(tv.tv_sec)>(timeoutMs / 1000);
            tv.tv_usec = static_cast<decltype(tv.tv_usec)>((timeoutMs % 1000) * 1000);
            setSocketOption(fd, SOL_SOCKET, SO_RCVTIMEO, tv);
            lastTimeoutMs_ = timeoutMs;
        }
#endif
        sockaddr_storage src{};
        socklen_t len = sizeof(src);
        const auto n = ::recvfrom(fd, reinterpret_cast<char*>(buffer), capacity, flags, reinterpret_cast<sockaddr*>(&src), &len);
        if (n <= 0) return 0;
        if (!toEndpoint(src, from)) return 0;
        received_.fetch_add(1, std::memory_order_relaxed);
        return static_cast<uint32_t>(n);
    }

public:
    // A socket address as an Endpoint (IPv4-mapped IPv6 as IPv4); false for another family
    static bool toEndpoint(const sockaddr_storage& src, Endpoint& out) noexcept {
        if (src.ss_family == AF_INET) {
            const auto& in = reinterpret_cast<const sockaddr_in&>(src);
            out = Endpoint{ntohl(in.sin_addr.s_addr), ntohs(in.sin_port)};
            return true;
        }
        if (src.ss_family == AF_INET6) {
            const auto& in6 = reinterpret_cast<const sockaddr_in6&>(src);
            const auto* b = reinterpret_cast<const uint8_t*>(&in6.sin6_addr);
            static constexpr uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
            if (std::memcmp(b, kMapped, 12) == 0) {
                out = Endpoint{(uint32_t(b[12]) << 24) | (uint32_t(b[13]) << 16) | (uint32_t(b[14]) << 8) | b[15], ntohs(in6.sin6_port)};
            } else {
                out = Endpoint::fromV6(b, ntohs(in6.sin6_port));
            }
            return true;
        }
        return false;
    }

private:
    static bool fail(std::string* error, std::string message) {
        if (error) *error = std::move(message);
        return false;
    }

    std::atomic<SocketHandle> fd_{kNoSocket};
    std::atomic<SocketHandle> fd6_{kNoSocket};
    std::atomic<void (*)(void*)> wakeFn_{nullptr};
    void* wakeContext_ = nullptr;
    uint16_t port_ = 0;
#if !defined(_WIN32)
    uint32_t lastTimeoutMs_ = 0xFFFFFFFFu;  // receive thread only
#endif
    std::atomic<uint64_t> sent_{0};
    std::atomic<uint64_t> sendNs_{0};
    std::atomic<uint64_t> received_{0};
    std::atomic<uint64_t> dropped_{0};
};

}  // namespace jamzero::network
