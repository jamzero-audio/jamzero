#include "jamzero/network/path_selector.hpp"

#include <cstring>

namespace jamzero::network {

namespace {

constexpr uint8_t kMagic[5] = {'J', 'Z', 'P', 'T', 'H'};
constexpr uint8_t kVersion = 1;
constexpr uint8_t kProbe = 0;
constexpr uint8_t kEcho = 1;

void encode(uint8_t out[kPathDatagramBytes], uint8_t kind, uint64_t nonce) noexcept {
    std::memcpy(out, kMagic, 5);
    out[5] = kVersion;
    out[6] = kind;
    for (int i = 0; i < 8; ++i) out[7 + i] = uint8_t(nonce >> (56 - 8 * i));
}

}  // namespace

bool isPathDatagram(const uint8_t* data, uint32_t size) noexcept {
    return data != nullptr && size == kPathDatagramBytes && std::memcmp(data, kMagic, 5) == 0 && data[5] == kVersion;
}

void PathSelector::Path::clearMeasurements() noexcept {
    for (size_t i = 0; i < kPending; ++i) pendingNonce[i] = 0;
    for (size_t i = 0; i < kBuckets; ++i) {
        bucketMin[i] = 0;
        bucketSecond[i] = -1;
    }
    pendingNext = 0;
    lastEchoUs = -1;
    firstProbeUs = -1;
}

int64_t PathSelector::Path::rtt(int64_t nowUs, int64_t windowUs) const noexcept {
    const int64_t second = nowUs / 1000000;
    const int64_t seconds = windowUs / 1000000;
    int64_t best = -1;
    for (size_t i = 0; i < kBuckets; ++i) {
        if (bucketMin[i] <= 0 || bucketSecond[i] <= second - seconds || bucketSecond[i] > second) continue;
        if (best < 0 || bucketMin[i] < best) best = bucketMin[i];
    }
    return best;
}

PathSelector::PathSelector(IPacketTransport& inner, uint64_t seed, PathSelectorConfig config)
    : inner_(inner), config_(config), rng_(seed ^ 0x9E3779B97F4A7C15ull) {
    if (config_.windowUs > int64_t(kBuckets) * 1000000) config_.windowUs = int64_t(kBuckets) * 1000000;
    if (config_.windowUs < 1000000) config_.windowUs = 1000000;
}

uint64_t PathSelector::nextRandom() noexcept {
    // splitmix64: nonces only have to be unpredictable to someone off the path, and never 0 (an empty slot)
    uint64_t z = (rng_ += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return z != 0 ? z : 1;
}

PathSelector::Member* PathSelector::find(const Endpoint& identity) noexcept {
    for (auto& m : members_) {
        if (m.used && m.identity == identity) return &m;
    }
    return nullptr;
}

const PathSelector::Member* PathSelector::find(const Endpoint& identity) const noexcept {
    for (const auto& m : members_) {
        if (m.used && m.identity == identity) return &m;
    }
    return nullptr;
}

bool PathSelector::setPaths(const Endpoint& identity, const Endpoint* others, size_t count) noexcept {
    Member* m = find(identity);
    if (!m) {
        for (auto& candidate : members_) {
            if (!candidate.used) {
                m = &candidate;
                break;
            }
        }
        if (!m) return false;
        *m = Member{};
        m->used = true;
        m->identity = identity;
        m->path[0].address = identity;
        m->path[0].clearMeasurements();
        m->paths = 1;
    }
    // The same paths again (each announce repeats them): nothing changes, a switch being held keeps its time
    {
        Endpoint wanted[kMaxPaths];
        size_t w = 0;
        for (size_t i = 0; i < count && w < kMaxPaths - 1; ++i) {
            bool repeated = others[i] == identity;
            for (size_t j = 0; j < w && !repeated; ++j) repeated = wanted[j] == others[i];
            if (!repeated) wanted[w++] = others[i];
        }
        bool same = w + 1 == m->paths;
        for (size_t i = 0; same && i < w; ++i) same = m->path[i + 1].address == wanted[i];
        if (same) return true;
    }
    const Endpoint activeAddress = m->path[m->active].address;
    Path next[kMaxPaths];
    next[0] = m->path[0];
    size_t n = 1;
    for (size_t i = 0; i < count && n < kMaxPaths; ++i) {
        bool repeated = others[i] == identity;
        for (size_t j = 0; j < n && !repeated; ++j) repeated = next[j].address == others[i];
        if (repeated) continue;
        next[n] = Path{};
        next[n].address = others[i];
        next[n].clearMeasurements();
        for (size_t j = 1; j < m->paths; ++j) {
            if (m->path[j].address == others[i]) next[n] = m->path[j];
        }
        ++n;
    }
    m->active = 0;
    for (size_t i = 0; i < n; ++i) {
        m->path[i] = next[i];
        if (next[i].address == activeAddress) m->active = i;
    }
    m->paths = n;
    m->candidate = kMaxPaths;
    return true;
}

void PathSelector::removeMember(const Endpoint& identity) noexcept {
    if (Member* m = find(identity)) m->used = false;
}

Endpoint PathSelector::activePath(const Endpoint& identity) const noexcept {
    const Member* m = find(identity);
    return m ? m->path[m->active].address : identity;
}

void PathSelector::sendPacket(const uint8_t* data, uint32_t size, const Endpoint& to) noexcept {
    const Member* m = find(to);
    inner_.sendPacket(data, size, m ? m->path[m->active].address : to);
}

bool PathSelector::onDatagram(const uint8_t* data, uint32_t size, Endpoint& from, int64_t nowUs) noexcept {
    if (isPathDatagram(data, size)) {
        uint64_t nonce = 0;
        for (int i = 0; i < 8; ++i) nonce = (nonce << 8) | data[7 + i];
        if (data[6] == kProbe) {
            // Answered to the address it came from (the path being measured), at most echoesPerSecond a second
            const int64_t second = nowUs / 1000000;
            if (second != echoSecond_) {
                echoSecond_ = second;
                echoesThisSecond_ = 0;
            }
            if (echoesThisSecond_ < config_.echoesPerSecond) {
                ++echoesThisSecond_;
                uint8_t echo[kPathDatagramBytes];
                encode(echo, kEcho, nonce);
                inner_.sendPacket(echo, sizeof(echo), from);
                ++echoesSent_;
            }
        } else if (data[6] == kEcho && nonce != 0) {
            for (auto& m : members_) {
                if (!m.used) continue;
                for (size_t p = 0; p < m.paths; ++p) {
                    Path& path = m.path[p];
                    if (path.address != from) continue;
                    for (size_t k = 0; k < kPending; ++k) {
                        if (path.pendingNonce[k] != nonce) continue;
                        path.pendingNonce[k] = 0;
                        const int64_t rtt = nowUs - path.pendingAt[k];
                        if (rtt <= 0) break;
                        const int64_t second = nowUs / 1000000;
                        const size_t slot = size_t(second % int64_t(kBuckets));
                        if (path.bucketSecond[slot] != second) {
                            path.bucketSecond[slot] = second;
                            path.bucketMin[slot] = 0;
                        }
                        if (path.bucketMin[slot] == 0 || rtt < path.bucketMin[slot]) path.bucketMin[slot] = rtt;
                        path.lastEchoUs = nowUs;
                        break;
                    }
                }
            }
        }
        return true;
    }
    for (const auto& m : members_) {
        if (!m.used) continue;
        for (size_t p = 1; p < m.paths; ++p) {
            if (m.path[p].address == from) {
                from = m.identity;
                return false;
            }
        }
    }
    return false;
}

void PathSelector::probe(Path& path, int64_t nowUs) noexcept {
    const uint64_t nonce = nextRandom();
    path.pendingNonce[path.pendingNext] = nonce;
    path.pendingAt[path.pendingNext] = nowUs;
    path.pendingNext = (path.pendingNext + 1) % kPending;
    if (path.firstProbeUs < 0) path.firstProbeUs = nowUs;
    uint8_t out[kPathDatagramBytes];
    encode(out, kProbe, nonce);
    inner_.sendPacket(out, sizeof(out), path.address);
    ++probesSent_;
}

void PathSelector::choose(Member& m, int64_t nowUs) noexcept {
    // Dead: echoed once and no more, or never echoed for the loss time while the member echoes on another path
    bool anyEcho = false;
    for (size_t p = 0; p < m.paths; ++p) anyEcho |= m.path[p].lastEchoUs >= 0;
    if (!anyEcho) return;  // a member without probes (an older node): its identity stays
    const auto dead = [&](const Path& p) {
        if (p.lastEchoUs >= 0) return !p.alive(nowUs, config_.lossUs);
        return p.firstProbeUs >= 0 && nowUs - p.firstProbeUs > config_.lossUs;
    };
    size_t best = kMaxPaths;
    int64_t bestRtt = -1;
    for (size_t p = 0; p < m.paths; ++p) {
        if (p == m.active || !m.path[p].alive(nowUs, config_.lossUs)) continue;
        const int64_t r = m.path[p].rtt(nowUs, config_.windowUs);
        if (r > 0 && (bestRtt < 0 || r < bestRtt)) {
            best = p;
            bestRtt = r;
        }
    }
    if (best == kMaxPaths) {
        m.candidate = kMaxPaths;
        // Every path dead (the member restarted without probes, or its IPv6 went away): back to its identity, the
        // address AoO and the room know, whatever it answers
        if (m.active != 0 && dead(m.path[m.active])) {
            m.active = 0;
            ++m.switches;
        }
        return;
    }
    if (dead(m.path[m.active])) {
        m.active = best;
        m.candidate = kMaxPaths;
        ++m.switches;
        return;
    }
    const int64_t activeRtt = m.path[m.active].rtt(nowUs, config_.windowUs);
    if (activeRtt <= 0 || bestRtt + config_.marginUs > activeRtt) {
        m.candidate = kMaxPaths;
        return;
    }
    if (m.candidate != best) {
        m.candidate = best;
        m.candidateSince = nowUs;
        return;
    }
    if (nowUs - m.candidateSince >= config_.stableUs) {
        m.active = best;
        m.candidate = kMaxPaths;
        ++m.switches;
    }
}

void PathSelector::pump(int64_t nowUs) noexcept {
    const bool probeNow = lastProbeUs_ < 0 || nowUs - lastProbeUs_ >= config_.probeIntervalUs;
    if (probeNow) lastProbeUs_ = nowUs;
    for (auto& m : members_) {
        if (!m.used || m.paths < 2) continue;  // one path: nothing to choose, nothing sent
        if (probeNow) {
            for (size_t p = 0; p < m.paths; ++p) probe(m.path[p], nowUs);
        }
        choose(m, nowUs);
    }
}

size_t PathSelector::status(MemberStatus* out, size_t max) const noexcept {
    size_t n = 0;
    // The pump's time is not kept: aliveness is read against the newest echo of all
    int64_t now = 0;
    for (const auto& m : members_) {
        for (size_t p = 0; m.used && p < m.paths; ++p) {
            if (m.path[p].lastEchoUs > now) now = m.path[p].lastEchoUs;
        }
    }
    if (lastProbeUs_ > now) now = lastProbeUs_;
    for (const auto& m : members_) {
        if (!m.used || n == max) continue;
        MemberStatus& s = out[n++];
        s.identity = m.identity;
        s.paths = m.paths;
        s.active = m.active;
        s.switches = m.switches;
        for (size_t p = 0; p < m.paths; ++p) {
            s.path[p].address = m.path[p].address;
            s.path[p].rttUs = m.path[p].rtt(now, config_.windowUs);
            s.path[p].alive = m.path[p].alive(now, config_.lossUs);
        }
    }
    return n;
}

}  // namespace jamzero::network
