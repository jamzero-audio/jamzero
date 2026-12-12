#include "jamzero/sim/sim_network.hpp"

#include <algorithm>

namespace jamzero::sim {

namespace {
constexpr double kNsPerMs = 1e6;

uint64_t msToNs(double ms) { return static_cast<uint64_t>(ms * kNsPerMs + 0.5); }
}  // namespace

SimNetwork::SimNetwork(VirtualScheduler& scheduler, uint64_t seed) : scheduler_(scheduler), rng_(seed) {}

void SimNetwork::attach(const network::Endpoint& endpoint, Receiver receiver) {
    std::lock_guard<std::mutex> lock(mutex_);
    receivers_[endpoint] = std::move(receiver);
}

network::IPacketTransport& SimNetwork::transport(const network::Endpoint& local) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& slot = transports_[local];
    if (!slot) slot = std::make_unique<NodeTransport>(*this, local);
    return *slot;
}

void SimNetwork::addIpv6(const network::Endpoint& local, const network::Endpoint& v6) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = receivers_.find(local);
    if (it != receivers_.end()) receivers_[v6] = it->second;
    auto& slot = transports_[local];
    if (!slot) slot = std::make_unique<NodeTransport>(*this, local);
    slot->setIpv6(v6);
}

void SimNetwork::setDefaultLink(const LinkConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    defaultLink_ = config;
    // Links that were created lazily before keep their own configuration
}

void SimNetwork::setLink(const network::Endpoint& from, const network::Endpoint& to, const LinkConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    link(from, to).config = config;
}

void SimNetwork::setLinkUp(const network::Endpoint& from, const network::Endpoint& to, bool up) {
    std::lock_guard<std::mutex> lock(mutex_);
    link(from, to).config.up = up;
}

SimNetwork::LinkState& SimNetwork::link(const network::Endpoint& from, const network::Endpoint& to) {
    auto it = links_.find({from, to});
    if (it == links_.end()) {
        LinkState state;
        state.config = defaultLink_;
        it = links_.emplace(LinkKey{from, to}, state).first;
    }
    return it->second;
}

const LinkStats& SimNetwork::stats(const network::Endpoint& from, const network::Endpoint& to) {
    std::lock_guard<std::mutex> lock(mutex_);
    return link(from, to).stats;
}

LinkStats SimNetwork::totals() const {
    std::lock_guard<std::mutex> lock(mutex_);
    LinkStats t;
    for (const auto& [key, state] : links_) {
        const LinkStats& s = state.stats;
        t.sent += s.sent;
        t.delivered += s.delivered;
        t.bytesDelivered += s.bytesDelivered;
        t.lostRandom += s.lostRandom;
        t.lostBurst += s.lostBurst;
        t.lostQueue += s.lostQueue;
        t.lostLinkDown += s.lostLinkDown;
        t.lostNoReceiver += s.lostNoReceiver;
        t.duplicated += s.duplicated;
        t.reordered += s.reordered;
    }
    return t;
}

std::vector<std::tuple<network::Endpoint, network::Endpoint, LinkStats>> SimNetwork::allLinkStats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::tuple<network::Endpoint, network::Endpoint, LinkStats>> out;
    for (const auto& [key, state] : links_) out.emplace_back(key.first, key.second, state.stats);
    return out;
}

void SimNetwork::send(const network::Endpoint& from, const network::Endpoint& to, const uint8_t* data,
                      uint32_t size) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (to.isV4() && to.ipv4 == 0xFFFFFFFFu) {
        // Limited broadcast: every other endpoint attached on that port gets a copy through its own link
        for (const auto& entry : receivers_) {
            if (entry.first.isV4() && entry.first.port == to.port && entry.first != from) {
                sendLocked(from, entry.first, data, size);
            }
        }
        return;
    }
    sendLocked(from, to, data, size);
}

void SimNetwork::sendLocked(const network::Endpoint& from, const network::Endpoint& to, const uint8_t* data, uint32_t size) {
    LinkState& ls = link(from, to);
    const LinkConfig& cfg = ls.config;
    const uint64_t now = scheduler_.nowNs();
    ++ls.stats.sent;

    if (!cfg.up) {
        ++ls.stats.lostLinkDown;
        return;
    }

    // Gilbert-style burst loss
    if (cfg.burstStartProbability > 0.0) {
        if (!ls.inBurst && rng_.uniform() < cfg.burstStartProbability) ls.inBurst = true;
        if (ls.inBurst) {
            if (rng_.uniform() < 1.0 / std::max(cfg.burstMeanLength, 1.0)) ls.inBurst = false;
            ++ls.stats.lostBurst;
            return;
        }
    }
    if (cfg.lossRate > 0.0 && rng_.uniform() < cfg.lossRate) {
        ++ls.stats.lostRandom;
        return;
    }

    // Bandwidth limit with a drop-tail queue
    uint64_t departNs = now;
    if (cfg.bandwidthKbps > 0.0) {
        const uint64_t backlogNs = ls.busyUntilNs > now ? ls.busyUntilNs - now : 0;
        const double backlogBytes = static_cast<double>(backlogNs) * cfg.bandwidthKbps / 8e6;
        if (cfg.queueLimitBytes > 0 && backlogBytes + size > cfg.queueLimitBytes) {
            ++ls.stats.lostQueue;
            return;
        }
        const uint64_t serializationNs = static_cast<uint64_t>(static_cast<double>(size) * 8.0 * 1e6 / cfg.bandwidthKbps);
        ls.busyUntilNs = std::max(now, ls.busyUntilNs) + serializationNs;
        departNs = ls.busyUntilNs;
    }

    double delayMs = cfg.baseDelayMs;
    if (cfg.jitterMs > 0.0) delayMs += cfg.jitterMs * rng_.uniform();
    if (cfg.reorderRate > 0.0 && rng_.uniform() < cfg.reorderRate) {
        delayMs += cfg.reorderExtraDelayMs;
        ++ls.stats.reordered;
    }

    auto payload = std::make_shared<std::vector<uint8_t>>(data, data + size);
    const uint64_t at = departNs + msToNs(delayMs);
    scheduler_.schedule(at, [this, from, to, payload] { deliver(from, to, payload); });

    if (cfg.duplicateRate > 0.0 && rng_.uniform() < cfg.duplicateRate) {
        ++ls.stats.duplicated;
        const uint64_t dupAt = at + msToNs(rng_.uniform());
        scheduler_.schedule(dupAt, [this, from, to, payload] { deliver(from, to, payload); });
    }
}

void SimNetwork::deliver(const network::Endpoint& from, const network::Endpoint& to,
                         const std::shared_ptr<std::vector<uint8_t>>& payload) {
    const Receiver* receiver = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        LinkState& ls = link(from, to);
        const auto it = receivers_.find(to);
        if (it == receivers_.end()) {
            ++ls.stats.lostNoReceiver;
            return;
        }
        ++ls.stats.delivered;
        ls.stats.bytesDelivered += payload->size();
        receiver = &it->second;  // receivers are only added while the simulator is built
    }
    (*receiver)(payload->data(), static_cast<uint32_t>(payload->size()), from);
}

}  // namespace jamzero::sim
