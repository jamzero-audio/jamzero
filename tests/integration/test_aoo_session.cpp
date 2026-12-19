#include <doctest.h>

#include <cmath>
#include <vector>

#include "jamzero/clock.hpp"
#include "jamzero/sim/sim_network.hpp"
#include "jamzero/sim/virtual_scheduler.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/network/aoo_session.hpp"
#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/signals.hpp"
#include "test_helpers.hpp"

using namespace jamzero;
using namespace jamzero::network;
namespace tk = jamzero::testkit;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;

// Two real AoO sessions (source -> sink) joined by the simulated network and driven block by block
struct Pair {
    sim::VirtualScheduler sched;
    sim::SimNetwork net;
    Endpoint epA = Endpoint::make(10, 0, 0, 1, 9000);
    Endpoint epB = Endpoint::make(10, 0, 0, 2, 9000);
    std::unique_ptr<AooSession> a, b;
    tk::Signal received, receivedRight;  // the sink's first and second channels
    const tk::Signal* inputRight = nullptr;  // the source's second channel, when it has two
    uint32_t txChannels, rxChannels;
    uint64_t invalidBlocks = 0;

    Pair(AooSessionConfig cfg, const sim::LinkConfig& link, uint64_t seed = 1, uint32_t txCh = 1, uint32_t rxCh = 1)
        : net(sched, seed), txChannels(txCh), rxChannels(rxCh) {
        initAooRuntime(4u << 20);
        net.setDefaultLink(link);
        cfg.sampleRate = kRate;
        cfg.blockFrames = kBlock;
        a = std::make_unique<AooSession>(cfg, net.transport(epA));
        b = std::make_unique<AooSession>(cfg, net.transport(epB));
        net.attach(epA, [this](const uint8_t* d, uint32_t n, const Endpoint& from) { a->onPacket(d, n, from); });
        net.attach(epB, [this](const uint8_t* d, uint32_t n, const Endpoint& from) { b->onPacket(d, n, from); });
        REQUIRE(a->addSendStream(1, txChannels));
        REQUIRE(a->addDestination(1, epB, 1));
        REQUIRE(b->addReceiveStream(1, rxChannels));
        REQUIRE(a->start());
        REQUIRE(b->start());
    }

    // Streams `input` and collects the sink output; returns frames produced
    void run(const tk::Signal& input) { run(input, 0, input.size() / kBlock); }
    // Blocks [first, last) of `input` (a run in several steps keeps the clock going)
    void run(const tk::Signal& input, size_t first, size_t last) {
        const double blockNs = kBlock * 1e9 / kRate;
        testing::Buf tx(txChannels, kBlock), rx(rxChannels, kBlock);
        const size_t blocks = last;
        for (size_t k = first; k < blocks; ++k) {
            sched.runUntil(static_cast<uint64_t>(k * blockNs));
            std::copy(input.begin() + k * kBlock, input.begin() + (k + 1) * kBlock, tx.ch(0).begin());
            if (txChannels > 1) {
                const tk::Signal& right = inputRight ? *inputRight : input;
                std::copy(right.begin() + k * kBlock, right.begin() + (k + 1) * kBlock, tx.ch(1).begin());
            }
            a->pushSendBlock(1, tx.cblock());

            AudioBlock out = rx.block();
            bool valid = false;
            if (b->popReceiveBlock(1, out, valid)) {
                if (!valid) ++invalidBlocks;
                received.insert(received.end(), rx.ch(0).begin(), rx.ch(0).end());
                if (rxChannels > 1) receivedRight.insert(receivedRight.end(), rx.ch(1).begin(), rx.ch(1).end());
            } else {
                received.insert(received.end(), kBlock, 0.0f);
                if (rxChannels > 1) receivedRight.insert(receivedRight.end(), kBlock, 0.0f);
            }
            const uint64_t ntp = AooSession::ntpFromSeconds(1000.0 + k * blockNs * 1e-9);
            a->pump(ntp);
            a->sendPending();
            b->pump(ntp);
            b->sendPending();
        }
        if (last == input.size() / kBlock) sched.runUntil(static_cast<uint64_t>(blocks * blockNs) + 100000000ull);
    }
};

sim::LinkConfig idealLink(double delayMs = 1.0) {
    sim::LinkConfig l;
    l.baseDelayMs = delayMs;
    return l;
}

// Finds the delay and returns the largest error between the aligned signals
double alignedError(const tk::Signal& sent, const tk::Signal& got, int64_t& lag) {
    lag = tk::bestLag(sent, got, 4000);
    REQUIRE(lag >= 0);
    double err = 0.0;
    for (size_t i = 2000; i + lag < got.size() && i < sent.size(); ++i) {
        err = std::max(err, std::abs(static_cast<double>(got[i + lag]) - sent[i]));
    }
    return err;
}

}  // namespace

TEST_CASE("AoO carries PCM audio losslessly over a clean link") {
    struct Case {
        PcmBitDepth depth;
        double tolerance;
    } cases[] = {{PcmBitDepth::Float32, 0.0}, {PcmBitDepth::Int24, 2e-7}, {PcmBitDepth::Int16, 4e-5}};

    for (const auto& c : cases) {
        AooSessionConfig cfg;
        cfg.bitDepth = c.depth;
        cfg.dynamicResampling = false;
        Pair p(cfg, idealLink());
        const tk::Signal sent = tk::makeNoise(0.5, kBlock * 600, 11);
        p.run(sent);

        int64_t lag = 0;
        const double err = alignedError(sent, p.received, lag);
        INFO("bit depth index " << static_cast<int>(c.depth) << " lag " << lag);
        CHECK(err <= c.tolerance);
        // 10 ms sink latency + 1 ms network + block quantization, bounded on both sides
        CHECK(lag >= 480);
        CHECK(lag < 48 * 30);

        const NetworkStats rx = p.b->stats();
        CHECK(rx.packetsReceived > 500);
        CHECK(rx.streamStarts >= 1);
        CHECK(rx.malformedPackets == 0);
        CHECK(rx.blocksDropped == 0);
    }
}

TEST_CASE("a stereo stream keeps its two sides and a mono one is heard on both") {
    AooSessionConfig cfg;
    cfg.bitDepth = PcmBitDepth::Float32;
    cfg.dynamicResampling = false;
    const tk::Signal left = tk::makeNoise(0.5, kBlock * 600, 11);
    const tk::Signal right = tk::makeNoise(0.5, kBlock * 600, 12);
    {
        Pair p(cfg, idealLink(), 1, 2, 2);
        p.inputRight = &right;
        p.run(left);
        int64_t lag = 0;
        CHECK(alignedError(left, p.received, lag) == 0.0);
        CHECK(alignedError(right, p.receivedRight, lag) == 0.0);
    }
    {
        Pair p(cfg, idealLink(), 1, 1, 2);
        p.run(left);
        int64_t lag = 0;
        CHECK(alignedError(left, p.received, lag) == 0.0);
        CHECK(alignedError(left, p.receivedRight, lag) == 0.0);  // AoO alone left the second channel silent
    }
}

TEST_CASE("sink reports an active stream and a filled jitter buffer") {
    AooSessionConfig cfg;
    Pair p(cfg, idealLink());
    p.run(tk::makeSine(440.0, 0.5, kRate, kBlock * 400));
    const NetworkStats rx = p.b->stats();
    CHECK(rx.activeStreams == 1);
    CHECK(rx.activePeers == 1);
    CHECK(rx.jitterBufferFill > 0.0);
    CHECK(rx.jitterBufferFill <= 1.0);
    const NetworkStats tx = p.a->stats();
    CHECK(tx.packetsSent > 300);
    CHECK(tx.txQueueOverruns == 0);
}

TEST_CASE("a peer that goes silent is no longer counted") {
    AooSessionConfig cfg;
    Pair p(cfg, idealLink());
    p.run(tk::makeSine(440.0, 0.5, kRate, kBlock * 400));
    CHECK(p.b->stats().activePeers == 1);
    // The sender stops (a cable pulled): the receiver keeps pumping, nothing arrives
    const double blockSeconds = static_cast<double>(kBlock) / kRate;
    testing::Buf rxBuf(1, kBlock);
    for (int k = 0; k < 4000; ++k) {
        AudioBlock out = rxBuf.block();
        bool valid = false;
        p.b->popReceiveBlock(1, out, valid);
        p.b->pump(AooSession::ntpFromSeconds(1001.0 + k * blockSeconds));
    }
    const NetworkStats rx = p.b->stats();
    CHECK(rx.activePeers == 0);
    CHECK(rx.activeStreams == 0);
}

TEST_CASE("a block that was not ready in time leaves no latency behind") {
    AooSessionConfig cfg;
    Pair p(cfg, idealLink());
    p.run(tk::makeSine(440.0, 0.5, kRate, kBlock * 200));
    const double blockSeconds = static_cast<double>(kBlock) / kRate;
    testing::Buf rxBuf(1, kBlock);
    AudioBlock out = rxBuf.block();
    bool valid = false;
    double t = 1001.0;
    auto step = [&] {
        p.b->popReceiveBlock(1, out, valid);
        p.b->pump(AooSession::ntpFromSeconds(t += blockSeconds));
    };
    step();
    CHECK(p.b->stats().rxQueueDepth == cfg.rxPrefillBlocks);
    // The network thread is late: the audio thread asks twice before the next pump, which then makes both blocks
    CHECK(p.b->popReceiveBlock(1, out, valid));
    CHECK_FALSE(p.b->popReceiveBlock(1, out, valid));
    p.b->pump(AooSession::ntpFromSeconds(t += 2 * blockSeconds));
    CHECK(p.b->stats().rxQueueDepth == cfg.rxPrefillBlocks + 1);
    // The next pop drops the older one: the queue is back to its depth for good
    for (int k = 0; k < 20; ++k) step();
    const NetworkStats rx = p.b->stats();
    CHECK(rx.rxQueueDepth == cfg.rxPrefillBlocks);
    CHECK(rx.rxQueueUnderruns == 1);
    CHECK(rx.rxQueueTrimmed == 1);
}

TEST_CASE("a device that asks for its blocks in packets of 10 ms misses none, and the node that hears it neither") {
    struct StepClock final : IClock {
        uint64_t ns = 1;
        uint64_t nowNs() const noexcept override { return ns; }
        uint64_t cycles() const noexcept override { return ns; }
    } clock;
    initAooRuntime(4u << 20);
    for (const bool follow : {false, true}) {
        CAPTURE(follow);
        sim::VirtualScheduler sched;
        sim::SimNetwork net(sched, 1);
        net.setDefaultLink(idealLink());
        AooSessionConfig cfg;
        cfg.sampleRate = kRate;
        cfg.blockFrames = kBlock;
        cfg.sinkLatencySeconds = 0.005;
        cfg.rxRingBlocks = cfg.txRingBlocks = 48;
        cfg.devicePackets = follow;
        const Endpoint ends[2] = {Endpoint::make(10, 0, 0, 1, 9000), Endpoint::make(10, 0, 0, 2, 9000)};
        struct Node {
            std::unique_ptr<AooSession> session;
            uint64_t blocks = 0, missed = 0;
        } nodes[2];  // the first asks block by block, the second in packets
        for (int i = 0; i < 2; ++i) {
            nodes[i].session = std::make_unique<AooSession>(cfg, net.transport(ends[i]), nullptr, &clock);
            AooSession* session = nodes[i].session.get();
            net.attach(ends[i], [session](const uint8_t* d, uint32_t n, const Endpoint& from) { session->onPacket(d, n, from); });
            REQUIRE(session->addSendStream(1, 1));
            REQUIRE(session->addDestination(1, ends[1 - i], 1));
            REQUIRE(session->addReceiveStream(1, 1));
            REQUIRE(session->start());
        }
        testing::Buf tx(1, kBlock), rx(1, kBlock);
        std::fill(tx.ch(0).begin(), tx.ch(0).end(), 0.25f);
        const uint64_t blockNs = static_cast<uint64_t>(kBlock * 1e9 / kRate);
        constexpr uint64_t kPacketNs = 10000000, kStepNs = 250000;
        for (uint64_t t = 0; t < 8000000000ull; t += kStepNs) {
            sched.runUntil(t);
            clock.ns = t + 1;
            for (int i = 0; i < 2; ++i) {
                Node& node = nodes[i];
                for (;;) {
                    uint64_t due = node.blocks * blockNs;
                    if (i == 1) due = (due + kPacketNs - 1) / kPacketNs * kPacketNs;
                    if (due > t) break;
                    ++node.blocks;
                    AudioBlock out = rx.block();
                    bool valid = false;
                    const bool made = node.session->popReceiveBlock(1, out, valid);
                    if (t > 1000000000ull && !(made && valid)) ++node.missed;
                    node.session->pushSendBlock(1, tx.cblock());
                }
            }
            for (Node& node : nodes) {
                node.session->pump(AooSession::ntpFromSeconds(1000.0 + static_cast<double>(t) * 1e-9));
                node.session->sendPending();
            }
        }
        const NetworkStats steady = nodes[0].session->stats(), packets = nodes[1].session->stats();
        MESSAGE("following " << follow << ": missed " << nodes[0].missed << " steady, " << nodes[1].missed << " in packets; lowest fill "
                             << steady.jitterBufferFillMinSeconds * 1e3 << " and " << packets.jitterBufferFillMinSeconds * 1e3 << " ms");
        CHECK(steady.rxQueueDepth <= cfg.rxPrefillBlocks);  // the steady device keeps its single block
        if (follow) {
            CHECK(nodes[0].missed == 0);
            CHECK(nodes[1].missed == 0);
            CHECK(steady.bufferUnderruns + packets.bufferUnderruns == 0);
            CHECK(packets.txQueueOverruns == 0);
        } else {
            CHECK(nodes[1].missed > 1000);  // what was heard as broken sound on Windows
        }
    }
}

TEST_CASE("resend requests recover packets lost on the network") {
    AooSessionConfig cfg;
    cfg.dynamicResampling = false;
    cfg.sinkLatencySeconds = 0.030;  // enough time for a retransmission round trip
    sim::LinkConfig link = idealLink(1.0);
    link.lossRate = 0.05;
    Pair p(cfg, link, 3);
    const tk::Signal sent = tk::makeNoise(0.5, kBlock * 1500, 5);
    p.run(sent);

    const NetworkStats rx = p.b->stats();
    const NetworkStats tx = p.a->stats();
    const sim::LinkStats forward = p.net.stats(p.epA, p.epB);
    CHECK(forward.lostRandom > 20);
    CHECK(tx.framesResent > 0);
    CHECK(rx.blocksResent > 0);
    // Most of the audio survives thanks to retransmissions
    CHECK(rx.blocksDropped < forward.lostRandom);
}

TEST_CASE("the same inputs always produce the same audio") {
    const tk::Signal sent = tk::makeNoise(0.5, kBlock * 400, 21);
    sim::LinkConfig link = idealLink(2.0);
    link.jitterMs = 1.0;
    link.lossRate = 0.02;

    AooSessionConfig cfg;
    Pair p1(cfg, link, 9);
    p1.run(sent);
    Pair p2(cfg, link, 9);
    p2.run(sent);
    CHECK(tk::hashSignal(p1.received) == tk::hashSignal(p2.received));
}

TEST_CASE("A measured link lowers the jitter buffer after the probe and the stream keeps playing") {
    // The simulated delays are virtual time while AoO stamps its pings with the system clock, so the measured spread is the
    // host's; this checks the mechanism (new source -> pings -> one depth change), the boards measure real links
    AooSessionConfig cfg;
    cfg.sinkLatencySeconds = 0.005;
    cfg.adaptiveLatency = true;
    cfg.probeSeconds = 1.0;
    Pair p(cfg, idealLink(0.15));
    CHECK(p.b->stats().sinkLatencySeconds == doctest::Approx(0.005));
    p.run(tk::makeSine(440.0, 0.5, kRate, 4 * kRate));
    const auto s = p.b->stats();
    MESSAGE("jitter buffer after the probe: " << s.sinkLatencySeconds * 1000.0 << " ms, changes " << s.latencyChanges);
    CHECK(s.sinkLatencySeconds < 0.005);
    CHECK(s.sinkLatencySeconds >= 64.0 / kRate - 1e-9);
    CHECK(s.latencyChanges >= 1);
    // The last second plays: the change cost at most a short gap
    CHECK(tk::rms(p.received, p.received.size() - kRate) > 0.3);
}

TEST_CASE("the jitter buffer fill comes back to the depth after the network delay steps") {
    // A route that gets 4 ms shorter leaves 4 ms more in the buffer for good (and one that gets longer, 4 ms less): the
    // recentering brings the fill back to the depth without a gap
    for (const double stepMs : {-4.0, 4.0}) {
        for (const bool recenter : {false, true}) {
            AooSessionConfig cfg;
            cfg.sinkLatencySeconds = 0.010;
            cfg.recenter = recenter;
            const double before = stepMs < 0 ? 5.0 : 1.0;
            Pair p(cfg, idealLink(before));
            const tk::Signal sent = tk::makeSine(440.0, 0.5, kRate, 60 * kRate);
            const size_t stepBlock = 4 * kRate / kBlock, end = sent.size() / kBlock;
            p.run(sent, 0, stepBlock);
            const double fillBefore = p.b->stats().jitterBufferFillSeconds;
            p.net.setLink(p.epA, p.epB, idealLink(before + stepMs));
            p.run(sent, stepBlock, end);
            const auto s = p.b->stats();
            MESSAGE("step " << stepMs << " ms, recenter " << recenter << ": fill " << fillBefore * 1000.0 << " -> "
                            << s.jitterBufferFillSeconds * 1000.0 << " ms, rate " << s.recenterPpm << " ppm, underruns "
                            << s.bufferUnderruns);
            CHECK(std::abs(fillBefore - 0.010) < 0.001);
            if (recenter) {
                CHECK(std::abs(s.jitterBufferFillSeconds - 0.010) < 0.0005);
            } else {
                CHECK(std::abs(s.jitterBufferFillSeconds - 0.010) > 0.003);
            }
            CHECK(s.bufferUnderruns == 0);
            // The lowest fill of the last whole 5 s window (the average is of the last second), the same for every reader
            CHECK(s.jitterBufferFillMinSeconds > 0.0);
            CHECK(s.jitterBufferFillMinSeconds < s.jitterBufferFillSeconds + 0.001);
            CHECK(p.b->stats().jitterBufferFillMinSeconds == s.jitterBufferFillMinSeconds);
            // Every second after the step still plays the tone
            for (size_t sec = 5; sec < 60; ++sec) CHECK(tk::rms(p.received, sec * kRate, (sec + 1) * kRate) > 0.3);
        }
    }
}

TEST_CASE("the recentering drains a surplus without going below the depth") {
    // A stream that settled 2 ms above a 3 ms depth (as after a start at 5 ms): AoO's rate estimate lags the stamps by
    // 3-4 s, and steering on the fill itself drained it about 0.15 ms below the depth here (0.5 ms on a board)
    AooSessionConfig cfg;
    cfg.sinkLatencySeconds = 0.003;
    Pair p(cfg, idealLink(2.5));
    const tk::Signal sent = tk::makeSine(440.0, 0.5, kRate, 60 * kRate);
    const size_t step = 4 * kRate / kBlock, half = kRate / 2 / kBlock, end = sent.size() / kBlock;
    p.run(sent, 0, step);
    p.net.setLink(p.epA, p.epB, idealLink(0.5));
    double lowest = 1.0;
    for (size_t k = step; k < end; k += half) {
        p.run(sent, k, std::min(end, k + half));
        lowest = std::min(lowest, p.b->stats().jitterBufferFillSeconds);
    }
    const auto s = p.b->stats();
    MESSAGE("lowest average fill " << lowest * 1000.0 << " ms, last " << s.jitterBufferFillSeconds * 1000.0 << " ms");
    CHECK(lowest > 0.003 - 0.00005);
    CHECK(std::abs(s.jitterBufferFillSeconds - 0.003) < 0.0003);
    CHECK(s.bufferUnderruns == 0);
}

TEST_CASE("a depth an underrun raised comes back down after a quiet time, without a gap") {
    AooSessionConfig cfg;
    cfg.sinkLatencySeconds = 0.005;
    cfg.adaptiveLatency = true;
    cfg.probeSeconds = 1.0;
    cfg.latencyQuietSeconds = 5.0;
    Pair p(cfg, idealLink(0.5));
    const tk::Signal sent = tk::makeSine(440.0, 0.5, kRate, 100 * kRate);
    const size_t sec = kRate / kBlock, end = sent.size() / kBlock;
    p.run(sent, 0, 20 * sec);  // probe, then the fill settles at the measured depth
    const double measured = p.b->stats().sinkLatencySeconds;
    REQUIRE(measured < 0.005);
    // The route gets 6 ms longer for a moment: the buffer runs dry, the depth goes up (and the 6 ms that arrive at once when
    // it is short again are drained at 300 ppm at most: about 40 s)
    p.net.setLink(p.epA, p.epB, idealLink(6.5));
    p.run(sent, 20 * sec, 21 * sec);
    p.net.setLink(p.epA, p.epB, idealLink(0.5));
    p.run(sent, 21 * sec, 23 * sec);
    const auto raised = p.b->stats();
    REQUIRE(raised.bufferUnderruns >= 1);
    CHECK(raised.sinkLatencySeconds > measured + 0.001);
    p.run(sent, 23 * sec, end);
    const auto s = p.b->stats();
    MESSAGE("depth measured " << measured * 1000.0 << " ms, after the underrun " << raised.sinkLatencySeconds * 1000.0
                              << " ms, at the end " << s.sinkLatencySeconds * 1000.0 << " ms, fill "
                              << s.jitterBufferFillSeconds * 1000.0 << " ms, changes " << s.latencyChanges);
    CHECK(s.sinkLatencySeconds == doctest::Approx(measured));
    // Within the recentering's dead band (0.5 ms), never below the depth
    CHECK(s.jitterBufferFillSeconds > measured - 0.0001);
    CHECK(s.jitterBufferFillSeconds < measured + 0.0006);
    CHECK(s.bufferUnderruns == raised.bufferUnderruns);
    // The steps down only moved the recentering's target: every second after the underrun plays
    for (size_t t = 24; t < 100; ++t) CHECK(tk::rms(p.received, t * kRate, (t + 1) * kRate) > 0.3);
}
