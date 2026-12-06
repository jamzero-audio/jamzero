#include "room_bench.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "jamzero/config/file_source.hpp"
#include "jamzero/network/aoo_session.hpp"
#include "jamzero/node/node_controller.hpp"
#include "jamzero/node/node_host.hpp"
#include "jamzero/node/settings_store.hpp"
#include "jamzero/sim/sim_network.hpp"
#include "jamzero/sim/virtual_audio.hpp"
#include "jamzero/sim/virtual_scheduler.hpp"

namespace jamzero::bench {
namespace {

using domain::Command;
using domain::CommandStatus;

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;

// Audio mode (a stereo line stream, no chain): the network side costs what it costs in Guitar mode
std::string config(int bitDepth) {
    return R"({"schema_version": 1, "device": {"name": "Bench", "mode": "audio"}, "audio": {"sample_rate": 48000, "bit_depth": )" +
           std::to_string(bitDepth) + R"(, "block_frames": 64}})";
}

uint64_t steadyNs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

class ZeroClock final : public IClock {
public:
    uint64_t nowNs() const noexcept override { return 0; }
    uint64_t cycles() const noexcept override { return 0; }
};

// One member on the simulated network; the time it spends on the network is counted
struct Member {
    std::shared_ptr<config::MemoryFileSource> source = std::make_shared<config::MemoryFileSource>();
    sim::SineInput input;
    sim::CaptureOutput output{2, kRate / 10};
    node::NodeHost host{output, kBlock};
    std::unique_ptr<node::NodeController> controller;
    network::Endpoint ep;
    uint64_t pumpNs = 0, sendNs = 0, receiveNs = 0, datagrams = 0;

    Member(sim::SimNetwork& net, const IClock& clock, uint8_t hostId, int bitDepth)
        : input(2, 110.0 * hostId, 0.3, kRate), ep(network::Endpoint::make(10, 0, 0, hostId, 9000)) {
        source->add("config.json", config(bitDepth));
        node::ControllerSettings s;
        s.nodeId = hostId;
        s.instanceId = 0x1000u + hostId;
        s.store = std::make_shared<node::MemorySettingsStore>();
        auto n = std::make_shared<uint32_t>(hostId * 1000u);
        s.random = [n] { return (*n)++; };
        controller = std::make_unique<node::NodeController>(host, input, net.transport(ep), clock, s);
        net.attach(ep, [this](const uint8_t* d, uint32_t size, const network::Endpoint& from) {
            const uint64_t t0 = steadyNs();
            if (auto c = host.current()) c->node->onPacket(d, size, from);
            receiveNs += steadyNs() - t0;
            ++datagrams;
        });
    }
};

struct Totals {
    uint64_t pumpNs, sendNs, receiveNs, datagrams, sealNs, sealed, openNs, opened;
    network::AooSessionProfile aoo;
    node::AudioNode::PumpProfile pump;
};

Totals totals(Member& m) {
    Totals t{m.pumpNs, m.sendNs, m.receiveNs, m.datagrams, 0, 0, 0, 0, {}, {}};
    auto& node = *m.host.current()->node;
    network::SecureRoomStatus sec;
    if (node.securityStatus(sec)) {
        t.sealNs = sec.sealNs;
        t.sealed = sec.sealed;
        t.openNs = sec.openNs;
        t.opened = sec.openedCount;
    }
    if (node.hasSession()) t.aoo = node.session().profile();
    t.pump = node.pumpProfile();
    return t;
}

}  // namespace

bool runRoomBench(int members, double seconds, int bitDepth) {
    members = std::max(2, std::min(4, members));
    sim::VirtualScheduler sched;
    sim::SimNetwork net{sched, 3};
    sim::LinkConfig link;
    link.baseDelayMs = 0.2;
    net.setDefaultLink(link);
    ZeroClock clock;

    std::vector<std::unique_ptr<Member>> m;
    for (int i = 0; i < members; ++i) {
        m.push_back(std::make_unique<Member>(net, clock, static_cast<uint8_t>(i + 1), bitDepth));
        std::string err;
        if (!m.back()->controller->importPackage(m.back()->source, &err)) {
            std::printf("room bench: package refused: %s\n", err.c_str());
            return false;
        }
    }
    if (m[0]->controller->submit(Command::createRoom("Bench")) != CommandStatus::Ok) return false;
    const auto s0 = m[0]->host.current()->node->device().snapshot();
    const std::string code = s0->rooms[static_cast<size_t>(s0->roomIndex)].code;
    for (int i = 1; i < members; ++i) {
        if (m[i]->controller->submit(Command::joinRoom(code)) != CommandStatus::Ok) return false;
    }

    uint64_t block = 0;
    const double blockNs = kBlock * 1e9 / kRate;
    auto run = [&](double secs) {
        for (const uint64_t end = block + static_cast<uint64_t>(secs * kRate / kBlock); block < end; ++block) {
            sched.runUntil(static_cast<uint64_t>(block * blockNs));
            const uint64_t ntp = network::AooSession::ntpFromSeconds(1000.0 + block * blockNs * 1e-9);
            for (auto& d : m) {
                d->host.processAudioBlock();
                if (auto c = d->host.current()) {
                    uint64_t t0 = steadyNs();
                    c->node->networkPump(ntp);
                    d->pumpNs += steadyNs() - t0;
                    t0 = steadyNs();
                    c->node->networkSend();
                    d->sendNs += steadyNs() - t0;
                }
                d->host.collectRetired();
            }
        }
    };
    run(5.0);  // admission, room keys, latency probes
    std::vector<Totals> before;
    for (auto& d : m) before.push_back(totals(*d));
    const uint64_t first = block;
    run(seconds);
    const double blocks = static_cast<double>(block - first);

    static const char* const kNames[] = {"sink heard", "sink idle", "source", "source send", "sink send heard", "sink send idle",
                                         "source msg", "sink msg", "recenter", "events", "session pump"};
    std::printf("ROOMBENCH %d members, %d-bit, %.0f blocks; us per block and member (one block = %.0f us)\n", members, bitDepth, blocks, blockNs / 1000.0);
    for (size_t i = 0; i < m.size(); ++i) {
        const Totals a = before[i], b = totals(*m[i]);
        auto us = [&](uint64_t x, uint64_t y) { return static_cast<double>(y - x) / 1000.0 / blocks; };
        const auto st = m[i]->host.current()->node->session().stats();
        std::printf("ROOMBENCH member %zu: streams %u | pump %.2f send %.2f receive %.2f = %.2f | datagrams in %.2f, sealed %.2f (%.2f us), "
                    "opened %.2f (%.2f us)\n",
                    i + 1, static_cast<unsigned>(st.activeStreams), us(a.pumpNs, b.pumpNs), us(a.sendNs, b.sendNs), us(a.receiveNs, b.receiveNs),
                    us(a.pumpNs + a.sendNs + a.receiveNs, b.pumpNs + b.sendNs + b.receiveNs),
                    static_cast<double>(b.datagrams - a.datagrams) / blocks, static_cast<double>(b.sealed - a.sealed) / blocks,
                    us(a.sealNs, b.sealNs), static_cast<double>(b.opened - a.opened) / blocks, us(a.openNs, b.openNs));
        static const char* const kPump[] = {"clock", "session", "security", "room server", "discovery"};
        std::printf("ROOMBENCH    pump:");
        for (uint32_t p = 0; p < node::AudioNode::kPumpParts; ++p) std::printf(" %s %.2f us;", kPump[p], us(a.pump.ns[p], b.pump.ns[p]));
        std::printf("\n");
        std::printf("ROOMBENCH    aoo:");
        for (uint32_t p = 0; p < network::AooSessionProfile::kParts; ++p) {
            const uint64_t n = b.aoo.calls[p] - a.aoo.calls[p];
            if (n) std::printf(" %s %.2f x = %.2f us;", kNames[p], static_cast<double>(n) / blocks, us(a.aoo.ns[p], b.aoo.ns[p]));
        }
        std::printf("\n");
    }
    return true;
}

}  // namespace jamzero::bench
