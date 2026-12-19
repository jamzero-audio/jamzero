#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include "jamzero/control/session.hpp"
#include "jamzero/network/sockets.hpp"

namespace jamzero::control {

// The control protocol over TCP, on sockets (POSIX or Winsock on a computer, lwIP on the ESP32-P4): one thread polls the listening socket and at most 4 clients,
// hands their lines to a control::Session each and writes back the replies and notifications
class ControlServer {
public:
    static constexpr size_t kMaxClients = 4;
    static constexpr size_t kMaxPendingBytes = 4u << 20;  // a client that reads slower than this is dropped

    ControlServer(Api& api, SessionConfig config);
    ~ControlServer();
    ControlServer(const ControlServer&) = delete;
    ControlServer& operator=(const ControlServer&) = delete;

    // Listens on every IPv4 address (`loopbackOnly`: 127.0.0.1) at `port` (0 = any free port); false with a reason
    bool start(uint16_t port, std::string* error, bool loopbackOnly = false);
    void stop();
    uint16_t port() const noexcept { return port_; }
    size_t clients() const noexcept { return clients_.load(); }
    uint64_t refused() const noexcept { return refused_.load(); }  // connections turned away (full, not local, locked)
    // The loop's passes, poll() failures, passes where the listening socket reported an error, failed accept() calls
    struct LoopStats {
        uint64_t passes = 0, pollErrors = 0, listenErrors = 0, acceptErrors = 0;
    };
    LoopStats loopStats() const noexcept {
        return {passes_.load(), pollErrors_.load(), listenErrors_.load(), acceptErrors_.load()};
    }

private:
    void run();

    Api& api_;
    SessionConfig config_;
    AuthGuard guard_;
    network::SocketHandle listen_ = network::kNoSocket;
    uint16_t port_ = 0;
    std::atomic<bool> running_{false};
    std::atomic<size_t> clients_{0};
    std::atomic<uint64_t> refused_{0};
    std::atomic<uint64_t> passes_{0}, pollErrors_{0}, listenErrors_{0}, acceptErrors_{0};
    std::thread thread_;
};

}  // namespace jamzero::control
