#include "jamzero/network/lan_discovery.hpp"

#include <cstring>
#include <utility>

namespace jamzero::network {
namespace {

constexpr uint8_t kMagic[5] = {'J', 'Z', 'L', 'A', 'N'};
constexpr size_t kHeader = 5 + 1 + 4 + 1;
constexpr size_t kMaxRoom = 32;

// Room ids as the package allows them
bool validRoom(const uint8_t* text, size_t size) noexcept {
    if (size == 0 || size > kMaxRoom) return false;
    for (size_t i = 0; i < size; ++i) {
        const uint8_t c = text[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

}  // namespace

bool isLanAnnounce(const uint8_t* data, uint32_t size) noexcept {
    return size >= sizeof(kMagic) && std::memcmp(data, kMagic, sizeof(kMagic)) == 0;
}

size_t encodeLanAnnounce(const LanAnnounce& announce, uint8_t* out, size_t capacity) {
    const size_t room = announce.room.size();
    if (!validRoom(reinterpret_cast<const uint8_t*>(announce.room.data()), room)) return 0;
    const size_t size = kHeader + room;
    if (capacity < size) return 0;
    std::memcpy(out, kMagic, sizeof(kMagic));
    out[5] = kLanAnnounceVersion;
    out[6] = static_cast<uint8_t>(announce.instance >> 24);
    out[7] = static_cast<uint8_t>(announce.instance >> 16);
    out[8] = static_cast<uint8_t>(announce.instance >> 8);
    out[9] = static_cast<uint8_t>(announce.instance);
    out[10] = static_cast<uint8_t>(room);
    std::memcpy(out + kHeader, announce.room.data(), room);
    return size;
}

bool decodeLanAnnounce(const uint8_t* data, uint32_t size, LanAnnounce& out) {
    if (size < kHeader || size > kLanAnnounceMaxBytes || !isLanAnnounce(data, size)) return false;
    if (data[5] != kLanAnnounceVersion) return false;
    const size_t room = data[10];
    if (kHeader + room != size || !validRoom(data + kHeader, room)) return false;
    out.instance = (uint32_t(data[6]) << 24) | (uint32_t(data[7]) << 16) | (uint32_t(data[8]) << 8) | data[9];
    out.room.assign(reinterpret_cast<const char*>(data + kHeader), room);
    return true;
}

LanDiscovery::LanDiscovery(uint32_t instance, std::string room, size_t slots, uint32_t periodMs, uint32_t timeoutMs)
    : instance_(instance), room_(std::move(room)), slots_(slots), periodMs_(periodMs), timeoutMs_(timeoutMs) {}

size_t LanDiscovery::announceDue(uint64_t nowMs, uint8_t* out, size_t capacity) {
    if (nowMs < nextAnnounceMs_) return 0;
    nextAnnounceMs_ = nowMs + periodMs_;
    return encodeLanAnnounce(LanAnnounce{instance_, room_}, out, capacity);
}

bool LanDiscovery::onAnnounce(const LanAnnounce& announce, const Endpoint& from, uint64_t nowMs, Event& event) {
    if (announce.instance == instance_ || announce.room != room_) {
        ++ignored_;
        return false;
    }
    for (Slot& s : slots_) {
        if (s.used && s.instance == announce.instance) {
            s.lastSeenMs = nowMs;
            if (s.peer == from) return false;
            // Same node at a new address (a new lease): the caller moves the stream
            event = {Event::Kind::Moved, static_cast<size_t>(&s - slots_.data()), from, s.peer};
            s.peer = from;
            return true;
        }
    }
    for (Slot& s : slots_) {
        if (!s.used) {
            s = Slot{true, announce.instance, from, nowMs};
            event = {Event::Kind::Joined, static_cast<size_t>(&s - slots_.data()), from, {}};
            return true;
        }
    }
    ++ignored_;
    return false;
}

bool LanDiscovery::expire(uint64_t nowMs, Event& event) {
    for (Slot& s : slots_) {
        if (s.used && nowMs > s.lastSeenMs + timeoutMs_) {
            event = {Event::Kind::Left, static_cast<size_t>(&s - slots_.data()), s.peer, {}};
            s = Slot{};
            return true;
        }
    }
    return false;
}

size_t LanDiscovery::members() const noexcept {
    size_t n = 0;
    for (const Slot& s : slots_) n += s.used ? 1 : 0;
    return n;
}

}  // namespace jamzero::network
