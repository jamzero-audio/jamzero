#include "jamzero/network/secure_room.hpp"

#include <chrono>

namespace jamzero::network {

namespace {

void (*gThreadHook)() = nullptr;
constexpr size_t kMaxQueued = 64;

uint64_t steadyNs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

void keepMax(std::atomic<uint64_t>& max, uint64_t v) {
    uint64_t cur = max.load(std::memory_order_relaxed);
    while (v > cur && !max.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {
    }
}

}  // namespace

void setSecureRoomThreadHook(void (*hook)()) { gThreadHook = hook; }

SecureRoom::SecureRoom(const RoomSecurityConfig& config, IPacketTransport& inner, bool threaded)
    : inner_(inner), threaded_(threaded), engine_(std::make_unique<RoomSecurity>(config)) {
    valid_ = engine_->valid();
    if (valid_ && threaded_) {
        if (gThreadHook) gThreadHook();
        thread_ = std::thread([this] { threadMain(); });
    }
}

SecureRoom::~SecureRoom() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void SecureRoom::sendPacket(const uint8_t* data, uint32_t size, const Endpoint& to) noexcept { sendToAll(data, size, &to, 1); }

void SecureRoom::sendToAll(const uint8_t* data, uint32_t size, const Endpoint* to, size_t count) noexcept {
    const uint64_t t0 = steadyNs();
    const size_t n = sealer_.seal(data, size, buffer_, sizeof(buffer_));
    if (n == 0) {
        unsealed_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const uint64_t dt = steadyNs() - t0;
    keepMax(sealMaxNs_, dt);
    sealNs_.fetch_add(dt, std::memory_order_relaxed);
    sealed_.fetch_add(1, std::memory_order_relaxed);
    for (size_t i = 0; i < count; ++i) inner_.sendPacket(buffer_, static_cast<uint32_t>(n), to[i]);
}

SecureRoom::Inbound SecureRoom::receive(const uint8_t* data, uint32_t size, const Endpoint& from, uint64_t nowMs, uint8_t* out,
                                        size_t capacity, size_t& outSize) noexcept {
    outSize = 0;
    if (isEnvelope(data, size)) {
        const uint64_t t0 = steadyNs();
        const EnvelopeOpener::Result r = opener_.open(data, size, out, capacity, outSize, nowMs);
        const uint64_t dt = steadyNs() - t0;
        openNs_.fetch_add(dt, std::memory_order_relaxed);
        if (r == EnvelopeOpener::Result::Ok) {
            keepMax(openMaxNs_, dt);
            opened_.fetch_add(1, std::memory_order_relaxed);
        }
        return r == EnvelopeOpener::Result::Ok ? Inbound::Opened : Inbound::Dropped;
    }
    if (isSecurityDatagram(data, size)) {
        if (!threaded_) {
            engine_->onDatagram(data, size, from, nowMs);
            drainEngine();
            return Inbound::Control;
        }
        bool queued = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (in_.size() < kMaxQueued) {
                in_.push_back({from, nowMs, std::vector<uint8_t>(data, data + size)});
                queued = true;
            }
        }
        if (queued) cv_.notify_one();
        else controlDropped_.fetch_add(1, std::memory_order_relaxed);
        return Inbound::Control;
    }
    plaintextDropped_.fetch_add(1, std::memory_order_relaxed);
    return Inbound::Dropped;
}

// Not threaded: the engine's datagrams and keys straight to the socket and the data plane
void SecureRoom::drainEngine() {
    RoomSecurity::Outgoing o;
    while (engine_->popOutgoing(o)) inner_.sendPacket(o.bytes.data(), static_cast<uint32_t>(o.bytes.size()), o.to);
    if (engine_->keys().version != keysVersion_) applyKeys(engine_->keys());
    security_ = engine_->status();
}

void SecureRoom::applyKeys(const RoomKeys& keys) {
    keysVersion_ = keys.version;
    opener_.setKeys(keys.open.data(), keys.openCount);
    if (keys.send.id == 0) sealer_.clear();
    else if (keys.send.id != sealer_.keyId()) sealer_.setKey(keys.send);  // a new random sender under the new key
    sendKeyId_.store(sealer_.keyId(), std::memory_order_relaxed);
}

void SecureRoom::pump(uint64_t nowMs, const Endpoint* members, size_t count) {
    if (!valid_) return;
    lastNowMs_ = nowMs;
    if (!threaded_) {
        engine_->tick(nowMs, members, count);
        drainEngine();
    } else {
        std::deque<Datagram> out;
        RoomKeys keys;
        bool newKeys = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            nowMs_ = nowMs;
            members_.assign(members, members + count);
            out.swap(out_);
            if (keys_.version != keysVersion_) {
                keys = keys_;
                newKeys = true;
            }
        }
        for (const Datagram& d : out) inner_.sendPacket(d.bytes.data(), static_cast<uint32_t>(d.bytes.size()), d.peer);
        if (newKeys) applyKeys(keys);
    }
    std::lock_guard<std::mutex> lock(statsMutex_);
    openStats_ = opener_.stats();
}

void SecureRoom::threadMain() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stop_) {
        cv_.wait_for(lock, std::chrono::milliseconds(20), [this] { return stop_ || !in_.empty(); });
        if (stop_) break;
        std::deque<Datagram> in;
        in.swap(in_);
        const uint64_t now = nowMs_;
        const std::vector<Endpoint> members = members_;
        lock.unlock();
        // The engine is this thread's alone; only the queues and the published keys are shared
        for (const Datagram& d : in) engine_->onDatagram(d.bytes.data(), d.bytes.size(), d.peer, d.nowMs);
        if (now != 0) engine_->tick(now, members.data(), members.size());
        std::deque<Datagram> produced;
        RoomSecurity::Outgoing o;
        while (engine_->popOutgoing(o)) produced.push_back({o.to, 0, std::move(o.bytes)});
        const RoomKeys& keys = engine_->keys();
        const RoomSecurityStatus status = engine_->status();
        lock.lock();
        for (auto& d : produced) {
            if (out_.size() >= 4 * kMaxQueued) out_.pop_front();
            out_.push_back(std::move(d));
        }
        if (keys.version != keys_.version) keys_ = keys;
        security_ = status;
    }
}

SecureRoomStatus SecureRoom::status() const {
    SecureRoomStatus s;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s.security = security_;
    }
    {
        std::lock_guard<std::mutex> lock(statsMutex_);
        s.open = openStats_;
    }
    s.sealed = sealed_.load(std::memory_order_relaxed);
    s.unsealed = unsealed_.load(std::memory_order_relaxed);
    s.plaintextDropped = plaintextDropped_.load(std::memory_order_relaxed);
    s.controlDropped = controlDropped_.load(std::memory_order_relaxed);
    s.sendKey = sendKeyId_.load(std::memory_order_relaxed);
    s.sealMaxUs = static_cast<double>(sealMaxNs_.load(std::memory_order_relaxed)) / 1000.0;
    s.openMaxUs = static_cast<double>(openMaxNs_.load(std::memory_order_relaxed)) / 1000.0;
    s.sealNs = sealNs_.load(std::memory_order_relaxed);
    s.openNs = openNs_.load(std::memory_order_relaxed);
    s.openedCount = opened_.load(std::memory_order_relaxed);
    return s;
}

}  // namespace jamzero::network
