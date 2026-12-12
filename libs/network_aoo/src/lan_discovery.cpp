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

void put32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

bool validName(const uint8_t* text, size_t size) noexcept {
    if (size > kLanMaxName) return false;
    for (size_t i = 0; i < size; ++i) {
        if (text[i] < 0x20 || text[i] > 0x7e) return false;
    }
    return true;
}

uint32_t get32(const uint8_t* p) noexcept { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }

}  // namespace

bool isAnnounceableIpv6(const Endpoint& e) noexcept {
    if (!e.isV6() || e.port == 0) return false;
    const auto& a = e.ip6;
    if (a[0] == 0xFF) return false;                          // multicast
    if (a[0] == 0xFE && (a[1] & 0xC0) == 0x80) return false;  // link-local (needs a zone)
    bool zeroTo10 = true;
    for (int i = 0; i < 10; ++i) zeroTo10 &= a[i] == 0;
    if (zeroTo10) return false;  // unspecified, loopback, IPv4-compatible and IPv4-mapped
    return true;
}

bool isLanAnnounce(const uint8_t* data, uint32_t size) noexcept {
    return size >= sizeof(kMagic) && std::memcmp(data, kMagic, sizeof(kMagic)) == 0;
}

size_t encodeLanAnnounce(const LanAnnounce& announce, uint8_t* out, size_t capacity) {
    const size_t room = announce.room.size();
    if (!validRoom(reinterpret_cast<const uint8_t*>(announce.room.data()), room)) return 0;
    const size_t name = announce.name.size();
    if (!validName(reinterpret_cast<const uint8_t*>(announce.name.data()), name)) return 0;
    if (announce.routes.size() > kLanMaxRoutes) return 0;
    for (const auto& r : announce.routes) {
        if (r.sink == 0 || r.sink > 65535) return 0;
    }
    if (announce.addresses.size() > kLanMaxAddresses) return 0;
    for (const auto& a : announce.addresses) {
        if (!isAnnounceableIpv6(a)) return 0;
    }
    const size_t size = kHeader + room + 1 + name + 1 + announce.routes.size() * 6 + 1 + announce.addresses.size() * 18;
    if (capacity < size) return 0;
    std::memcpy(out, kMagic, sizeof(kMagic));
    out[5] = kLanAnnounceVersion;
    put32(out + 6, announce.instance);
    out[10] = static_cast<uint8_t>(room);
    std::memcpy(out + kHeader, announce.room.data(), room);
    uint8_t* p = out + kHeader + room;
    *p++ = static_cast<uint8_t>(name);
    std::memcpy(p, announce.name.data(), name);
    p += name;
    *p++ = static_cast<uint8_t>(announce.routes.size());
    for (const auto& r : announce.routes) {
        put32(p, r.instance);
        p[4] = static_cast<uint8_t>(r.sink >> 8);
        p[5] = static_cast<uint8_t>(r.sink);
        p += 6;
    }
    *p++ = static_cast<uint8_t>(announce.addresses.size());
    for (const auto& a : announce.addresses) {
        std::memcpy(p, a.ip6.data(), 16);
        p[16] = static_cast<uint8_t>(a.port >> 8);
        p[17] = static_cast<uint8_t>(a.port);
        p += 18;
    }
    return size;
}

bool decodeLanAnnounce(const uint8_t* data, uint32_t size, LanAnnounce& out) {
    if (size < kHeader + 3 || size > kLanAnnounceMaxBytes || !isLanAnnounce(data, size)) return false;
    if (data[5] != kLanAnnounceVersion) return false;
    const size_t room = data[10];
    if (kHeader + room + 1 > size || !validRoom(data + kHeader, room)) return false;
    const size_t nameAt = kHeader + room + 1;
    const size_t name = data[kHeader + room];
    if (nameAt + name + 1 > size || !validName(data + nameAt, name)) return false;
    const size_t count = data[nameAt + name];
    const size_t addressesAt = nameAt + name + 1 + count * 6;
    if (count > kLanMaxRoutes || addressesAt + 1 > size) return false;
    const size_t addressCount = data[addressesAt];
    if (addressCount > kLanMaxAddresses || addressesAt + 1 + addressCount * 18 != size) return false;
    std::vector<Endpoint> addresses;
    for (size_t i = 0; i < addressCount; ++i) {
        const uint8_t* a = data + addressesAt + 1 + i * 18;
        const Endpoint e = Endpoint::fromV6(a, static_cast<uint16_t>((uint32_t(a[16]) << 8) | a[17]));
        if (!isAnnounceableIpv6(e)) return false;
        addresses.push_back(e);
    }
    out.instance = get32(data + 6);
    out.room.assign(reinterpret_cast<const char*>(data + kHeader), room);
    out.name.assign(reinterpret_cast<const char*>(data + nameAt), name);
    out.routes.clear();
    const uint8_t* p = data + nameAt + name + 1;
    for (size_t i = 0; i < count; ++i, p += 6) {
        const uint32_t sink = (uint32_t(p[4]) << 8) | p[5];
        if (sink == 0) return false;
        out.routes.push_back({get32(p), sink});
    }
    out.addresses = std::move(addresses);
    return true;
}

LanDiscovery::LanDiscovery(uint32_t instance, std::string room, std::vector<uint32_t> localSinks, uint32_t periodMs, uint32_t timeoutMs,
                           std::string name)
    : instance_(instance), room_(std::move(room)), localSinks_(std::move(localSinks)), slots_(localSinks_.size()), periodMs_(periodMs),
      timeoutMs_(timeoutMs) {
    setName(std::move(name));
}

void LanDiscovery::setName(std::string name) {
    if (name.size() > kLanMaxName) name.resize(kLanMaxName);
    for (char& c : name) {
        if (c < 0x20 || c > 0x7e) c = '?';
    }
    name_ = std::move(name);
}

void LanDiscovery::setAddresses(const std::vector<Endpoint>& addresses) {
    addresses_.clear();
    for (const auto& a : addresses) {
        if (addresses_.size() < kLanMaxAddresses && isAnnounceableIpv6(a)) addresses_.push_back(a);
    }
}

size_t LanDiscovery::announceDue(uint64_t nowMs, uint8_t* out, size_t capacity) {
    if (nowMs < nextAnnounceMs_) return 0;
    nextAnnounceMs_ = nowMs + periodMs_;
    LanAnnounce a{instance_, room_, name_, {}, addresses_};
    for (size_t i = 0; i < slots_.size() && a.routes.size() < kLanMaxRoutes; ++i) {
        if (slots_[i].used && localSinks_[i] != 0) a.routes.push_back({slots_[i].instance, localSinks_[i]});
    }
    return encodeLanAnnounce(a, out, capacity);
}

size_t LanDiscovery::onAnnounce(const LanAnnounce& announce, const Endpoint& from, uint64_t nowMs, Event* events) {
    if (announce.instance == instance_ || announce.room != room_) {
        ++ignored_;
        return 0;
    }
    size_t n = 0;
    Slot* slot = nullptr;
    for (Slot& s : slots_) {
        if (s.used && s.instance == announce.instance) slot = &s;
    }
    if (slot == nullptr) {
        for (Slot& s : slots_) {
            if (!s.used) {
                slot = &s;
                break;
            }
        }
        if (slot == nullptr) {  // no free slot: the newcomer is ignored entirely
            ++ignored_;
            return 0;
        }
        *slot = Slot{true, announce.instance, from, nowMs, 0, announce.name};
        events[n++] = {Event::Kind::Joined, static_cast<size_t>(slot - slots_.data()), from, {}, 0, 0, announce.name};
    } else {
        if (slot->peer != from) {
            events[n++] = {Event::Kind::Moved, static_cast<size_t>(slot - slots_.data()), from, slot->peer, slot->remoteSink, 0, {}};
            slot->peer = from;
        }
        if (slot->name != announce.name) {
            slot->name = announce.name;
            events[n++] = {Event::Kind::Named, static_cast<size_t>(slot - slots_.data()), from, {}, slot->remoteSink, 0, announce.name};
        }
    }
    slot->lastSeenMs = nowMs;

    // The sink the member reserved for us (none if it has no slot for us, or does not receive)
    uint32_t sink = 0;
    for (const auto& r : announce.routes) {
        if (r.instance == instance_) sink = r.sink;
    }
    if (sink != slot->remoteSink) {
        events[n++] = {Event::Kind::Route, static_cast<size_t>(slot - slots_.data()), slot->peer, {}, sink, slot->remoteSink, {}};
        slot->remoteSink = sink;
    }
    return n;
}

bool LanDiscovery::expire(uint64_t nowMs, Event& event) {
    for (Slot& s : slots_) {
        if (s.used && nowMs > s.lastSeenMs + timeoutMs_) {
            event = {Event::Kind::Left, static_cast<size_t>(&s - slots_.data()), s.peer, {}, s.remoteSink, 0, {}};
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
