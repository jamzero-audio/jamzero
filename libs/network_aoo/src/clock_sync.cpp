#include "jamzero/network/clock_sync.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace jamzero::network {

namespace {

constexpr uint8_t kMagic[5] = {'J', 'Z', 'C', 'L', 'K'};
constexpr uint8_t kVersion = 1;
constexpr uint8_t kPing = 0;
constexpr uint8_t kPong = 1;

void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
void put64(uint8_t* p, int64_t v) {
    const auto u = static_cast<uint64_t>(v);
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(u >> (8 * i));
}
uint32_t get32(const uint8_t* p) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(p[i]) << (8 * i);
    return v;
}
int64_t get64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(p[i]) << (8 * i);
    return static_cast<int64_t>(v);
}

}  // namespace

void ReferenceFit::reset() noexcept {
    count_ = next_ = 0;
    locked_ = false;
    rate_ = 1.0;
    fitPpm_ = 0.0;
    error_ = 0;
}

void ReferenceFit::addSample(int64_t localUs, int64_t offsetUs, int64_t rttUs) noexcept {
    s_[next_] = Sample{localUs, offsetUs, rttUs};
    next_ = (next_ + 1) % kSamples;
    count_ = std::min(count_ + 1, kSamples);
    if (count_ < 4) return;

    // Only offsets from short round trips: a long one is more often asymmetric
    int64_t minRtt = INT64_MAX;
    for (size_t i = 0; i < count_; ++i) minRtt = std::min(minRtt, s_[i].rtt);
    const int64_t limit = minRtt + std::max<int64_t>(minRtt / 2, 500);
    // offset = a + b x, x in seconds before the newest sample, y in us around its offset
    double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (size_t i = 0; i < count_; ++i) {
        if (s_[i].rtt > limit) continue;
        const double x = static_cast<double>(s_[i].local - localUs) * 1e-6;
        const double y = static_cast<double>(s_[i].offset - offsetUs);
        n += 1;
        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
    }
    if (n < 4) return;
    const double den = n * sxx - sx * sx;
    if (den <= 1e-9) return;
    const double b = (n * sxy - sx * sy) / den;  // us of offset per second, i.e. ppm
    const double a = (sy - b * sx) / n;
    if (std::fabs(b) > kMaxPpm) return;
    // The offset grows when our clock runs fast: the reference then advances 1 - b per our second
    fitPpm_ = -b;
    const double target = static_cast<double>(localUs) - (static_cast<double>(offsetUs) + a);
    const double rateFit = 1.0 - b * 1e-6;
    if (!locked_) {
        locked_ = true;
        anchorLocal_ = localUs;
        anchorRef_ = target;
        rate_ = rateFit;
        error_ = 0;
        return;
    }
    // Continuous now; the rate closes the remaining error over kSlewSeconds (only the rate is used by ClockSync, but the
    // error keeps it from settling on a fit that is off by a constant)
    const double current = anchorRef_ + static_cast<double>(localUs - anchorLocal_) * rate_;
    const double err = target - current;
    error_ = static_cast<int64_t>(std::llround(err));
    anchorLocal_ = localUs;
    anchorRef_ = std::fabs(err) > 5000.0 ? target : current;  // far off (a new path): take the fit's time
    const double slew = std::fabs(err) > 5000.0 ? 0.0 : err * 1e-6 / kSlewSeconds;
    rate_ = std::clamp(rateFit + slew, 1.0 - kMaxPpm * 1e-6, 1.0 + kMaxPpm * 1e-6);
}

bool isClockDatagram(const uint8_t* data, uint32_t size) noexcept {
    return size == kClockDatagramSize && std::memcmp(data, kMagic, sizeof(kMagic)) == 0;
}

ClockSync::ClockSync(uint32_t instance) noexcept : instance_(instance == 0 ? 1 : instance) {}

ClockSync::Peer* ClockSync::find(const Endpoint& e) noexcept {
    for (Peer& p : peers_) {
        if (p.used && p.addr == e) return &p;
    }
    return nullptr;
}

ClockSync::Peer* ClockSync::add(const Endpoint& e, int64_t nowUs) noexcept {
    if (Peer* p = find(e)) return p;
    for (Peer& p : peers_) {
        if (!p.used) {
            p = Peer{};
            p.used = true;
            p.addr = e;
            p.nextPingUs = nowUs;
            return &p;
        }
    }
    return nullptr;  // full: that node is not followed nor pinged
}

void ClockSync::send(uint8_t type, uint32_t seq, int64_t t1, int64_t t2, const Endpoint& to,
                     IPacketTransport& transport) noexcept {
    uint8_t buf[kClockDatagramSize];
    std::memcpy(buf, kMagic, sizeof(kMagic));
    buf[5] = kVersion;
    buf[6] = type;
    put32(buf + 7, instance_);
    put32(buf + 11, seq);
    put64(buf + 15, t1);
    put64(buf + 23, t2);
    transport.sendPacket(buf, sizeof(buf), to);
}

void ClockSync::onDatagram(const uint8_t* data, uint32_t size, const Endpoint& from, int64_t nowUs,
                           IPacketTransport& transport) noexcept {
    if (!isClockDatagram(data, size) || data[5] != kVersion) return;
    const uint8_t type = data[6];
    const uint32_t instance = get32(data + 7);
    if (instance == 0 || instance == instance_ || type > kPong) return;  // our own echo, or nonsense
    Peer* p = add(from, nowUs);
    if (p) {
        p->instance = instance;
        p->heardUs = nowUs;
    }
    if (type == kPing) {
        send(kPong, get32(data + 11), get64(data + 15), nowUs, from, transport);
        return;
    }
    if (!p) return;
    const int64_t t1 = get64(data + 15);
    const int64_t t2 = get64(data + 23);
    const int64_t rtt = nowUs - t1;
    if (rtt < 0 || rtt > 2000000 || t1 < p->heardUs - 10000000) return;  // not a pong to one of our recent pings
    if (p->bestRtt < 0 || rtt < p->bestRtt) {
        p->bestRtt = rtt;
        p->bestOffset = (t1 + nowUs) / 2 - t2;  // local minus remote at the middle of the trip
    }
}

void ClockSync::pump(int64_t nowUs, const Endpoint* audioPeers, size_t count, IPacketTransport& transport) noexcept {
    for (size_t i = 0; i < count; ++i) {
        if (Peer* p = add(audioPeers[i], nowUs)) p->audioUs = nowUs;
    }
    // A peer neither heard nor in the audio for a while is forgotten
    for (Peer& p : peers_) {
        if (p.used && nowUs - std::max(p.heardUs, p.audioUs) > kPeerTimeoutUs) p.used = false;
    }
    for (Peer& p : peers_) {
        if (!p.used || nowUs < p.nextPingUs) continue;
        send(kPing, ++seq_, nowUs, 0, p.addr, transport);
        p.nextPingUs = nowUs + kPingIntervalUs;
    }

    if (secondStartUs_ == 0) secondStartUs_ = nowUs;
    if (nowUs - secondStartUs_ < 1000000) return;
    secondStartUs_ = nowUs;

    // The reference: the smallest instance among us and the nodes heard recently
    uint32_t ref = instance_;
    for (const Peer& p : peers_) {
        if (p.used && p.instance != 0 && nowUs - p.heardUs < kPeerTimeoutUs && p.instance < ref) ref = p.instance;
    }
    const uint32_t reference = ref == instance_ ? 0 : ref;
    if (reference != reference_) {
        reference_ = reference;
        ++referenceChanges_;
        fit_.reset();
    }
    lastRttUs_ = 0;
    for (Peer& p : peers_) {
        if (p.used && reference_ != 0 && p.instance == reference_ && p.bestRtt >= 0) {
            fit_.addSample(nowUs, p.bestOffset, p.bestRtt);
            lastRttUs_ = p.bestRtt;
        }
        p.bestRtt = -1;
    }
    ratePpb_ = reference_ != 0 && fit_.locked() ? std::llround(fit_.ppm() * 1000.0) : 0;
}

int64_t ClockSync::aooTimeUs(int64_t localUs) noexcept {
    if (aooLastLocal_ == 0) {
        aooTimeUs_ = localUs;
        aooCarry_ = 0;
    } else if (localUs > aooLastLocal_) {
        const int64_t delta = localUs - aooLastLocal_;
        aooCarry_ += delta * ratePpb_;  // a pump's delta (ms) times at most 500000 ppb: far from overflowing
        const int64_t whole = aooCarry_ / 1000000000;
        aooCarry_ -= whole * 1000000000;
        aooTimeUs_ += delta + whole;
    }
    if (localUs > aooLastLocal_) aooLastLocal_ = localUs;
    return aooTimeUs_;
}

ClockSyncStatus ClockSync::status() const noexcept {
    ClockSyncStatus s;
    s.instance = instance_;
    s.reference = reference_ == 0 ? instance_ : reference_;
    s.isReference = reference_ == 0;
    s.locked = reference_ != 0 && fit_.locked();
    s.ppm = s.locked ? fit_.ppm() : 0.0;
    for (const Peer& p : peers_) {
        if (p.used && p.instance != 0) ++s.peers;
    }
    s.rttUs = lastRttUs_;
    s.references = referenceChanges_;
    return s;
}

}  // namespace jamzero::network
