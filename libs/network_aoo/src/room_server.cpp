#include "jamzero/network/room_server.hpp"

#include "jamzero/network/address_echo.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

#if JAMZERO_ROOM_SERVER
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "aoo.h"
#include "aoo_client.hpp"
#include "aoo_events.h"
#include "aoo_requests.h"
#endif

namespace jamzero::network {

namespace {
std::atomic<void (*)()> gThreadHook{nullptr};
std::atomic<std::string (*)()> gLocalAddress{nullptr};
}  // namespace

void setRoomServerThreadHook(void (*hook)()) { gThreadHook.store(hook); }
void setRoomServerLocalAddress(std::string (*address)()) { gLocalAddress.store(address); }

const char* roomServerStateName(RoomServerStatus::State state) noexcept {
    switch (state) {
        case RoomServerStatus::State::Off: return "off";
        case RoomServerStatus::State::Connecting: return "connecting";
        case RoomServerStatus::State::Joined: return "joined";
        case RoomServerStatus::State::Failed: return "failed";
    }
    return "off";
}

bool parseRoomServer(const std::string& text, std::string& host, uint16_t& port) {
    const size_t colon = text.rfind(':');
    std::string h = colon == std::string::npos ? text : text.substr(0, colon);
    uint32_t p = 7078;
    if (colon != std::string::npos) {
        const std::string digits = text.substr(colon + 1);
        if (digits.empty() || digits.size() > 5) return false;
        p = 0;
        for (const char c : digits) {
            if (c < '0' || c > '9') return false;
            p = p * 10 + static_cast<uint32_t>(c - '0');
        }
        if (p == 0 || p > 65535) return false;
    }
    if (h.empty() || h.size() > 253) return false;
    for (const char c : h) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
        if (!ok) return false;
    }
    host = std::move(h);
    port = static_cast<uint16_t>(p);
    return true;
}

#if JAMZERO_ROOM_SERVER

struct RoomServerClient::Impl {
    RoomServerConfig config;
    std::atomic<IPacketTransport*> transport;  // null once the owner is gone (the thread may outlive it)
    std::atomic<bool> quit{false};
    std::atomic<uint64_t> peerIn{0}, serverIn{0}, sent{0};

    // The client: replaced by the connection thread, used by the network thread
    mutable std::mutex clientMutex;
    AooClient::Ptr client;
    double lastSend = 0.0;  // network thread

    // Members reached directly, by AoO user id
    mutable std::mutex mutex;
    std::map<AooId, Endpoint> members;
    RoomServerStatus status;
    bool failed = false;  // the current client has to be replaced (connection thread)
    std::string announced;  // the local address the current client announced (connection thread)
    Endpoint publicV6;      // guarded by mutex
    bool hasPublicV6 = false;

    Impl(const RoomServerConfig& c, IPacketTransport& t) : config(c), transport(&t) {}

    static bool toEndpoint(const void* address, AooAddrSize length, Endpoint& out) {
        if (address == nullptr || length < sizeof(sockaddr_in)) return false;
        const auto* sa = static_cast<const sockaddr*>(address);
        if (sa->sa_family != AF_INET) return false;
        const auto* in = static_cast<const sockaddr_in*>(address);
        out.ipv4 = ntohl(in->sin_addr.s_addr);
        out.port = ntohs(in->sin_port);
        return true;
    }

    static AooInt32 AOO_CALL send(void* user, const AooByte* data, AooInt32 size, const void* address, AooAddrSize length, AooFlag) {
        auto* self = static_cast<Impl*>(user);
        Endpoint to;
        IPacketTransport* transport = self->transport.load();
        if (size <= 0 || transport == nullptr || !toEndpoint(address, length, to)) return -1;
        transport->sendPacket(data, static_cast<uint32_t>(size), to);
        self->sent.fetch_add(1, std::memory_order_relaxed);
        return size;
    }

    void fail(const std::string& why) {
        std::lock_guard<std::mutex> lock(mutex);
        failed = true;
        members.clear();
        status.members = 0;
        status.state = RoomServerStatus::State::Failed;
        status.lastError = why;
    }

    static std::string errorText(AooError result, const AooResponse* response) {
        std::string text = aoo_strerror(result);
        if (response && (result == kAooErrorSystem || result == kAooErrorUserDefined) && response->error.errorMessage &&
            response->error.errorMessage[0] != '\0') {
            text += std::string(": ") + response->error.errorMessage;
        }
        return text;
    }

    static void AOO_CALL onEvent(void* user, const AooEvent* e, AooThreadLevel) {
        auto* self = static_cast<Impl*>(user);
        switch (e->type) {
            case kAooEventDisconnect:
                self->fail(std::string("server lost: ") + (e->disconnect.errorMessage ? e->disconnect.errorMessage : ""));
                break;
            case kAooEventPeerJoin: {
                Endpoint ep;
                if ((e->peerJoin.flags & kAooPeerNeedRelay) || !toEndpoint(e->peerJoin.address.data, e->peerJoin.address.size, ep)) break;
                std::lock_guard<std::mutex> lock(self->mutex);
                self->members[e->peerJoin.userId] = ep;
                self->status.members = static_cast<uint32_t>(self->members.size());
                break;
            }
            case kAooEventPeerLeave: {
                std::lock_guard<std::mutex> lock(self->mutex);
                self->members.erase(e->peerLeave.userId);
                self->status.members = static_cast<uint32_t>(self->members.size());
                break;
            }
            case kAooEventPeerTimeout: {
                std::lock_guard<std::mutex> lock(self->mutex);
                ++self->status.unreachable;
                break;
            }
            default:
                break;
        }
    }

    // Connection thread: a new client, its setup, then the connection and the join (answered while run() turns)
    bool connect() {
        AooClient::Ptr fresh = AooClient::create();
        if (!fresh) {
            fail("AooClient::create failed");
            return false;
        }
        fresh->setEventHandler(&Impl::onEvent, this, kAooEventModePoll);
        AooClientSettings settings;
        settings.options = kAooClientExternalUDPSocket;
        settings.portNumber = config.localPort;
        settings.socketType = kAooSocketIPv4;
        settings.userData = this;
        settings.sendFunc = &Impl::send;
        if (const AooError err = fresh->setup(settings); err != kAooOk) {
            fail(std::string("setup: ") + aoo_strerror(err));
            return false;
        }
        // AoO finds the local address it announces by itself, in setup() (on the P4 through the getsockname of
        // compat/aoo_lwip_compat.h); addInterfaceAddress() cannot add one (AoO tests it with port 0, which its parser refuses)
        announced.clear();
        if (auto local = gLocalAddress.load()) announced = local();
        {
            std::lock_guard<std::mutex> lock(mutex);
            status.localAddress = announced;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            failed = false;
            members.clear();
            status.members = 0;
            status.unreachable = 0;
            status.state = RoomServerStatus::State::Connecting;
            ++status.attempts;
        }
        {
            std::lock_guard<std::mutex> lock(clientMutex);
            client = std::move(fresh);
        }
        AooClientConnect args;
        args.hostName = config.host.c_str();
        args.port = config.port;
        client->connect(args, &Impl::onConnected, this);
        return true;
    }

    static void AOO_CALL onConnected(void* user, const AooRequest*, AooError result, const AooResponse* response) {
        auto* self = static_cast<Impl*>(user);
        if (result != kAooOk) {
            self->fail("connect " + self->config.host + ": " + errorText(result, response));
            return;
        }
        AooClientJoinGroup join;
        join.groupName = self->config.room.c_str();
        join.userName = self->config.user.c_str();
        self->client->joinGroup(join, &Impl::onJoined, self);
    }

    static void AOO_CALL onJoined(void* user, const AooRequest*, AooError result, const AooResponse* response) {
        auto* self = static_cast<Impl*>(user);
        if (result != kAooOk) {
            self->fail("join " + self->config.room + ": " + errorText(result, response));
            return;
        }
        std::lock_guard<std::mutex> lock(self->mutex);
        self->status.state = RoomServerStatus::State::Joined;
        self->status.lastError.clear();
    }

    void drop() {
        AooClient::Ptr old;
        {
            std::lock_guard<std::mutex> lock(clientMutex);
            old = std::move(client);
        }
        if (old) old->stop();
    }

    // The connection thread: keeps one client connected and joined, retrying after a failure
    static void loop(std::shared_ptr<Impl> self) {
        using Clock = std::chrono::steady_clock;
        Clock::time_point retryAt = Clock::now();
        Clock::time_point addressCheck = Clock::now();
        Clock::time_point echoAt = Clock::now();
        while (!self->quit.load()) {
            // Our public IPv6 address, from the server's address echo (DNS and TCP block this thread for a few seconds at most)
            if (self->client && self->config.echoPort != 0 && Clock::now() >= echoAt) {
                Endpoint e;
                std::string why;
                const bool ok = queryPublicIpv6(self->config.host, self->config.echoPort, 2000, e, &why);
                echoAt = Clock::now() + (ok ? std::chrono::seconds(300) : std::chrono::seconds(30));
                std::lock_guard<std::mutex> lock(self->mutex);
                self->hasPublicV6 = ok;
                if (ok) self->publicV6 = e;
                self->status.publicIpv6 = ok ? e.addressString() : std::string();
            }
            if (!self->client) {
                if (Clock::now() < retryAt) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    continue;
                }
                if (!self->connect()) {
                    retryAt = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(self->config.retrySeconds));
                }
                continue;
            }
            // TCP: the connection, the join, server pings (DNS and connect block here, never the network thread)
            self->client->run(0.05);
            self->client->pollEvents();
            bool failedNow;
            {
                std::lock_guard<std::mutex> lock(self->mutex);
                failedNow = self->failed;
            }
            if (failedNow) {
                self->drop();
                retryAt = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(self->config.retrySeconds));
                continue;
            }
            // A new local address (a board on a fallback 169.254 address that then gets a lease): the members were told the
            // old one, so connect again at once with the new one
            auto local = gLocalAddress.load();
            if (local && Clock::now() >= addressCheck) {
                addressCheck = Clock::now() + std::chrono::seconds(1);
                if (local() != self->announced) {
                    self->drop();
                    retryAt = Clock::now();
                }
            }
        }
        self->drop();
    }
};

RoomServerClient::RoomServerClient(const RoomServerConfig& config, IPacketTransport& transport)
    : impl_(std::make_shared<Impl>(config, transport)) {}

RoomServerClient::~RoomServerClient() {
    stop();
    impl_->transport.store(nullptr);
}

void RoomServerClient::stop() {
    impl_->quit.store(true);
    std::lock_guard<std::mutex> lock(impl_->clientMutex);
    if (impl_->client) impl_->client->stop();  // wakes run(); the thread then frees the client and itself
}

bool RoomServerClient::available() noexcept { return true; }

bool RoomServerClient::start(std::string* error) {
    if (impl_->config.host.empty() || impl_->config.room.empty() || impl_->config.user.empty()) {
        if (error) *error = "room server: host, room and user are needed";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->status.state = RoomServerStatus::State::Connecting;
    }
    if (auto hook = gThreadHook.load()) hook();
    std::thread(&Impl::loop, impl_).detach();
    return true;
}

bool RoomServerClient::handlePacket(const uint8_t* data, uint32_t size, const Endpoint& from) {
    AooMsgType type;
    AooId id;
    AooInt32 offset;
    if (aoo_parsePattern(data, static_cast<AooInt32>(size), &type, &id, &offset) != kAooOk) return false;
    if (type == kAooMsgTypeSource || type == kAooMsgTypeSink) return false;  // the node's streams
    (type == kAooMsgTypePeer ? impl_->peerIn : impl_->serverIn).fetch_add(1, std::memory_order_relaxed);
    if (from.isV6()) return true;  // the room server and its peers speak IPv4 (kAooSocketIPv4)
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(from.port);
    addr.sin_addr.s_addr = htonl(from.ipv4);
    std::lock_guard<std::mutex> lock(impl_->clientMutex);
    if (impl_->client) impl_->client->handlePacket(data, static_cast<AooInt32>(size), &addr, sizeof(addr));
    return true;  // server, client and peer messages never reach the streams, even without a client
}

void RoomServerClient::pump(double nowSeconds) {
    // Server queries, peer handshakes and pings run on a timer of their own: every 5 ms is plenty
    if (nowSeconds - impl_->lastSend < 0.005) return;
    impl_->lastSend = nowSeconds;
    std::lock_guard<std::mutex> lock(impl_->clientMutex);
    if (impl_->client) impl_->client->send(0.0);
}

bool RoomServerClient::publicIpv6(Endpoint& out) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->hasPublicV6) return false;
    out = impl_->publicV6;
    return true;
}

size_t RoomServerClient::members(Endpoint* out, size_t max) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    size_t n = 0;
    for (const auto& [id, ep] : impl_->members) {
        if (n == max) break;
        out[n++] = ep;
    }
    return n;
}

RoomServerStatus RoomServerClient::status() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    RoomServerStatus s = impl_->status;
    s.peerIn = impl_->peerIn.load(std::memory_order_relaxed);
    s.serverIn = impl_->serverIn.load(std::memory_order_relaxed);
    s.sent = impl_->sent.load(std::memory_order_relaxed);
    return s;
}

#else  // no AoO client in this build

struct RoomServerClient::Impl {};

RoomServerClient::RoomServerClient(const RoomServerConfig&, IPacketTransport&) {}
RoomServerClient::~RoomServerClient() = default;
bool RoomServerClient::available() noexcept { return false; }
bool RoomServerClient::start(std::string* error) {
    if (error) *error = "this build has no AoO client (JAMZERO_AOO_NET off)";
    return false;
}
void RoomServerClient::stop() {}
bool RoomServerClient::handlePacket(const uint8_t*, uint32_t, const Endpoint&) { return false; }
void RoomServerClient::pump(double) {}
size_t RoomServerClient::members(Endpoint*, size_t) const { return 0; }
bool RoomServerClient::publicIpv6(Endpoint&) const { return false; }
RoomServerStatus RoomServerClient::status() const { return {}; }

#endif

}  // namespace jamzero::network
