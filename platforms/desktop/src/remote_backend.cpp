#include "jamzero/desktop/remote_backend.hpp"

#if !defined(_WIN32)
#include <netdb.h>
#include <netinet/tcp.h>
#include <termios.h>
#include <sys/ioctl.h>
#endif
#if defined(__APPLE__)
#include <IOKit/serial/ioss.h>
#endif

#include <chrono>
#include <cstring>

#include "jamzero/control/codec.hpp"

namespace jamzero::desktop {

using json = jamzero::control::Json;

namespace {

using network::kNoSocket;
using network::SocketHandle;

// The link is a socket, or a serial port (not on Windows, whose ports are not files)
std::ptrdiff_t writeLink(SocketHandle fd, const char* data, size_t size, [[maybe_unused]] bool serial) {
#if !defined(_WIN32)
    if (serial) return ::write(fd, data, size);
#endif
    return network::sendBytes(fd, data, size);
}

std::ptrdiff_t readLink(SocketHandle fd, char* data, size_t size, [[maybe_unused]] bool serial) {
#if !defined(_WIN32)
    if (serial) return ::read(fd, data, size);
#endif
    return network::receiveBytes(fd, data, size);
}

bool sendAll(SocketHandle fd, const std::string& text, bool serial) {
    size_t sent = 0;
    while (sent < text.size()) {
        const auto n = writeLink(fd, text.data() + sent, text.size() - sent, serial);
        if (n <= 0) {
            if (n < 0 && network::errorIsRetry(network::lastSocketError())) continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

// A JSON-RPC message, not a log line
bool isMessage(const std::string& line) {
    const size_t first = line.find_first_not_of(" \t\r");
    return first != std::string::npos && line[first] == '{';
}

// Commands a slider sends many times a second: their effect is applied to the local copy instead of reading the state again
bool continuous(domain::CommandType t) {
    using T = domain::CommandType;
    return t == T::SetEffectParam || t == T::SetVolume || t == T::SetGain || t == T::SetStreamGain;
}

}  // namespace

RemoteBackend::RemoteBackend(RemoteConfig config)
    : config_(std::move(config)), state_(std::make_shared<const domain::DeviceState>()) {}

RemoteBackend::~RemoteBackend() { stop(); }

bool RemoteBackend::start(std::string* error) {
    const bool ok = connectOnce(error);
    running_ = true;
    reader_ = std::thread([this] { readerMain(); });
    return ok;
}

void RemoteBackend::stop() {
    if (!running_.exchange(false)) return;
    disconnect();
    if (reader_.joinable()) reader_.join();
}

void RemoteBackend::disconnect() {
    const SocketHandle fd = fd_.exchange(kNoSocket);
    if (fd != kNoSocket) {
#if defined(_WIN32)
        ::shutdown(fd, SD_BOTH);
#else
        ::shutdown(fd, SHUT_RDWR);
#endif
        network::closeSocket(fd);
    }
    connected_ = false;
    std::lock_guard<std::mutex> lock(mutex_);
    health_.available = false;
    for (auto& [id, p] : pending_) p.done = true;  // their reply stays null: the command fails
    answered_.notify_all();
}

json RemoteBackend::callDirect(const std::string& method, const json& params, std::string& buffer, std::string* error) {
    const SocketHandle fd = fd_.load();
    int64_t id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        id = nextId_++;
    }
    if (!sendAll(fd, json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}.dump() + "\n", serial())) {
        if (error) *error = "connection lost";
        return nullptr;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(config_.timeoutSeconds);
    char buf[4096];
    while (std::chrono::steady_clock::now() < deadline) {
        size_t eol;
        while ((eol = buffer.find('\n')) != std::string::npos) {
            const std::string line = buffer.substr(0, eol);
            buffer.erase(0, eol + 1);
            if (!isMessage(line)) {
                if (config_.onLog) config_.onLog(line);
                continue;
            }
            const json reply = json::parse(line, nullptr, false);
            if (reply.is_object() && reply.contains("id") && reply["id"] == id) {
                if (reply.contains("error") && error) *error = reply["error"].value("message", std::string("refused"));
                return reply;
            }
        }
        pollfd p{fd, POLLIN, 0};
        if (network::pollSockets(&p, 1, 100) <= 0) continue;
        const auto n = readLink(fd, buf, sizeof(buf), serial());
        if (n < 0 && network::errorIsRetry(network::lastSocketError())) continue;
        if (n <= 0) break;
        buffer.append(buf, static_cast<size_t>(n));
        if (buffer.size() > (8u << 20)) break;
    }
    if (error && error->empty()) *error = "no answer from the node";
    return nullptr;
}

bool RemoteBackend::writeAll(const std::string& text) { return sendAll(fd_.load(), text, serial()); }

SocketHandle RemoteBackend::openLink(std::string* error) {
    if (serial()) {
#if defined(_WIN32)
        if (error) *error = "serial ports are not supported on Windows yet";
        return kNoSocket;
#else
        const int fd = open(config_.host.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
        if (fd < 0) {
            if (error) {
                *error = "cannot open " + config_.host + ": " + std::strerror(errno);
                if (errno == EBUSY) *error += " (another program uses the port: a JamZero window, idf.py monitor or a flash)";
            }
            return -1;
        }
        // Exclusive: two programs on one serial port steal each other's bytes (macOS lets several open it), so a second
        // opener must fail plainly
        if (ioctl(fd, TIOCEXCL) != 0) {
            if (error) *error = "cannot lock " + config_.host + ": " + std::strerror(errno);
            close(fd);
            return -1;
        }
        termios t{};
        tcgetattr(fd, &t);
        cfmakeraw(&t);
        t.c_cflag |= CLOCAL | CREAD;
        t.c_cflag &= ~static_cast<tcflag_t>(HUPCL);  // closing must not toggle the lines that reset the board
        t.c_cc[VMIN] = 0;
        t.c_cc[VTIME] = 0;
        tcsetattr(fd, TCSANOW, &t);
#if defined(__APPLE__)
        speed_t speed = config_.baud;
        if (ioctl(fd, IOSSIOSPEED, &speed) != 0) {
            if (error) *error = "cannot set " + std::to_string(config_.baud) + " baud on " + config_.host;
            close(fd);
            return -1;
        }
#else
        cfsetspeed(&t, B921600);
        tcsetattr(fd, TCSANOW, &t);
#endif
        tcflush(fd, TCIOFLUSH);
        return fd;
#endif
    }
    if (!network::startSockets()) {
        if (error) *error = "no sockets on this system";
        return kNoSocket;
    }
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(config_.host.c_str(), std::to_string(config_.port).c_str(), &hints, &found) != 0 || !found) {
        if (error) *error = "cannot resolve " + config_.host;
        return kNoSocket;
    }
    const SocketHandle fd = socket(AF_INET, SOCK_STREAM, 0);
    const bool connectedNow = fd != kNoSocket && ::connect(fd, found->ai_addr, static_cast<socklen_t>(found->ai_addrlen)) == 0;
    const int why = network::lastSocketError();  // before the calls below change it
    freeaddrinfo(found);
    if (!connectedNow) {
        if (fd != kNoSocket) network::closeSocket(fd);
        if (error) *error = "cannot connect to " + config_.host + ":" + std::to_string(config_.port) + ": " + network::socketErrorText(why);
        return kNoSocket;
    }
    network::setSocketOption(fd, IPPROTO_TCP, TCP_NODELAY, 1);
#ifdef SO_NOSIGPIPE
    network::setSocketOption(fd, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
    return fd;
}

bool RemoteBackend::connectOnce(std::string* error) {
    std::string err;
    const auto fail = [&](const std::string& why) {
        if (error) *error = why;
        disconnect();
        return false;
    };
    const SocketHandle fd = openLink(&err);
    if (fd == kNoSocket) return fail(err);
    fd_ = fd;

    std::string buffer;
    const json hello = callDirect("hello", {{"protocol", 1}, {"client", "jamzero desktop"}}, buffer, &err);
    if (!hello.contains("result")) return fail(err.empty() ? "not a JamZero node" : err);
    const json& h = hello["result"];
    if (h.value("protocol", 0) != 1) return fail("unsupported protocol version");
    if (h.value("password", false)) {
        if (config_.password.empty()) return fail("the node asks for a password");
        if (!callDirect("auth", {{"password", config_.password}}, buffer, &err).contains("result")) return fail("wrong password");
    }
    control::Description description;
    const json d = callDirect("describe", json::object(), buffer, &err);
    if (!d.contains("result") || !control::decodeDescription(d["result"], description)) return fail("describe: " + err);
    const json s = callDirect("state.get", json::object(), buffer, &err);
    domain::DeviceState state;
    if (!s.contains("result") || !s["result"].is_object() || !control::decodeState(s["result"].value("state", json()), state)) {
        return fail("state: " + err);
    }
    state.revision = s["result"].value("revision", uint64_t{0});
    if (!callDirect("subscribe", {{"topics", {"state", "health", "tuner", "player"}}}, buffer, &err).contains("result")) {
        return fail("subscribe: " + err);
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        description_ = std::move(description);
        device_ = h.value("device", std::string());
        firmware_ = h.value("firmware", std::string());
        readBuffer_ = std::move(buffer);
    }
    publish(std::move(state));
    connected_ = true;
    return true;
}

void RemoteBackend::publish(domain::DeviceState next) {
    std::lock_guard<std::mutex> lock(mutex_);
    // A node without a guitar chain lists no effect types; with one, they are those of its description
    next.effectTypes = next.effects.empty() ? std::vector<domain::EffectTypeInfo>{} : control::effectTypes(description_);
    state_ = std::make_shared<const domain::DeviceState>(std::move(next));
}

void RemoteBackend::handleLine(const std::string& line) {
    if (!isMessage(line)) {
        if (config_.onLog) config_.onLog(line);
        return;
    }
    const json m = json::parse(line, nullptr, false);
    if (!m.is_object()) return;
    if (m.contains("id") && m["id"].is_number_integer()) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = pending_.find(m["id"].get<int64_t>());
        if (it != pending_.end()) {
            it->second.done = true;
            it->second.reply = m;
            answered_.notify_all();
        }
        return;
    }
    const std::string method = m.contains("method") && m["method"].is_string() ? m["method"].get<std::string>() : "";
    const json params = m.contains("params") ? m["params"] : json();
    if (method == "health") {
        control::Health h;
        if (control::decodeHealth(params, h)) {
            std::lock_guard<std::mutex> lock(mutex_);
            health_ = h;
        }
        return;
    }
    domain::DeviceState next = *state();
    if (method == "state") {
        if (!params.is_object() || !params.contains("state") || !control::decodeState(params["state"], next)) return;
        if (params.contains("revision") && params["revision"].is_number_unsigned()) next.revision = params["revision"].get<uint64_t>();
    } else if (method == "tuner") {
        control::decodeTuner(params, next.tuner);
    } else if (method == "player") {
        control::decodePlayer(params, next);
    } else {
        return;
    }
    publish(std::move(next));
}

void RemoteBackend::readerMain() {
    std::string buffer;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        buffer = std::move(readBuffer_);
    }
    char buf[8192];
    while (running_.load()) {
        if (!connected_.load()) {
            for (int i = 0; i < 10 && running_.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!running_.load()) break;
            if (connectOnce(nullptr)) {
                reconnects_.fetch_add(1);
                std::lock_guard<std::mutex> lock(mutex_);
                buffer = std::move(readBuffer_);
            }
            continue;
        }
        size_t eol;
        while ((eol = buffer.find('\n')) != std::string::npos) {
            handleLine(buffer.substr(0, eol));
            buffer.erase(0, eol + 1);
        }
        const SocketHandle fd = fd_.load();
        pollfd p{fd, POLLIN, 0};
        if (fd == kNoSocket || network::pollSockets(&p, 1, 100) <= 0) continue;
        const auto n = readLink(fd, buf, sizeof(buf), serial());
        if (n < 0 && network::errorIsRetry(network::lastSocketError())) continue;
        if (n <= 0 || buffer.size() > (8u << 20)) {
            disconnect();
            buffer.clear();
            continue;
        }
        buffer.append(buf, static_cast<size_t>(n));
    }
}

json RemoteBackend::call(const std::string& method, const json& params) {
    if (!connected_.load()) return nullptr;
    int64_t id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        id = nextId_++;
        pending_[id];
    }
    bool sent;
    {
        std::lock_guard<std::mutex> lock(writeMutex_);
        sent = writeAll(json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}.dump() + "\n");
    }
    std::unique_lock<std::mutex> lock(mutex_);
    if (sent) {
        answered_.wait_for(lock, std::chrono::duration<double>(config_.timeoutSeconds), [&] { return pending_[id].done; });
    }
    json reply = std::move(pending_[id].reply);
    pending_.erase(id);
    return reply;
}

std::shared_ptr<const domain::DeviceState> RemoteBackend::state() {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

domain::DeviceCapabilities RemoteBackend::capabilities() {
    std::lock_guard<std::mutex> lock(mutex_);
    return description_.capabilities;
}

ui::HealthInfo RemoteBackend::health() {
    std::lock_guard<std::mutex> lock(mutex_);
    ui::HealthInfo h;
    h.available = connected_.load() && health_.available;
    h.deadlineMisses = health_.deadlineMisses;
    h.blocksDropped = health_.blocksDropped;
    h.packetLossPercent = health_.packetLossPercent;
    h.activePeers = health_.activePeers;
    h.activeStreams = health_.activeStreams;
    return h;
}

ui::DeviceInfo RemoteBackend::info() {
    std::lock_guard<std::mutex> lock(mutex_);
    ui::DeviceInfo i;
    i.firmwareVersion = firmware_ + " (remote)";
    i.hardware = device_;
    i.mcp = mcp_;
    i.address = (serial() ? config_.host : config_.host + ":" + std::to_string(config_.port)) + (connected_.load() ? "" : " (disconnected)");
    return i;
}

domain::CommandStatus RemoteBackend::submit(const domain::Command& command) {
    const auto current = state();
    std::string method;
    json params;
    if (!control::encodeCommand(*current, command, method, params)) return domain::CommandStatus::InvalidArgument;
    const json reply = call(method, params);
    if (reply.is_null()) return domain::CommandStatus::Failed;
    const domain::CommandStatus status = control::decodeStatus(reply);
    if (!domain::isAccepted(status)) return status;
    if (continuous(command.type) && status == domain::CommandStatus::Ok) {
        // The node took the value as it is: show it now, the next state notification confirms it
        domain::DeviceState next = *state();
        using T = domain::CommandType;
        if (command.type == T::SetVolume) next.volumeDb = command.value;
        if (command.type == T::SetGain) next.inputGainDb = command.value;
        if (command.type == T::SetStreamGain) {
            for (auto& s : next.streams) {
                if (s.id == command.streamId) s.gainDb = command.value;
            }
        }
        if (command.type == T::SetEffectParam && command.index >= 0 && command.index < static_cast<int32_t>(next.effects.size())) {
            auto& ps = next.effects[static_cast<size_t>(command.index)].params;
            if (command.param >= 0 && command.param < static_cast<int32_t>(ps.size())) {
                ps[static_cast<size_t>(command.param)].value = command.value;
                next.presetModified = true;
            }
        }
        publish(std::move(next));
        return status;
    }
    // Anything else may change rows, lists or other values: read the whole state again
    const json s = call("state.get", json::object());
    if (s.contains("result") && s["result"].is_object() && s["result"].contains("state")) {
        domain::DeviceState next = *state();
        if (control::decodeState(s["result"]["state"], next)) {
            next.revision = s["result"].value("revision", next.revision);
            publish(std::move(next));
        }
    }
    return status;
}

}  // namespace jamzero::desktop
