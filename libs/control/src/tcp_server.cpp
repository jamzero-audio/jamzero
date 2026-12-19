#include "jamzero/control/tcp_server.hpp"

#if !defined(_WIN32)
#include <netinet/tcp.h>
#endif

#include <thread>
#include <chrono>
#include <cstring>
#include <vector>

namespace jamzero::control {

namespace {

using namespace network;

double secondsNow() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void configureClient(SocketHandle fd) {
    setNonBlocking(fd);
    setSocketOption(fd, IPPROTO_TCP, TCP_NODELAY, 1);
#ifdef SO_NOSIGPIPE
    setSocketOption(fd, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
}

struct Client {
    SocketHandle fd = kNoSocket;
    std::unique_ptr<Session> session;
    LineReader reader;
    std::string pending;  // bytes not written yet
    bool closing = false;  // close once the pending bytes are out
    double closeBy = 0.0;  // or at this time, whatever is left
};

}  // namespace

ControlServer::ControlServer(Api& api, SessionConfig config) : api_(api), config_(std::move(config)) {}

ControlServer::~ControlServer() { stop(); }

bool ControlServer::start(uint16_t port, std::string* error, bool loopbackOnly) {
    const auto fail = [&](const char* what) {
        if (error) *error = std::string(what) + ": " + socketErrorText(lastSocketError());
        if (listen_ != kNoSocket) closeSocket(listen_);
        listen_ = kNoSocket;
        return false;
    };
    if (!startSockets()) return fail("sockets");
    listen_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_ == kNoSocket) return fail("socket");
#if defined(_WIN32)
    // SO_REUSEADDR would let two programs share the port there; a closed server's port is free at once without it
    setSocketOption(listen_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
    setSocketOption(listen_, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(loopbackOnly ? INADDR_LOOPBACK : INADDR_ANY);
    if (bind(listen_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return fail("bind");
    if (listen(listen_, 8) != 0) return fail("listen");
    setNonBlocking(listen_);
    socklen_t len = sizeof(addr);
    getsockname(listen_, reinterpret_cast<sockaddr*>(&addr), &len);
    port_ = ntohs(addr.sin_port);
    running_ = true;
    thread_ = std::thread([this] { run(); });
    return true;
}

void ControlServer::stop() {
    if (!running_.exchange(false)) return;
    if (thread_.joinable()) thread_.join();
    closeSocket(listen_);
    listen_ = kNoSocket;
}

void ControlServer::run() {
    std::vector<Client> clients;
    std::vector<pollfd> fds;
    char buf[4096];
    while (running_.load()) {
        fds.clear();
        fds.push_back({listen_, POLLIN, 0});
        for (const Client& c : clients) fds.push_back({c.fd, static_cast<short>(POLLIN | (c.pending.empty() ? 0 : POLLOUT)), 0});
        const int polled = pollSockets(fds.data(), fds.size(), 20);
        const double now = secondsNow();
        passes_.fetch_add(1, std::memory_order_relaxed);
        // poll() that does not wait (an error, the listening socket in error) must not turn the loop into a spin
        const bool listenError = (fds[0].revents & (POLLERR | POLLNVAL | POLLHUP)) != 0;
        if (polled < 0 || listenError) {
            (polled < 0 ? pollErrors_ : listenErrors_).fetch_add(1, std::memory_order_relaxed);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }

        if (fds[0].revents & POLLIN) {
            sockaddr_in peer{};
            socklen_t len = sizeof(peer);
            const SocketHandle fd = accept(listen_, reinterpret_cast<sockaddr*>(&peer), &len);
            if (fd == kNoSocket) acceptErrors_.fetch_add(1, std::memory_order_relaxed);
            if (fd != kNoSocket) {
                auto session = std::make_unique<Session>(api_, config_, guard_, ntohl(peer.sin_addr.s_addr));
                if (clients.size() >= kMaxClients || !session->admitted(now)) {
                    closeSocket(fd);
                    refused_.fetch_add(1);
                } else {
                    configureClient(fd);
                    Client c;
                    c.fd = fd;
                    c.session = std::move(session);
                    clients.push_back(std::move(c));
                }
            }
        }

        for (size_t i = 0; i < clients.size(); ++i) {
            Client& c = clients[i];
            const short revents = fds.size() > i + 1 && fds[i + 1].fd == c.fd ? fds[i + 1].revents : 0;
            std::vector<std::string> out;
            if (!c.closing && (revents & (POLLIN | POLLHUP | POLLERR))) {
                const auto n = receiveBytes(c.fd, buf, sizeof(buf));
                if (n > 0) {
                    std::vector<std::string> lines;
                    if (!c.reader.feed(buf, static_cast<size_t>(n), lines)) {
                        c.closing = true;  // a line over the limit
                        c.pending.clear();
                    }
                    if (!c.closing && !c.session->handle(lines, out, now)) c.closing = true;
                } else if (n == 0 || !errorIsRetry(lastSocketError())) {
                    c.closing = true;
                    c.pending.clear();
                }
            }
            if (!c.closing) c.session->poll(out, now);
            for (const std::string& line : out) {
                c.pending += line;
                c.pending += '\n';
            }
            if (c.pending.size() > kMaxPendingBytes) {
                c.closing = true;
                c.pending.clear();
            }
            while (!c.pending.empty()) {
                const auto n = sendBytes(c.fd, c.pending.data(), c.pending.size());
                if (n > 0) {
                    c.pending.erase(0, static_cast<size_t>(n));
                    continue;
                }
                if (n < 0 && errorIsRetry(lastSocketError())) break;
                c.closing = true;  // the peer is gone
                c.pending.clear();
            }
        }
        for (size_t i = clients.size(); i-- > 0;) {
            Client& c = clients[i];
            if (c.closing && c.closeBy == 0.0) c.closeBy = now + 2.0;
            if (c.closing && (c.pending.empty() || now >= c.closeBy)) {
                closeSocket(clients[i].fd);
                clients.erase(clients.begin() + static_cast<std::ptrdiff_t>(i));
            }
        }
        clients_.store(clients.size());
    }
    for (Client& c : clients) closeSocket(c.fd);
    clients_.store(0);
}

}  // namespace jamzero::control
