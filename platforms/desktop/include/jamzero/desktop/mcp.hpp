#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "jamzero/control/control.hpp"
#include "jamzero/control/json.hpp"
#include "jamzero/control/session.hpp"
#include "jamzero/network/sockets.hpp"
#include "jamzero/ui/backend.hpp"

namespace jamzero::desktop {

// The local MCP (Model Context Protocol) server of the app: an AI assistant on this computer lists the effects and builds presets.
// Streamable HTTP without streams: one JSON answer per POST. Revision 2026-07-28 (stateless) and the ones before it (initialize).

struct HttpRequest {
    std::string method, path, body;
    std::map<std::string, std::string> headers;  // names in lower case
    const std::string& header(const char* name) const;
};

struct HttpReply {
    int status = 200;
    std::string body;  // JSON; empty = none
};

struct McpConfig {
    std::string version;   // of the app
    std::string password;  // when set, a client sends "Authorization: Bearer <password>"
};

// The protocol and the tools, without a socket
class McpService {
public:
    McpService(control::Api& api, McpConfig config) : api_(api), config_(std::move(config)) {}
    HttpReply handle(const HttpRequest& request, double now);

private:
    control::Json callTool(const std::string& name, const control::Json& arguments);

    control::Api& api_;
    McpConfig config_;
    control::AuthGuard guard_;
};

// One thread, on 127.0.0.1 only; every connection carries one request
class McpServer {
public:
    static constexpr uint16_t kPort = 9002;
    static constexpr size_t kMaxClients = 16;
    static constexpr size_t kMaxHeaderBytes = 16384;
    static constexpr size_t kMaxBodyBytes = 1u << 20;
    static constexpr double kRequestSeconds = 10.0;  // a request not complete by then, or an answer not read, is dropped

    McpServer(control::Api& api, McpConfig config) : service_(api, std::move(config)) {}
    ~McpServer() { stop(); }
    McpServer(const McpServer&) = delete;
    McpServer& operator=(const McpServer&) = delete;

    // `port` 0 = any free port; false with a reason
    bool start(uint16_t port, std::string* error);
    void stop();
    uint16_t port() const noexcept { return port_; }
    std::string url() const { return "http://127.0.0.1:" + std::to_string(port_) + "/mcp"; }

private:
    void run();

    McpService service_;
    network::SocketHandle listen_ = network::kNoSocket;
    uint16_t port_ = 0;
    std::atomic<bool> running_{false};
    std::thread thread_;
};

// Drives what a UI backend shows (the remote window: a pedal elsewhere)
class BackendTarget final : public control::Target {
public:
    explicit BackendTarget(ui::IUiBackend& backend) : backend_(backend) {}
    std::shared_ptr<const domain::DeviceState> state() override { return backend_.state(); }
    domain::CommandStatus submit(const domain::Command& command) override { return backend_.submit(command); }
    domain::DeviceCapabilities capabilities() override { return backend_.capabilities(); }

private:
    ui::IUiBackend& backend_;
};

}  // namespace jamzero::desktop
