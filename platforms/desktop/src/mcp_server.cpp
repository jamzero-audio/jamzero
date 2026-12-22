#include <algorithm>
#include <chrono>

#include "jamzero/desktop/mcp.hpp"

namespace jamzero::desktop {

using namespace network;

namespace {

double secondsNow() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::string trimmed(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// Reads a request out of the bytes received: 0 = more bytes are needed, 200 = complete, else the status that refuses it
int parseRequest(const std::string& in, HttpRequest& out) {
    const size_t end = in.find("\r\n\r\n");
    if (end == std::string::npos) return in.size() > McpServer::kMaxHeaderBytes ? 431 : 0;
    if (end > McpServer::kMaxHeaderBytes) return 431;
    out = {};
    size_t at = in.find("\r\n");
    const std::string line = in.substr(0, at);
    const size_t a = line.find(' '), b = line.rfind(' ');
    if (a == std::string::npos || b <= a || line.compare(b + 1, 7, "HTTP/1.") != 0) return 400;
    out.method = line.substr(0, a);
    out.path = line.substr(a + 1, b - a - 1);
    out.path.resize(std::min(out.path.size(), out.path.find('?')));
    while (at < end) {
        at += 2;
        const size_t stop = std::min(in.find("\r\n", at), end);
        const std::string field = in.substr(at, stop - at);
        const size_t colon = field.find(':');
        if (colon == std::string::npos || colon == 0) return 400;
        std::string name = field.substr(0, colon);
        for (char& c : name) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
        if (!out.headers.emplace(name, trimmed(field.substr(colon + 1))).second && (name == "host" || name == "origin" || name == "content-length")) return 400;
        at = stop;
    }
    if (out.headers.count("transfer-encoding")) return 411;
    const std::string& length = out.header("content-length");
    if (length.empty()) return out.method == "POST" ? 411 : 200;
    if (length.size() > 9 || length.find_first_not_of("0123456789") != std::string::npos) return 413;
    const size_t size = static_cast<size_t>(std::stoul(length));
    if (size > McpServer::kMaxBodyBytes) return 413;
    if (in.size() < end + 4 + size) return 0;
    out.body = in.substr(end + 4, size);
    return 200;
}

const char* reason(int status) {
    switch (status) {
        case 200: return "OK";
        case 202: return "Accepted";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 411: return "Length Required";
        case 413: return "Content Too Large";
        case 429: return "Too Many Requests";
        case 431: return "Request Header Fields Too Large";
        default: return "Error";
    }
}

std::string encodeReply(const HttpReply& r) {
    std::string out = "HTTP/1.1 " + std::to_string(r.status) + " " + reason(r.status) + "\r\nConnection: close\r\nContent-Length: " + std::to_string(r.body.size()) + "\r\n";
    if (!r.body.empty()) out += "Content-Type: application/json\r\n";
    if (r.status == 405) out += "Allow: POST\r\n";
    if (r.status == 401) out += "WWW-Authenticate: Bearer\r\n";
    return out + "\r\n" + r.body;
}

struct Client {
    SocketHandle fd = kNoSocket;
    std::string in, pending;
    bool answered = false, gone = false;
    double deadline = 0.0;
};

}  // namespace

bool McpServer::start(uint16_t port, std::string* error) {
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
    setSocketOption(listen_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
    setSocketOption(listen_, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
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

void McpServer::stop() {
    if (!running_.exchange(false)) return;
    if (thread_.joinable()) thread_.join();
    closeSocket(listen_);
    listen_ = kNoSocket;
}

void McpServer::run() {
    std::vector<Client> clients;
    std::vector<pollfd> fds;
    char buf[8192];
    while (running_.load()) {
        fds.clear();
        fds.push_back({listen_, POLLIN, 0});
        for (const Client& c : clients) fds.push_back({c.fd, static_cast<short>(c.answered ? POLLOUT : POLLIN), 0});
        // Nothing here is periodic: the wait only bounds how long stop() takes
        if (pollSockets(fds.data(), fds.size(), 100) < 0 || (fds[0].revents & (POLLERR | POLLNVAL | POLLHUP))) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        const double now = secondsNow();
        for (size_t i = 0; i < clients.size(); ++i) {
            Client& c = clients[i];
            const short events = fds[i + 1].revents;
            if (!c.answered && (events & (POLLIN | POLLHUP | POLLERR))) {
                const auto n = receiveBytes(c.fd, buf, sizeof(buf));
                if (n > 0) {
                    c.in.append(buf, static_cast<size_t>(n));
                    HttpRequest request;
                    const int status = parseRequest(c.in, request);
                    if (status != 0) {
                        c.pending = encodeReply(status == 200 ? service_.handle(request, now) : HttpReply{status, ""});
                        c.answered = true;
                        c.deadline = secondsNow() + kRequestSeconds;  // a preset may have taken a while to load
                    }
                } else if (n == 0 || !errorIsRetry(lastSocketError())) {
                    c.gone = true;
                }
            }
            while (!c.pending.empty() && !c.gone) {
                const auto n = sendBytes(c.fd, c.pending.data(), c.pending.size());
                if (n > 0) c.pending.erase(0, static_cast<size_t>(n));
                else if (n < 0 && errorIsRetry(lastSocketError())) break;
                else c.gone = true;
            }
        }
        for (size_t i = clients.size(); i-- > 0;) {
            const Client& c = clients[i];
            if (!c.gone && !(c.answered && c.pending.empty()) && secondsNow() < c.deadline) continue;
            closeSocket(c.fd);
            clients.erase(clients.begin() + static_cast<std::ptrdiff_t>(i));
        }
        if (fds[0].revents & POLLIN) {
            const SocketHandle fd = accept(listen_, nullptr, nullptr);
            if (fd != kNoSocket && clients.size() >= kMaxClients) {
                closeSocket(fd);
            } else if (fd != kNoSocket) {
                setNonBlocking(fd);
#ifdef SO_NOSIGPIPE
                setSocketOption(fd, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
                Client c;
                c.fd = fd;
                c.deadline = now + kRequestSeconds;
                clients.push_back(std::move(c));
            }
        }
    }
    for (const Client& c : clients) closeSocket(c.fd);
}

}  // namespace jamzero::desktop
