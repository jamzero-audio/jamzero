#include "jamzero/network/secure_room.hpp"

#include "jamzero/network/profiling.hpp"

#include <chrono>
#include <cstring>

namespace jamzero::network {

namespace {

void (*gThreadHook)() = nullptr;
constexpr size_t kMaxQueued = 64;
constexpr uint8_t kSharedMagic[3] = {'J', 'Z', 'M'};
constexpr uint8_t kSharedVersion = 1;

uint64_t steadyNs() {
    if (!profiling()) return 0;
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
    : inner_(inner),
      threaded_(threaded),
      engine_(std::make_unique<RoomSecurity>(config)),
      memberId_(config.memberId),
      held_(std::make_unique<std::array<Held, kMaxBatch>>()) {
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

void SecureRoom::sendPacket(const uint8_t* data, uint32_t size, const Endpoint& to) noexcept {
    if (batching_ && size <= kMaxBatchBytes) {
        if (heldCount_ == kMaxBatch) endBatch(), batching_ = true;
        Held& h = (*held_)[heldCount_++];
        h.to = to;
        h.size = size;
        h.member = memberAt(to);
        h.sent = false;
        std::memcpy(h.bytes, data, size);
        return;
    }
    sendToAll(data, size, &to, 1);
}

uint64_t SecureRoom::memberAt(const Endpoint& ep) const noexcept {
    for (size_t i = 0; i < memberCount_; ++i) {
        if (members_[i].endpoint == ep) return members_[i].id;
    }
    return 0;
}

void SecureRoom::endBatch() noexcept {
    batching_ = false;
    auto& held = *held_;
    const size_t count = heldCount_;
    heldCount_ = 0;
    for (size_t i = 0; i < count; ++i) {
        Held& a = held[i];
        if (a.sent) continue;
        a.sent = true;
        // The datagrams like this one, to other members: one envelope for all
        Endpoint to[kMaxBatch];
        size_t n = 0;
        size_t w = 5;  // "JZM", version, count
        bool fits = a.member != 0;
        if (fits) {
            to[n++] = a.to;
            for (int b = 0; b < 8; ++b) shared_[w + b] = static_cast<uint8_t>(a.member >> (56 - 8 * b));
            shared_[w + 8] = 0;
            w += 9;
        }
        for (size_t j = i + 1; fits && j < count; ++j) {
            Held& b = held[j];
            if (b.sent || b.member == 0 || b.size != a.size) continue;
            bool duplicate = false;
            for (size_t k = 0; k < n; ++k) duplicate = duplicate || to[k] == b.to;
            if (duplicate) continue;
            // Compared 16 bytes at a time (a byte loop cost more than the seal it saves on the P4); the bytes that differ
            // are written as patches straight after the entry
            const size_t entry = w;
            size_t diffs = 0;
            w += 9;
            for (uint32_t o = 0; o < a.size && diffs <= kMaxPatches; o += 16) {
                const uint32_t len = a.size - o < 16 ? a.size - o : 16;
                if (std::memcmp(a.bytes + o, b.bytes + o, len) == 0) continue;
                for (uint32_t k = o; k < o + len; ++k) {
                    if (a.bytes[k] == b.bytes[k]) continue;
                    if (++diffs > kMaxPatches) break;
                    shared_[w++] = static_cast<uint8_t>(k >> 8);
                    shared_[w++] = static_cast<uint8_t>(k);
                    shared_[w++] = b.bytes[k];
                }
            }
            if (diffs > kMaxPatches || w + a.size > kEnvelopeMaxBytes - kEnvelopeOverhead) {
                w = entry;
                continue;
            }
            for (int k = 0; k < 8; ++k) shared_[entry + k] = static_cast<uint8_t>(b.member >> (56 - 8 * k));
            shared_[entry + 8] = static_cast<uint8_t>(diffs);
            b.sent = true;
            to[n++] = b.to;
        }
        if (n < 2) {
            sendToAll(a.bytes, a.size, &a.to, 1);
            continue;
        }
        std::memcpy(shared_, kSharedMagic, 3);
        shared_[3] = kSharedVersion;
        shared_[4] = static_cast<uint8_t>(n);
        std::memcpy(shared_ + w, a.bytes, a.size);
        w += a.size;
        sharedEnvelopes_.fetch_add(1, std::memory_order_relaxed);
        sharedSends_.fetch_add(n, std::memory_order_relaxed);
        sendToAll(shared_, static_cast<uint32_t>(w), to, n);
    }
}

// A shared envelope's plaintext in `data` -> the datagram meant for this member, in place; false if it holds none
bool SecureRoom::unshare(uint8_t* data, size_t& size) noexcept {
    if (size < 5 || data[3] != kSharedVersion) return false;
    const size_t count = data[4];
    size_t r = 5;
    size_t mine = 0;
    bool found = false;
    for (size_t e = 0; e < count; ++e) {
        if (r + 9 > size) return false;
        uint64_t id = 0;
        for (int b = 0; b < 8; ++b) id = (id << 8) | data[r + b];
        const size_t patches = data[r + 8];
        if (id == memberId_ && !found) {
            found = true;
            mine = r;
        }
        r += 9 + 3 * patches;
        if (r > size) return false;
    }
    if (!found) {
        sharedNotForUs_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const size_t length = size - r;
    const size_t patches = data[mine + 8];
    uint8_t patch[3 * 255];
    std::memcpy(patch, data + mine + 9, 3 * patches);
    std::memmove(data, data + r, length);
    for (size_t p = 0; p < patches; ++p) {
        const size_t o = (static_cast<size_t>(patch[3 * p]) << 8) | patch[3 * p + 1];
        if (o >= length) return false;
        data[o] = patch[3 * p + 2];
    }
    size = length;
    return true;
}

void SecureRoom::sendToAll(const uint8_t* data, uint32_t size, const Endpoint* to, size_t count) noexcept {
    const uint64_t t0 = steadyNs();
    const size_t n = sealer_.seal(data, size, buffer_, sizeof(buffer_));
    if (n == 0) {
        unsealed_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (t0 != 0) {
        const uint64_t dt = steadyNs() - t0;
        keepMax(sealMaxNs_, dt);
        sealNs_.fetch_add(dt, std::memory_order_relaxed);
    }
    sealed_.fetch_add(1, std::memory_order_relaxed);
    for (size_t i = 0; i < count; ++i) inner_.sendPacket(buffer_, static_cast<uint32_t>(n), to[i]);
}

SecureRoom::Inbound SecureRoom::receive(const uint8_t* data, uint32_t size, const Endpoint& from, uint64_t nowMs, uint8_t* out,
                                        size_t capacity, size_t& outSize) noexcept {
    outSize = 0;
    if (isEnvelope(data, size)) {
        const uint64_t t0 = steadyNs();
        const EnvelopeOpener::Result r = opener_.open(data, size, out, capacity, outSize, nowMs);
        const uint64_t dt = t0 != 0 ? steadyNs() - t0 : 0;
        if (t0 != 0) openNs_.fetch_add(dt, std::memory_order_relaxed);
        if (r != EnvelopeOpener::Result::Ok) return Inbound::Dropped;
        if (t0 != 0) keepMax(openMaxNs_, dt);
        opened_.fetch_add(1, std::memory_order_relaxed);
        if (outSize >= 3 && std::memcmp(out, kSharedMagic, 3) == 0 && !unshare(out, outSize)) {
            outSize = 0;
            return Inbound::Dropped;
        }
        return Inbound::Opened;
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
    members_ = keys.members;
    memberCount_ = keys.memberCount;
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
            beaconTo_.assign(members, members + count);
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
        const std::vector<Endpoint> members = beaconTo_;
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
    s.shared = sharedEnvelopes_.load(std::memory_order_relaxed);
    s.sharedSends = sharedSends_.load(std::memory_order_relaxed);
    s.sharedNotForUs = sharedNotForUs_.load(std::memory_order_relaxed);
    return s;
}

}  // namespace jamzero::network
