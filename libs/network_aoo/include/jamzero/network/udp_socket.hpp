#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

#include "jamzero/network/packet_transport.hpp"

namespace jamzero::network {

// Real UDP socket behind the packet transport; plain BSD calls, so the same code runs on a host OS and on lwIP.
// Header only: the including translation unit brings the socket headers of its platform.
class UdpSocket final : public IPacketTransport {
public:
    UdpSocket() = default;
    ~UdpSocket() override { close(); }

    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    // Binds 0.0.0.0:port (0 picks a free port); receive() waits at most the timeout given there (0 = do not wait)
    bool open(uint16_t port, std::string* error = nullptr) {
        close();
        const int fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
        if (fd < 0) return fail(error, "socket() failed");
        // Local-network discovery broadcasts its announces from this socket
        const int on = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(port);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            ::close(fd);
            return fail(error, "bind() failed on port " + std::to_string(port));
        }
        socklen_t len = sizeof(addr);
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0) port_ = ntohs(addr.sin_port);
        fd_.store(fd, std::memory_order_release);
        return true;
    }

    void close() {
        const int fd = fd_.exchange(-1, std::memory_order_acq_rel);
        if (fd >= 0) ::close(fd);
    }

    bool isOpen() const noexcept { return fd_.load(std::memory_order_acquire) >= 0; }
    // The descriptor, for a receive loop that waits on it with others (poll); -1 when closed
    int fd() const noexcept { return fd_.load(std::memory_order_acquire); }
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

    // Waits up to timeoutMs for one datagram; returns its size, 0 on timeout or when closed
    uint32_t receive(uint8_t* buffer, uint32_t capacity, Endpoint& from, uint32_t timeoutMs) noexcept {
        const int fd = fd_.load(std::memory_order_acquire);
        if (fd < 0) return 0;
        int flags = 0;
        if (timeoutMs == 0) {
            flags = MSG_DONTWAIT;
        } else if (timeoutMs != lastTimeoutMs_) {
            timeval tv{};
            tv.tv_sec = static_cast<decltype(tv.tv_sec)>(timeoutMs / 1000);
            tv.tv_usec = static_cast<decltype(tv.tv_usec)>((timeoutMs % 1000) * 1000);
            ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            lastTimeoutMs_ = timeoutMs;
        }
        sockaddr_in src{};
        socklen_t len = sizeof(src);
        const auto n = ::recvfrom(fd, buffer, capacity, flags, reinterpret_cast<sockaddr*>(&src), &len);
        if (n <= 0) return 0;
        from.ipv4 = ntohl(src.sin_addr.s_addr);
        from.port = ntohs(src.sin_port);
        received_.fetch_add(1, std::memory_order_relaxed);
        return static_cast<uint32_t>(n);
    }

    void sendPacket(const uint8_t* data, uint32_t size, const Endpoint& to) noexcept override {
        const int fd = fd_.load(std::memory_order_acquire);
        if (fd < 0) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_addr.s_addr = htonl(to.ipv4);
        dst.sin_port = htons(to.port);
        const auto t0 = std::chrono::steady_clock::now();
        const auto n = ::sendto(fd, data, size, 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
        sendNs_.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()),
                          std::memory_order_relaxed);
        (n == static_cast<ssize_t>(size) ? sent_ : dropped_).fetch_add(1, std::memory_order_relaxed);
    }

    uint64_t sent() const noexcept { return sent_.load(std::memory_order_relaxed); }
    // Time spent in sendto since the socket was made (steady clock)
    uint64_t sendNs() const noexcept { return sendNs_.load(std::memory_order_relaxed); }
    uint64_t received() const noexcept { return received_.load(std::memory_order_relaxed); }
    // Datagrams that could not be sent (socket closed or the stack refused them)
    uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

private:
    static bool fail(std::string* error, std::string message) {
        if (error) *error = std::move(message);
        return false;
    }

    std::atomic<int> fd_{-1};
    std::atomic<void (*)(void*)> wakeFn_{nullptr};
    void* wakeContext_ = nullptr;
    uint16_t port_ = 0;
    uint32_t lastTimeoutMs_ = 0xFFFFFFFFu;  // receive thread only
    std::atomic<uint64_t> sent_{0};
    std::atomic<uint64_t> sendNs_{0};
    std::atomic<uint64_t> received_{0};
    std::atomic<uint64_t> dropped_{0};
};

}  // namespace jamzero::network
