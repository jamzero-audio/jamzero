#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>
#include <utility>
#include <vector>

#include "jamzero/sim/virtual_scheduler.hpp"
#include "jamzero/network/endpoint.hpp"
#include "jamzero/network/packet_transport.hpp"

namespace jamzero::sim {

// Impairments applied to one direction of a link
struct LinkConfig {
    double baseDelayMs = 1.0;
    double jitterMs = 0.0;             // uniform extra delay in [0, jitterMs]
    double lossRate = 0.0;             // independent packet loss probability
    double burstStartProbability = 0.0;  // chance per packet to enter a loss burst
    double burstMeanLength = 5.0;      // mean number of packets lost per burst
    double duplicateRate = 0.0;
    double reorderRate = 0.0;          // chance a packet is held back by reorderExtraDelayMs
    double reorderExtraDelayMs = 4.0;
    double bandwidthKbps = 0.0;        // 0 = unlimited
    uint32_t queueLimitBytes = 0;      // drop-tail limit when bandwidth is limited; 0 = unlimited
    bool up = true;
};

struct LinkStats {
    uint64_t sent = 0;
    uint64_t delivered = 0;
    uint64_t bytesDelivered = 0;
    uint64_t lostRandom = 0;
    uint64_t lostBurst = 0;
    uint64_t lostQueue = 0;
    uint64_t lostLinkDown = 0;
    uint64_t lostNoReceiver = 0;
    uint64_t duplicated = 0;
    uint64_t reordered = 0;

    uint64_t lostTotal() const { return lostRandom + lostBurst + lostQueue + lostLinkDown + lostNoReceiver; }
};

// Deterministic packet delivery scheduler replacing the UDP socket boundary. A send to 255.255.255.255 reaches every other
// IPv4 endpoint attached on that port, each through its own link (local-network announces). A node may also have an IPv6
// address (addIpv6): its transport sends to IPv6 destinations from it, and what reaches it goes to the node's receiver;
// each family has its own links, so their delay and loss are set apart.
// It carries real AoO datagrams; nothing about the protocol is faked.
// Sending and link changes are serialized by a mutex so a control thread may send while the audio thread delivers.
class SimNetwork {
public:
    using Receiver = std::function<void(const uint8_t*, uint32_t, const network::Endpoint& from)>;

    SimNetwork(VirtualScheduler& scheduler, uint64_t seed);

    // Registers the receive handler for an endpoint
    void attach(const network::Endpoint& endpoint, Receiver receiver);

    // Transport handed to the node that owns `local`
    network::IPacketTransport& transport(const network::Endpoint& local);

    // Gives the node attached at the IPv4 `local` the IPv6 address `v6` too (attach first)
    void addIpv6(const network::Endpoint& local, const network::Endpoint& v6);

    void setDefaultLink(const LinkConfig& config);
    void setLink(const network::Endpoint& from, const network::Endpoint& to, const LinkConfig& config);
    void setLinkUp(const network::Endpoint& from, const network::Endpoint& to, bool up);

    const LinkStats& stats(const network::Endpoint& from, const network::Endpoint& to);
    LinkStats totals() const;

    // Statistics of every link that has carried or been configured for traffic
    std::vector<std::tuple<network::Endpoint, network::Endpoint, LinkStats>> allLinkStats() const;

private:
    struct LinkState {
        LinkConfig config;
        LinkStats stats;
        uint64_t busyUntilNs = 0;
        bool inBurst = false;
    };
    using LinkKey = std::pair<network::Endpoint, network::Endpoint>;

    class NodeTransport final : public network::IPacketTransport {
    public:
        NodeTransport(SimNetwork& net, network::Endpoint local) : net_(net), local_(local) {}
        void sendPacket(const uint8_t* data, uint32_t size, const network::Endpoint& to) noexcept override {
            if (to.isV6() && !hasV6_) return;  // no IPv6 here: as a socket refusing the send
            net_.send(to.isV6() ? local6_ : local_, to, data, size);
        }
        void setIpv6(const network::Endpoint& v6) {
            local6_ = v6;
            hasV6_ = true;
        }

    private:
        SimNetwork& net_;
        network::Endpoint local_;
        network::Endpoint local6_;
        bool hasV6_ = false;
    };

    LinkState& link(const network::Endpoint& from, const network::Endpoint& to);
    void send(const network::Endpoint& from, const network::Endpoint& to, const uint8_t* data, uint32_t size);
    void sendLocked(const network::Endpoint& from, const network::Endpoint& to, const uint8_t* data, uint32_t size);
    void deliver(const network::Endpoint& from, const network::Endpoint& to,
                 const std::shared_ptr<std::vector<uint8_t>>& payload);

    VirtualScheduler& scheduler_;
    mutable std::mutex mutex_;  // guards the links, the transports and the rng; never held while a receiver runs
    DeterministicRng rng_;
    LinkConfig defaultLink_;
    std::map<LinkKey, LinkState> links_;
    std::map<network::Endpoint, Receiver> receivers_;
    std::map<network::Endpoint, std::unique_ptr<NodeTransport>> transports_;
};

}  // namespace jamzero::sim
