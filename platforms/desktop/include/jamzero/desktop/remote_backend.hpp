#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include "jamzero/control/json.hpp"
#include <string>
#include <thread>

#include "jamzero/control/control.hpp"
#include "jamzero/network/sockets.hpp"
#include "jamzero/ui/backend.hpp"

namespace jamzero::desktop {

struct RemoteConfig {
    std::string host;          // IPv4 address or name of the node, or a serial device ("/dev/cu.usbmodem...": the board's USB cable)
    uint16_t port = 9001;
    uint32_t baud = 921600;    // serial only: the board's console rate
    std::string password;      // when the node asks for one
    double timeoutSeconds = 15.0;  // a command that gets no answer by then fails (a preset switch prepares first)
    std::function<void(const std::string&)> onLog;  // the other lines (the board's console log on a serial link)
};

// The UI of a node running elsewhere (a pedal on the local network): an IUiBackend speaking the control protocol over TCP.
// The state comes from subscriptions; commands of the UI (rows and indices) are sent by identifier and wait for their answer.
// A lost connection is retried every second; meanwhile the last state stays on screen and commands fail.
class RemoteBackend final : public ui::IUiBackend {
public:
    explicit RemoteBackend(RemoteConfig config);
    ~RemoteBackend() override;
    RemoteBackend(const RemoteBackend&) = delete;
    RemoteBackend& operator=(const RemoteBackend&) = delete;

    // Connects and reads the node's description and state; false with a reason (the backend then keeps trying in the background)
    bool start(std::string* error);
    void stop();
    bool connected() const noexcept { return connected_.load(); }
    uint64_t reconnects() const noexcept { return reconnects_.load(); }

    std::shared_ptr<const domain::DeviceState> state() override;
    domain::DeviceCapabilities capabilities() override;
    ui::HealthInfo health() override;
    ui::DeviceInfo info() override;
    // Address of the window's MCP server, shown in Settings; before the window runs
    void setMcp(std::string url) { mcp_ = std::move(url); }
    domain::CommandStatus submit(const domain::Command& command) override;

private:
    struct Pending {
        bool done = false;
        control::Json reply;
    };

    bool connectOnce(std::string* error);
    bool serial() const { return config_.host.rfind("/dev/", 0) == 0; }
    // Opens the serial device or the TCP connection; kNoSocket with a reason
    network::SocketHandle openLink(std::string* error);
    bool writeAll(const std::string& text);
    void readerMain();
    void handleLine(const std::string& line);
    // Sends a request and waits for its answer; null when the connection fails or the answer is late
    control::Json call(const std::string& method, const control::Json& params);
    // Sends a request and reads lines until its answer (before the reader thread runs: the handshake)
    control::Json callDirect(const std::string& method, const control::Json& params, std::string& buffer, std::string* error);
    void publish(domain::DeviceState next);
    void disconnect();

    RemoteConfig config_;
    std::atomic<network::SocketHandle> fd_{network::kNoSocket};
    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    std::atomic<uint64_t> reconnects_{0};
    std::thread reader_;
    std::mutex writeMutex_;
    std::mutex mutex_;  // state, health, description, pending calls
    std::condition_variable answered_;
    std::map<int64_t, Pending> pending_;
    int64_t nextId_ = 1;
    std::shared_ptr<const domain::DeviceState> state_;
    control::Description description_;
    control::Health health_;
    std::string device_, firmware_, mcp_;
    std::string readBuffer_;  // bytes of the handshake read after its last answer
};

}  // namespace jamzero::desktop
