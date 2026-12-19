#pragma once

#include <atomic>
#include <cstdint>

#include "jamzero/network/sockets.hpp"

namespace jamzero::desktop {

// Wakes a thread that waits in pollSockets(): a pipe, or on Windows, whose WSAPoll takes sockets only, a UDP socket connected to
// itself on the loopback interface. signal() is real-time safe: one byte, never waits, at most one waiting
class WakeSignal {
public:
    WakeSignal() = default;
    ~WakeSignal() { close(); }
    WakeSignal(const WakeSignal&) = delete;
    WakeSignal& operator=(const WakeSignal&) = delete;

    bool open() noexcept {
        close();
#if defined(_WIN32)
        if (!network::startSockets()) return false;
        read_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (read_ == network::kNoSocket) return false;
        sockaddr_in self{};
        self.sin_family = AF_INET;
        self.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int size = sizeof(self);
        auto* address = reinterpret_cast<sockaddr*>(&self);
        // Connected to itself: only its own datagrams come in
        if (::bind(read_, address, size) != 0 || ::getsockname(read_, address, &size) != 0 || ::connect(read_, address, size) != 0 ||
            !network::setNonBlocking(read_)) {
            close();
            return false;
        }
        write_ = read_;
#else
        int ends[2];
        if (::pipe(ends) != 0) return false;
        read_ = ends[0];
        write_ = ends[1];
        for (int fd : ends) network::setNonBlocking(fd);
#endif
        return true;
    }

    void close() noexcept {
        if (write_ != network::kNoSocket && write_ != read_) network::closeSocket(write_);
        if (read_ != network::kNoSocket) network::closeSocket(read_);
        read_ = write_ = network::kNoSocket;
        pending_.store(false, std::memory_order_relaxed);
    }

    // What the waiting thread polls for POLLIN
    network::SocketHandle handle() const noexcept { return read_; }

    // Any thread
    void signal() noexcept {
        if (pending_.exchange(true, std::memory_order_acq_rel)) return;
        const char byte = 1;
#if defined(_WIN32)
        ::send(write_, &byte, 1, 0);
#else
        [[maybe_unused]] const auto n = ::write(write_, &byte, 1);
#endif
    }

    // The waiting thread, once handle() is readable
    void drain() noexcept {
        char bytes[16];
        pending_.store(false, std::memory_order_release);  // before the read: a signal after it writes again
#if defined(_WIN32)
        while (::recv(read_, bytes, sizeof(bytes), 0) > 0) {
        }
#else
        while (::read(read_, bytes, sizeof(bytes)) > 0) {
        }
#endif
    }

private:
    network::SocketHandle read_ = network::kNoSocket;
    network::SocketHandle write_ = network::kNoSocket;
    std::atomic<bool> pending_{false};
};

}  // namespace jamzero::desktop
