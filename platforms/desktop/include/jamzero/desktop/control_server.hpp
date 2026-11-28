#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include "jamzero/control/session.hpp"

namespace jamzero::desktop {

// The control protocol over TCP on a computer (POSIX sockets): one thread polls the listening socket and at most 4 clients,
// hands their lines to a control::Session each and writes back the replies and notifications
class ControlServer {
public:
    static constexpr size_t kMaxClients = 4;
    static constexpr size_t kMaxPendingBytes = 4u << 20;  // a client that reads slower than this is dropped

    ControlServer(control::Api& api, control::SessionConfig config);
    ~ControlServer();
    ControlServer(const ControlServer&) = delete;
    ControlServer& operator=(const ControlServer&) = delete;

    // Listens on every IPv4 address (`loopbackOnly`: 127.0.0.1) at `port` (0 = any free port); false with a reason
    bool start(uint16_t port, std::string* error, bool loopbackOnly = false);
    void stop();
    uint16_t port() const noexcept { return port_; }
    size_t clients() const noexcept { return clients_.load(); }
    uint64_t refused() const noexcept { return refused_.load(); }  // connections turned away (full, not local, locked)

private:
    void run();

    control::Api& api_;
    control::SessionConfig config_;
    control::AuthGuard guard_;
    int listen_ = -1;
    uint16_t port_ = 0;
    std::atomic<bool> running_{false};
    std::atomic<size_t> clients_{0};
    std::atomic<uint64_t> refused_{0};
    std::thread thread_;
};

}  // namespace jamzero::desktop
