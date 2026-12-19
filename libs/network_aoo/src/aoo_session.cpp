#include "jamzero/network/aoo_session.hpp"
#include "jamzero/network/profiling.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <atomic>
#include <chrono>
#include <map>
#include <vector>

#include "aoo.h"
#include "aoo_events.h"
#include "aoo_sink.hpp"
#include "aoo_source.hpp"
#include "codec/aoo_pcm.h"

#include "jamzero/block_ring.hpp"
#include "jamzero/metrics/stats.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/network/latency_policy.hpp"

namespace jamzero::network {

namespace {

using metrics::Counter;
using metrics::EventType;

constexpr AooAddrSize kMaxSockAddr = 128;

AooPcmBitDepth toAooBitDepth(PcmBitDepth d) {
    switch (d) {
        case PcmBitDepth::Int16: return kAooPcmInt16;
        case PcmBitDepth::Int24: return kAooPcmInt24;
        case PcmBitDepth::Float32: return kAooPcmFloat32;
    }
    return kAooPcmInt24;
}

}  // namespace

namespace {

// Cached socket address of a peer, in the representation AoO expects
struct PeerAddr {
    Endpoint endpoint;
    alignas(8) uint8_t bytes[kMaxSockAddr] = {};
    AooAddrSize length = 0;
};

// Remote AoO source seen by one of our sinks
struct RemoteSource {
    const PeerAddr* peer = nullptr;
    AooId id = kAooIdInvalid;
    bool active = false;
};

// Time blocks wait between the audio and the network threads: mean and max of the last whole second (published once a second)
struct HandoffMeter {
    std::atomic<uint64_t> lastMeanNs{0}, lastMaxNs{0};
    uint64_t windowStartNs = 0, windowSumNs = 0, windowCount = 0, windowMaxNs = 0;  // writer only
    void add(uint64_t nowNs, uint64_t waitNs) noexcept {
        windowSumNs += waitNs;
        ++windowCount;
        windowMaxNs = std::max(windowMaxNs, waitNs);
        if (nowNs - windowStartNs >= 1000000000ull) {
            lastMeanNs.store(windowSumNs / windowCount, std::memory_order_relaxed);
            lastMaxNs.store(windowMaxNs, std::memory_order_relaxed);
            windowSumNs = windowCount = windowMaxNs = 0;
            windowStartNs = nowNs;
        }
    }
};

constexpr size_t kStampSlots = 64;  // more than any ring holds

// What the audio thread asks for or queues in a row, from the times it did (AooSessionConfig::devicePackets; network thread)
struct DevicePackets {
    static constexpr uint32_t kRecent = 16;
    uint64_t seen = 0;        // blocks looked at so far
    uint64_t lastNs = 0;      // time of the last one
    uint64_t base = 0;        // blocks before the current packet
    uint64_t startNs = 0;     // time of the current packet's first block
    uint32_t recent[kRecent] = {};
    uint32_t count = 0;

    // Takes the stamps of the blocks up to `total`
    template <class Stamps>
    void follow(const Stamps& stamps, uint64_t total, uint64_t blockNs) noexcept {
        if (total - seen > stamps.size() / 2) {  // the network thread stood still: the older stamps are gone
            *this = DevicePackets{};
            seen = base = total - 1;
        }
        while (seen < total) add(stamps[seen % stamps.size()].load(std::memory_order_relaxed), blockNs);
    }
    void add(uint64_t ns, uint64_t blockNs) noexcept {
        // Closer to the last one than the sound's pace: the same packet (0.6 as in desktop::DriftRing, ASSUMED)
        if (startNs == 0 || static_cast<double>(ns - lastNs) >= 0.6 * static_cast<double>(blockNs)) {
            if (startNs != 0) recent[count++ % kRecent] = static_cast<uint32_t>(seen - base);
            base = seen;
            startNs = ns;
        }
        lastNs = ns;
        ++seen;
    }
    // The fourth largest recent packet: a thread that caught up now and then does not count
    uint32_t usual() const noexcept {
        if (count < 4) return 1;
        std::array<uint32_t, kRecent> sorted{};
        std::copy(std::begin(recent), std::end(recent), sorted.begin());
        std::sort(sorted.begin(), sorted.end(), std::greater<>());
        return std::max(sorted[3], uint32_t{1});
    }
};

struct SendStream {
    uint32_t id = 0;
    uint32_t channels = 0;
    AooSource::Ptr source;
    BlockRing ring;
    std::vector<float> scratch;
    std::array<float*, kMaxChannels> ptrs{};
    std::atomic<uint64_t> enqueued{0};
    std::array<std::atomic<uint64_t>, kStampSlots> pushedNs{};  // when each queued block was pushed
    uint64_t written = 0;  // audio thread
    uint64_t taken = 0;    // network thread
    DevicePackets packets;
    std::atomic<double> driftPpmOut{0.0};  // AoO's estimate of this source's clock, published for stats()
};

constexpr double kFillMinWindowSeconds = 5.0;

struct ReceiveStream {
    uint32_t id = 0;
    uint32_t channels = 0;
    uint32_t remoteChannels = 0;  // the stream's own channel count (its format); a mono stream is copied to every channel
    AooSink::Ptr sink;
    BlockRing ring;
    std::vector<float> scratch;
    std::array<float*, kMaxChannels> ptrs{};
    std::vector<RemoteSource> remotes;
    std::atomic<bool> heard{false};  // a source sends to this sink (remotes not empty), for the audio thread's counters
    std::atomic<uint64_t> consumed{0};
    uint64_t produced = 0;
    std::array<std::atomic<uint64_t>, kStampSlots> producedNs{};  // when each queued block was made (0: prefill)
    std::array<std::atomic<uint64_t>, kStampSlots> askedNs{};     // when the audio thread asked for each block (0: no clock)
    uint64_t popped = 0;  // audio thread

    // Blocks kept ahead of the audio thread: the prefill, more for a device that asks in packets (devicePackets)
    uint32_t depth = 1;                 // network thread: what the pump makes ahead
    std::atomic<uint32_t> keep{1};      // audio thread: it drops the oldest blocks beyond this
    std::atomic<uint32_t> missed{0};    // blocks not ready while a source sends here
    DevicePackets packets;
    uint32_t spare = 1;                 // blocks on top of a packet; one more after a miss
    uint32_t missedSeen = 0;
    double depthAt = -1e9;              // last change of the depth (seconds, session clock)
    double neededAt = -1e9;             // last time the whole depth was needed

    // Measured jitter buffer (network side; latency is also read by stats())
    std::atomic<double> latency{0.0};
    std::vector<double> rtts;     // round trips of the current probe
    bool probing = false;
    double probeStart = 0.0;      // seconds (session clock)
    double changedAt = -1e9;      // last depth change
    double resetAt = -1e9;        // last AoO reset by a depth change (without the recentering): underruns right after come from it
    double measured = 0.0;        // the depth the last probe measured, 0: none; the floor a quiet time lowers the depth to
    double underrunAt = -1e9;     // last underrun

    // Recentering (network side): the fill's average, the rate the sink's clock is stamped at and what that added so far
    double capacitySeconds = 0.0;  // AoO's jitter buffer size, what its fill ratio is a fraction of
    double startedAt = -1e9;       // last stream start (AoO buffers to the depth again then)
    double fillAverage = -1.0;     // seconds, -1: not measured since the last start or change
    double lastControl = 0.0;
    std::array<double, 10> fillHistory{};  // the average at each control step (0.1 s): its slope over the last second
    uint32_t fillHistoryCount = 0;
    bool correcting = false;
    double warpPpm = 0.0;
    double warpTicks = 0.0;        // NTP units added to the sink's stamps
    uint64_t fillSampleBlocks = 0; // blocks made since the fill was last read
    std::atomic<double> fillOut{-1.0}, ppmOut{0.0};
    double fillMin = 1e9;                 // lowest of the current window (network thread)
    double fillMinWindowStart = -1.0;     // seconds (session clock)
    std::atomic<double> fillMinOut{-1.0}; // lowest of the last whole window, -1: none; every reader sees the same
    // Published by the network thread for stats(): only that thread may call into AoO (see stats())
    std::atomic<uint32_t> activeOut{0};
    std::atomic<double> ratioOut{-1.0};
};

// User data passed to AoO's poll-mode event handlers
struct EventCtx {
    AooSession::Impl* impl = nullptr;
    ReceiveStream* sink = nullptr;
    SendStream* source = nullptr;
};

}  // namespace

struct AooSession::Impl {
    AooSessionConfig config;
    IPacketTransport& transport;
    metrics::TraceBuffer* trace;
    const IClock* clock;

    std::vector<std::unique_ptr<SendStream>> sends;
    std::vector<std::unique_ptr<ReceiveStream>> receives;
    std::vector<std::unique_ptr<PeerAddr>> peers;
    std::map<Endpoint, double> peerHeard;   // network thread only: endpoint -> time of its last packet
    std::atomic<uint32_t> recentPeers{0};   // endpoints heard within kPeerTimeoutSeconds, counted at each pump
    std::vector<std::unique_ptr<EventCtx>> eventContexts;
    bool started = false;
    uint64_t ntpBlockDelta = 0;

    Counter packetsSent, packetsReceived, bytesSent, bytesReceived, malformed;
    Counter blocksDropped, blocksResent, blocksXRun, framesResent, bufferOverruns, bufferUnderruns, sinkSilent;
    Counter streamStarts, streamStops, txOverruns, rxUnderruns, rxOverruns, rxTrimmed;
    HandoffMeter txHandoff;  // written by the network thread
    HandoffMeter rxHandoff;  // written by the audio thread
    std::atomic<double> reportedLoss{0.0};
    std::atomic<uint32_t> latencyChanges{0};
    double nowSeconds = 0.0;  // time of the last pump
    bool sourcesFed = false;  // a block entered a source since the last send
    std::atomic<uint64_t> profNs[AooSessionProfile::kParts] = {};
    std::atomic<uint64_t> profCalls[AooSessionProfile::kParts] = {};
    static uint64_t steadyNs() noexcept {
        if (!profiling()) return 0;
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    // Counts one call of a part that started at t0
    void prof(uint32_t part, uint64_t t0) noexcept {
        if (!profiling()) return;
        profNs[part].fetch_add(steadyNs() - t0, std::memory_order_relaxed);
        profCalls[part].fetch_add(1, std::memory_order_relaxed);
    }
    double lastSendAt = -1.0;

    LatencyPolicy latencyPolicy() const noexcept {
        LatencyPolicy p;
        p.blockSeconds = static_cast<double>(config.blockFrames) / config.sampleRate;
        p.minSeconds = p.blockSeconds;
        p.maxSeconds = config.sinkLatencySeconds;
        p.margin = config.latencyMargin;
        p.probeSeconds = config.probeSeconds;
        return p;
    }
    void recenter(ReceiveStream& r, uint64_t blocks);
    void followPackets(ReceiveStream& r, uint64_t consumed);
    uint64_t blockNs() const noexcept { return static_cast<uint64_t>(config.blockFrames * 1e9 / config.sampleRate); }
    // The recentering steers the fill to the depth without a gap; without it only AoO's reset to a new latency moves it
    bool steersFill() const noexcept { return config.recenter && config.dynamicResampling; }
    void setLatency(ReceiveStream& r, double seconds) {
        if (!steersFill()) {
            r.sink->setLatency(seconds);
            r.resetAt = nowSeconds;
        }
        r.latency.store(seconds, std::memory_order_relaxed);
        r.changedAt = nowSeconds;
        latencyChanges.fetch_add(1, std::memory_order_relaxed);
    }

    Impl(const AooSessionConfig& c, IPacketTransport& t, metrics::TraceBuffer* tr, const IClock* cl)
        : config(c), transport(t), trace(tr), clock(cl) {}

    uint64_t nowNs() const noexcept { return clock ? clock->nowNs() : 0; }
    // AoO's time of an audio-thread stamp, from the time of this pump (`fallback` without a stamp)
    static uint64_t stampTime(uint64_t ntpNow, uint64_t nowNs, uint64_t stampNs, uint64_t fallback) noexcept {
        if (stampNs == 0 || stampNs > nowNs) return fallback;
        return ntpNow - static_cast<uint64_t>(static_cast<double>(nowNs - stampNs) * 4.294967296);  // 2^32 per second
    }

    void record(EventType type, uint32_t block, uint32_t stream, uint32_t data) noexcept {
        if (trace) trace->record(type, nowNs(), config.nodeId, block, stream, data);
    }

    PeerAddr* peerFor(const Endpoint& ep);
    PeerAddr* peerFor(const void* sockaddr, AooAddrSize len);
    SendStream* findSend(uint32_t id) const noexcept;
    ReceiveStream* findReceive(uint32_t id) const noexcept;

    static AooInt32 AOO_CALL sendCallback(void* user, const AooByte* data, AooInt32 size, const void* address,
                                          AooAddrSize addrlen, AooFlag flags);
    void handleEvent(ReceiveStream* sink, SendStream* source, const AooEvent& e);
};

namespace {

void AOO_CALL eventCallback(void* user, const AooEvent* event, AooThreadLevel) {
    auto* ctx = static_cast<EventCtx*>(user);
    ctx->impl->handleEvent(ctx->sink, ctx->source, *event);
}

}  // namespace

PeerAddr* AooSession::Impl::peerFor(const Endpoint& ep) {
    for (auto& p : peers) {
        if (p->endpoint == ep) return p.get();
    }
    auto peer = std::make_unique<PeerAddr>();
    peer->endpoint = ep;
    const std::string ip = ep.addressString();
    peer->length = kMaxSockAddr;
    if (aoo_ipEndpointToSockAddr(ip.c_str(), ep.port, ep.isV6() ? kAooSocketIPv6 : kAooSocketIPv4, peer->bytes,
                                 &peer->length) != kAooOk) {
        return nullptr;
    }
    peers.push_back(std::move(peer));
    return peers.back().get();
}

PeerAddr* AooSession::Impl::peerFor(const void* sockaddr, AooAddrSize len) {
    for (auto& p : peers) {
        if (aoo_sockAddrEqual(p->bytes, p->length, sockaddr, len)) return p.get();
    }
    char ip[64];
    AooSize ipSize = sizeof(ip);
    AooUInt16 port = 0;
    AooSocketFlags type = 0;
    if (aoo_sockAddrToIpEndpoint(sockaddr, len, ip, &ipSize, &port, &type) != kAooOk) return nullptr;
    Endpoint ep;
    if (!Endpoint::parse(ip, port, ep)) return nullptr;
    return peerFor(ep);
}

SendStream* AooSession::Impl::findSend(uint32_t id) const noexcept {
    for (const auto& s : sends) {
        if (s->id == id) return s.get();
    }
    return nullptr;
}

ReceiveStream* AooSession::Impl::findReceive(uint32_t id) const noexcept {
    for (const auto& r : receives) {
        if (r->id == id) return r.get();
    }
    return nullptr;
}

AooInt32 AOO_CALL AooSession::Impl::sendCallback(void* user, const AooByte* data, AooInt32 size,
                                                 const void* address, AooAddrSize addrlen, AooFlag) {
    auto* self = static_cast<Impl*>(user);
    const PeerAddr* peer = self->peerFor(address, addrlen);
    if (!peer) return -1;
    self->transport.sendPacket(data, static_cast<uint32_t>(size), peer->endpoint);
    self->packetsSent.add();
    self->bytesSent.add(static_cast<uint64_t>(size));
    self->record(EventType::AOO_PACKET_SEND, 0, metrics::kNoStream, static_cast<uint32_t>(size));
    return size;
}

void AooSession::Impl::handleEvent(ReceiveStream* sink, SendStream*, const AooEvent& e) {
    auto findRemote = [&](const AooEndpoint& ep) -> RemoteSource* {
        if (!sink) return nullptr;
        for (auto& r : sink->remotes) {
            if (r.id == ep.id && aoo_sockAddrEqual(r.peer->bytes, r.peer->length, ep.address, ep.addrlen)) return &r;
        }
        return nullptr;
    };

    switch (e.type) {
        case kAooEventSourceAdd:
            if (sink && !findRemote(e.sourceAdd.endpoint)) {
                if (const PeerAddr* peer = peerFor(e.sourceAdd.endpoint.address, e.sourceAdd.endpoint.addrlen)) {
                    sink->remotes.push_back(RemoteSource{peer, e.sourceAdd.endpoint.id, false});
                    sink->heard.store(true, std::memory_order_relaxed);
                }
                // A new source: measure the link from the safe depth
                if (config.adaptiveLatency) {
                    if (sink->latency.load(std::memory_order_relaxed) != config.sinkLatencySeconds) setLatency(*sink, config.sinkLatencySeconds);
                    sink->rtts.clear();
                    sink->measured = 0.0;
                    sink->probing = true;
                    sink->probeStart = nowSeconds;
                }
            }
            break;
        case kAooEventSourcePing:
            if (sink && sink->probing && sink->rtts.size() < sink->rtts.capacity()) {
                const auto& p = e.sourcePing;
                const double rtt = (static_cast<double>(static_cast<int64_t>(p.t4 - p.t1)) - static_cast<double>(static_cast<int64_t>(p.t3 - p.t2))) /
                                   4294967296.0;
                if (rtt >= 0.0) sink->rtts.push_back(rtt);
            }
            break;
        case kAooEventSourceRemove:
            if (sink) {
                auto* r = findRemote(e.sourceRemove.endpoint);
                if (r) sink->remotes.erase(sink->remotes.begin() + (r - sink->remotes.data()));
                sink->heard.store(!sink->remotes.empty(), std::memory_order_relaxed);
            }
            break;
        case kAooEventStreamState:
            if (auto* r = findRemote(e.streamState.endpoint)) r->active = e.streamState.state == kAooStreamStateActive;
            break;
        case kAooEventStreamStart:
            streamStarts.add();
            if (sink) sink->startedAt = nowSeconds;
            break;
        case kAooEventFormatChange:
            if (sink && e.formatChange.format) sink->remoteChannels = static_cast<uint32_t>(std::max<AooInt32>(e.formatChange.format->numChannels, 0));
            break;
        case kAooEventStreamStop: streamStops.add(); break;
        case kAooEventBlockDrop: blocksDropped.add(static_cast<uint64_t>(std::max<int32_t>(e.blockDrop.count, 0))); break;
        case kAooEventBlockResend: blocksResent.add(static_cast<uint64_t>(std::max<int32_t>(e.blockResend.count, 0))); break;
        case kAooEventBlockXRun: blocksXRun.add(static_cast<uint64_t>(std::max<int32_t>(e.blockXRun.count, 0))); break;
        case kAooEventFrameResend: framesResent.add(static_cast<uint64_t>(std::max<int32_t>(e.frameResend.count, 0))); break;
        case kAooEventBufferOverrun: bufferOverruns.add(); break;
        case kAooEventBufferUnderrun:
            bufferUnderruns.add();
            if (sink) sink->underrunAt = nowSeconds;
            // The measured depth was too small: raise it (not during a probe, and not for the reset a change itself causes)
            if (config.adaptiveLatency && sink && !sink->probing && nowSeconds - sink->resetAt > 0.5) {
                const double now = sink->latency.load(std::memory_order_relaxed);
                const double next = backoffSinkLatency(now, latencyPolicy());
                if (next > now) setLatency(*sink, next);
            }
            break;
        case kAooEventSinkPing: reportedLoss.store(static_cast<double>(e.sinkPing.packetLoss)); break;
        default: break;
    }
}

AooSession::AooSession(const AooSessionConfig& config, IPacketTransport& transport, metrics::TraceBuffer* trace,
                       const IClock* clock)
    : impl_(std::make_unique<Impl>(config, transport, trace, clock)) {
    initAooRuntime();
    impl_->ntpBlockDelta = ntpFromSeconds(static_cast<double>(config.blockFrames) / config.sampleRate);
}

AooSession::~AooSession() = default;

uint64_t AooSession::ntpFromSeconds(double seconds) { return aoo_ntpTimeFromSeconds(seconds); }
double AooSession::secondsFromNtp(uint64_t ntp) { return aoo_ntpTimeToSeconds(ntp); }

bool AooSession::addSendStream(uint32_t streamId, uint32_t channels, std::string* error) {
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    if (impl_->started) return fail("cannot add streams after start");
    if (channels < 1 || channels > kMaxChannels) return fail("invalid channel count");
    if (impl_->findSend(streamId)) return fail("duplicate send stream id");

    const auto& cfg = impl_->config;
    auto s = std::make_unique<SendStream>();
    s->id = streamId;
    s->channels = channels;
    s->source = AooSource::create(static_cast<AooId>(streamId));
    if (!s->source) return fail("AooSource_new failed");
    if (s->source->setup(static_cast<AooInt32>(channels), cfg.sampleRate, static_cast<AooInt32>(cfg.blockFrames), kAooFixedBlockSize) !=
        kAooOk) {
        return fail("AooSource::setup failed");
    }

    AooFormatPcm format;
    AooFormatPcm_init(&format, static_cast<AooInt32>(channels), static_cast<AooInt32>(cfg.sampleRate),
                      static_cast<AooInt32>(cfg.blockFrames), toAooBitDepth(cfg.bitDepth));
    if (s->source->setFormat(format.header) != kAooOk) return fail("AooSource::setFormat failed");

    s->source->setDynamicResampling(cfg.dynamicResampling ? kAooTrue : kAooFalse);
    s->source->setResendBufferSize(cfg.resendEnabled ? cfg.resendBufferSeconds : 0.0);
    if (cfg.packetSizeBytes > 0) s->source->setPacketSize(static_cast<AooInt32>(cfg.packetSizeBytes));

    auto ctx = std::make_unique<EventCtx>();
    ctx->impl = impl_.get();
    ctx->source = s.get();
    s->source->setEventHandler(eventCallback, ctx.get(), kAooEventModePoll);
    impl_->eventContexts.push_back(std::move(ctx));

    if (cfg.txRingBlocks > kStampSlots) return fail("txRingBlocks above the stamp slots");
    s->ring.configure(cfg.txRingBlocks, channels, cfg.blockFrames);
    s->scratch.assign(static_cast<size_t>(channels) * cfg.blockFrames, 0.0f);
    for (uint32_t c = 0; c < channels; ++c) s->ptrs[c] = s->scratch.data() + static_cast<size_t>(c) * cfg.blockFrames;
    impl_->sends.push_back(std::move(s));
    return true;
}

bool AooSession::addReceiveStream(uint32_t sinkId, uint32_t channels, std::string* error) {
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    if (impl_->started) return fail("cannot add streams after start");
    if (channels < 1 || channels > kMaxChannels) return fail("invalid channel count");
    if (impl_->findReceive(sinkId)) return fail("duplicate receive stream id");

    const auto& cfg = impl_->config;
    auto r = std::make_unique<ReceiveStream>();
    r->id = sinkId;
    r->channels = channels;
    r->sink = AooSink::create(static_cast<AooId>(sinkId));
    if (!r->sink) return fail("AooSink_new failed");
    if (r->sink->setup(static_cast<AooInt32>(channels), cfg.sampleRate, static_cast<AooInt32>(cfg.blockFrames), kAooFixedBlockSize) !=
        kAooOk) {
        return fail("AooSink::setup failed");
    }
    r->sink->setLatency(cfg.sinkLatencySeconds);
    r->latency.store(cfg.sinkLatencySeconds, std::memory_order_relaxed);
    // Room for what arrives at once after the network thread could not run (AoO's default, twice the latency, resets the
    // stream after a pause of a few ms once the measured latency is short); room adds no latency
    r->sink->setBufferSize(cfg.sinkLatencySeconds + cfg.sinkBurstSeconds);
    // AoO rounds the size up to whole blocks
    r->capacitySeconds = std::ceil((cfg.sinkLatencySeconds + cfg.sinkBurstSeconds) * cfg.sampleRate / cfg.blockFrames) *
                         cfg.blockFrames / static_cast<double>(cfg.sampleRate);
    if (cfg.adaptiveLatency) {
        r->sink->setPingInterval(0.05);  // enough round trips for the probe
        r->rtts.reserve(128);            // bounded: the probe stops adding when full
    }
    r->sink->setDynamicResampling(cfg.dynamicResampling ? kAooTrue : kAooFalse);
    r->sink->setResendData(cfg.resendEnabled ? kAooTrue : kAooFalse);
    if (cfg.packetSizeBytes > 0) r->sink->setPacketSize(static_cast<AooInt32>(cfg.packetSizeBytes));

    auto ctx = std::make_unique<EventCtx>();
    ctx->impl = impl_.get();
    ctx->sink = r.get();
    r->sink->setEventHandler(eventCallback, ctx.get(), kAooEventModePoll);
    impl_->eventContexts.push_back(std::move(ctx));

    if (cfg.rxRingBlocks > kStampSlots) return fail("rxRingBlocks above the stamp slots");
    r->ring.configure(cfg.rxRingBlocks, channels, cfg.blockFrames);
    r->depth = cfg.rxPrefillBlocks;
    r->keep.store(cfg.rxPrefillBlocks, std::memory_order_relaxed);
    r->scratch.assign(static_cast<size_t>(channels) * cfg.blockFrames, 0.0f);
    for (uint32_t c = 0; c < channels; ++c) r->ptrs[c] = r->scratch.data() + static_cast<size_t>(c) * cfg.blockFrames;
    impl_->receives.push_back(std::move(r));
    return true;
}

bool AooSession::addDestination(uint32_t sendStreamId, const Endpoint& peer, uint32_t remoteSinkId) {
    SendStream* s = impl_->findSend(sendStreamId);
    PeerAddr* addr = impl_->peerFor(peer);
    if (!s || !addr) return false;
    AooEndpoint ep{addr->bytes, addr->length, static_cast<AooId>(remoteSinkId)};
    return s->source->addSink(ep, kAooTrue) == kAooOk;
}

bool AooSession::removeDestination(uint32_t sendStreamId, const Endpoint& peer, uint32_t remoteSinkId) {
    SendStream* s = impl_->findSend(sendStreamId);
    PeerAddr* addr = impl_->peerFor(peer);
    if (!s || !addr) return false;
    AooEndpoint ep{addr->bytes, addr->length, static_cast<AooId>(remoteSinkId)};
    return s->source->removeSink(ep) == kAooOk;
}

bool AooSession::start() {
    if (impl_->started) return true;
    for (auto& s : impl_->sends) {
        if (s->source->startStream(0, nullptr) != kAooOk) return false;
    }
    for (auto& r : impl_->receives) {
        // Prefill keeps the queue depth constant: the pump produces one block per block consumed
        for (uint32_t i = 0; i < impl_->config.rxPrefillBlocks; ++i) {
            if (r->ring.tryWriteSilence(impl_->config.blockFrames, false)) ++r->produced;
        }
    }
    impl_->started = true;
    return true;
}

void AooSession::stop() {
    if (!impl_->started) return;
    for (auto& s : impl_->sends) s->source->stopStream(0);
    impl_->started = false;
}

bool AooSession::isStarted() const noexcept { return impl_->started; }

bool AooSession::pushSendBlock(uint32_t streamId, const ConstAudioBlock& block) noexcept {
    SendStream* s = impl_->findSend(streamId);
    if (!s) return false;
    const uint64_t n = s->enqueued.fetch_add(1, std::memory_order_relaxed);
    s->pushedNs[s->written % kStampSlots].store(impl_->nowNs(), std::memory_order_relaxed);  // published by the ring's write
    if (!s->ring.tryWrite(block, true)) {
        impl_->txOverruns.add();
        return false;
    }
    ++s->written;
    impl_->record(EventType::AOO_PACKET_ENQUEUE, static_cast<uint32_t>(n), streamId, s->ring.size());
    return true;
}

bool AooSession::popReceiveBlock(uint32_t sinkId, AudioBlock& out, bool& valid) noexcept {
    ReceiveStream* r = impl_->findReceive(sinkId);
    if (!r) return false;
    // Missed blocks count only while a source sends here: an empty slot, or a node whose network is not up yet (the P4 starts
    // its audio before Ethernet), has nothing to lose (it counted about 8000 at each boot of a board)
    const bool heard = r->heard.load(std::memory_order_relaxed);
    // The pump makes up for a block that was not ready by queueing one more, which would stay for good: one block of latency
    // per underrun. Before this pop is counted the queue holds at most its depth, unless such blocks wait: the oldest go.
    while (r->ring.size() > r->keep.load(std::memory_order_acquire)) {
        bool skippedValid = false;
        if (!r->ring.tryRead(out, skippedValid)) break;
        ++r->popped;
        if (heard) impl_->rxTrimmed.add();
    }
    const uint64_t n = r->consumed.load(std::memory_order_relaxed);
    r->askedNs[n % kStampSlots].store(impl_->nowNs(), std::memory_order_relaxed);
    r->consumed.store(n + 1, std::memory_order_release);  // publishes the stamp
    if (!r->ring.tryRead(out, valid)) {
        if (heard) {
            impl_->rxUnderruns.add();
            r->missed.fetch_add(1, std::memory_order_relaxed);
            impl_->record(EventType::AUDIO_UNDERRUN, static_cast<uint32_t>(n), sinkId, 0);
        }
        valid = false;
        return false;
    }
    const uint64_t made = r->producedNs[r->popped++ % kStampSlots].load(std::memory_order_relaxed);
    if (made != 0) {
        const uint64_t now = impl_->nowNs();
        impl_->rxHandoff.add(now, now > made ? now - made : 0);
    }
    impl_->record(EventType::AOO_PACKET_DEQUEUE, static_cast<uint32_t>(n), sinkId, r->ring.size());
    return true;
}

size_t AooSession::heardPeers(Endpoint* out, size_t max) const {
    size_t n = 0;
    for (const auto& [peer, heard] : impl_->peerHeard) {
        if (n == max) break;
        out[n++] = peer;
    }
    return n;
}

void AooSession::pump(uint64_t ntpNow) {
    if (!impl_->started) return;
    const uint64_t pumpStart = Impl::steadyNs();
    const uint32_t frames = impl_->config.blockFrames;
    impl_->nowSeconds = secondsFromNtp(ntpNow);
    // A peer that has sent nothing for kPeerTimeoutSeconds is no longer counted (a cable pulled, a node gone)
    for (auto it = impl_->peerHeard.begin(); it != impl_->peerHeard.end();) {
        it = impl_->nowSeconds - it->second >= kPeerTimeoutSeconds ? impl_->peerHeard.erase(it) : std::next(it);
    }
    impl_->recentPeers.store(static_cast<uint32_t>(impl_->peerHeard.size()), std::memory_order_relaxed);
    // End of a probe: the depth the measured link needs, if lower than the current one
    for (auto& r : impl_->receives) {
        if (!r->probing || impl_->nowSeconds - r->probeStart < impl_->config.probeSeconds) continue;
        r->probing = false;
        const double target = chooseSinkLatency(r->rtts, impl_->latencyPolicy());
        r->measured = target;
        if (target < r->latency.load(std::memory_order_relaxed) - 1e-4) impl_->setLatency(*r, target);
    }
    // A depth an underrun raised comes back down a step per quiet time (only where that costs no gap)
    if (impl_->config.adaptiveLatency && impl_->steersFill()) {
        for (auto& r : impl_->receives) {
            const double depth = r->latency.load(std::memory_order_relaxed);
            if (r->probing || r->measured <= 0.0 || depth <= r->measured + 1e-4) continue;
            if (impl_->nowSeconds - std::max(r->underrunAt, r->changedAt) < impl_->config.latencyQuietSeconds) continue;
            impl_->setLatency(*r, lowerSinkLatency(depth, r->measured, impl_->latencyPolicy()));
        }
    }

    // Receive direction first: the audio thread needs these by its next block, a block sent a little later only waits longer.
    // Produce exactly as many blocks as the audio thread consumed
    for (auto& r : impl_->receives) {
        const uint64_t consumed = r->consumed.load(std::memory_order_acquire);
        if (impl_->config.devicePackets && impl_->clock) impl_->followPackets(*r, consumed);
        const uint64_t now = impl_->nowNs();
        uint64_t target = consumed + r->depth;
        // A device that asks in packets: what it took is made again one block at a time until its next packet
        const bool paced = r->depth > impl_->config.rxPrefillBlocks;
        const uint64_t paceFrom = r->packets.base + r->depth;
        if (paced) {
            const uint64_t since = now > r->packets.startNs ? now - r->packets.startNs : 0;
            target = std::min(target, paceFrom + since / impl_->blockNs());
        }
        const uint64_t missing = target > r->produced ? target - r->produced : 0;
        for (uint64_t k = 0; k < missing; ++k) {
            // AoO sees the time the audio thread asked for the block this one replaces in the queue
            uint64_t asked = r->produced >= impl_->config.rxPrefillBlocks
                                       ? r->askedNs[(r->produced - impl_->config.rxPrefillBlocks) % kStampSlots].load(std::memory_order_relaxed)
                                       : 0;
            // (in packets: the time this block was due)
            if (paced) asked = r->packets.startNs + (r->produced + 1 > paceFrom ? r->produced + 1 - paceFrom : 0) * impl_->blockNs();
            uint64_t t = Impl::stampTime(ntpNow, now, asked, ntpNow - (missing - 1 - k) * impl_->ntpBlockDelta);
            // The recentering's rate, on this sink's clock only (its sources and the other sinks keep the node's)
            r->warpTicks += r->warpPpm * 1e-6 * static_cast<double>(impl_->ntpBlockDelta);
            t += static_cast<uint64_t>(static_cast<int64_t>(r->warpTicks));
            const uint64_t p0 = Impl::steadyNs();
            const AooError err = r->sink->process(r->ptrs.data(), static_cast<AooInt32>(frames), t, nullptr, nullptr);
            impl_->prof(r->heard.load(std::memory_order_relaxed) ? AooSessionProfile::SinkProcessHeard : AooSessionProfile::SinkProcessIdle, p0);
            const bool valid = err == kAooOk;
            if (!valid && !r->remotes.empty()) impl_->sinkSilent.add();
            // A mono stream into a stereo slot: in the middle, not on the left alone (AoO leaves the other channels silent)
            if (valid && r->remoteChannels == 1) {
                for (uint32_t c = 1; c < r->channels; ++c) std::copy(r->ptrs[0], r->ptrs[0] + frames, r->ptrs[c]);
            }
            r->producedNs[r->produced % kStampSlots].store(impl_->nowNs(), std::memory_order_relaxed);  // published by the write
            AudioBlock produced{r->ptrs.data(), r->channels, frames, 0};
            bool ok = valid ? r->ring.tryWrite(ConstAudioBlock(produced), true) : r->ring.tryWriteSilence(frames, false);
            if (!ok) {
                impl_->rxOverruns.add();
                break;
            }
            ++r->produced;
        }
        if (missing > 0) {
            const uint64_t p0 = Impl::steadyNs();
            impl_->recenter(*r, missing);
            impl_->prof(AooSessionProfile::PumpRecenter, p0);
        }
    }

    // Send direction: queued audio blocks enter the AoO sources
    for (auto& s : impl_->sends) {
        uint32_t queued = s->ring.size();
        bool paced = false;
        if (impl_->config.devicePackets && impl_->clock) {
            s->packets.follow(s->pushedNs, s->taken + queued, impl_->blockNs());
            paced = s->packets.usual() > 1;
            if (paced && queued > 0) {
                // The blocks of a packet leave at the pace of the sound, those of the packets before it at once
                const uint64_t at = impl_->nowNs();
                const uint64_t since = at > s->packets.startNs ? at - s->packets.startNs : 0;
                const uint64_t due = s->packets.base + 1 + since / impl_->blockNs();
                queued = due > s->taken ? static_cast<uint32_t>(std::min<uint64_t>(queued, due - s->taken)) : 0;
            }
        }
        for (uint32_t k = 0; k < queued; ++k) {
            AudioBlock block{s->ptrs.data(), s->channels, frames, 0};
            bool valid = false;
            if (!s->ring.tryRead(block, valid)) break;
            uint64_t pushed = s->pushedNs[s->taken % kStampSlots].load(std::memory_order_relaxed);
            if (paced && s->taken >= s->packets.base) pushed = s->packets.startNs + (s->taken - s->packets.base) * impl_->blockNs();
            ++s->taken;
            const uint64_t now = impl_->nowNs();
            if (pushed != 0) impl_->txHandoff.add(now, now > pushed ? now - pushed : 0);
            // AoO sees the time the audio thread queued the block, not the time this thread runs
            const uint64_t t = Impl::stampTime(ntpNow, now, pushed, ntpNow - static_cast<uint64_t>(queued - 1 - k) * impl_->ntpBlockDelta);
            const uint64_t p0 = Impl::steadyNs();
            s->source->process(s->ptrs.data(), static_cast<AooInt32>(block.frames), t);
            impl_->prof(AooSessionProfile::SourceProcess, p0);
            impl_->sourcesFed = true;
        }
        double sr = 0.0;
        if (queued > 0 && s->source->getRealSampleRate(sr) == kAooOk && sr > 0.0) {
            s->driftPpmOut.store((sr / impl_->config.sampleRate - 1.0) * 1e6, std::memory_order_relaxed);
        }
    }

    // Diagnostics
    const uint64_t eventsStart = Impl::steadyNs();
    for (auto& s : impl_->sends) {
        if (s->source->eventsAvailable()) s->source->pollEvents();
    }
    for (auto& r : impl_->receives) {
        if (r->sink->eventsAvailable()) r->sink->pollEvents();
    }
    impl_->prof(AooSessionProfile::PumpEvents, eventsStart);
    impl_->prof(AooSessionProfile::PumpTotal, pumpStart);
}

// Network thread: measures how many blocks the audio thread asks for in a row and sets the queue's depth from it
void AooSession::Impl::followPackets(ReceiveStream& r, uint64_t consumed) {
    constexpr uint32_t kMostSpare = 5;          // blocks (ASSUMED)
    constexpr double kLowerAfterSeconds = 5.0;  // a device with smaller packets was chosen (ASSUMED)
    r.packets.follow(r.askedNs, consumed, blockNs());
    const uint32_t usual = r.packets.usual();
    const uint32_t missed = r.missed.load(std::memory_order_relaxed);
    const bool paced = r.depth > config.rxPrefillBlocks;
    // Still blocks missing well after the depth was set: the device's thread is less regular than one block
    if (paced && missed != r.missedSeen && nowSeconds - r.depthAt > 0.25 && r.spare < kMostSpare) ++r.spare;
    if (!paced) r.spare = 1;
    if (nowSeconds - r.depthAt > 0.25) r.missedSeen = missed;
    const uint32_t wanted = usual < 2 ? config.rxPrefillBlocks : std::min(usual + r.spare, r.ring.slots() - 2);

    if (wanted >= r.depth) r.neededAt = nowSeconds;
    if (wanted > r.depth) {
        // The blocks added are silence: taken from the jitter buffer at once, they would empty it
        const uint32_t added = wanted - r.depth;
        r.keep.store(wanted, std::memory_order_release);
        for (uint32_t i = 0; i < added; ++i) {
            r.producedNs[r.produced % kStampSlots].store(0, std::memory_order_relaxed);
            if (!r.ring.tryWriteSilence(config.blockFrames, false)) break;
            ++r.produced;
        }
        r.depth = wanted;
        r.depthAt = nowSeconds;
        r.missedSeen = r.missed.load(std::memory_order_relaxed);
    } else if (wanted < r.depth && nowSeconds - r.neededAt > kLowerAfterSeconds) {
        r.depth = wanted;  // the queue empties down to it, then the audio thread keeps no more than that
        r.depthAt = r.neededAt = nowSeconds;
    }
    if (r.keep.load(std::memory_order_relaxed) > r.depth && r.produced <= consumed + r.depth) r.keep.store(r.depth, std::memory_order_release);
}

// Network thread, after the sink made `blocks` blocks: averages its fill and (when enabled) sets the rate that brings it
// back to the depth
void AooSession::Impl::recenter(ReceiveStream& r, uint64_t blocks) {
    const RemoteSource* src = nullptr;
    uint32_t active = 0;
    for (const auto& remote : r.remotes) {
        if (remote.active) {
            src = &remote;
            ++active;
        }
    }
    r.activeOut.store(active, std::memory_order_relaxed);
    constexpr double kSettleSeconds = 1.0;  // after a start or a depth change AoO buffers again: the fill means nothing yet
    double ratio = 0.0;
    AooEndpoint ep{};
    if (src) ep = AooEndpoint{src->peer->bytes, src->peer->length, src->id};
    if (!src || nowSeconds - r.startedAt < kSettleSeconds || nowSeconds - r.resetAt < kSettleSeconds) {
        r.fillAverage = -1.0;
        r.fillHistoryCount = 0;
        r.fillMin = 1e9;  // a new window once the fill means something again
        r.fillMinWindowStart = -1.0;
        r.fillMinOut.store(-1.0, std::memory_order_relaxed);
        r.correcting = false;
        r.warpPpm = 0.0;
        r.fillOut.store(-1.0, std::memory_order_relaxed);
        r.ppmOut.store(0.0, std::memory_order_relaxed);
        // AoO's own fill ratio is still published (stats()), at the same pace as below
        r.fillSampleBlocks += blocks;
        if (r.fillSampleBlocks < 8) return;
        r.fillSampleBlocks = 0;
        r.ratioOut.store(src && r.sink->getBufferFillRatio(ep, ratio) == kAooOk ? ratio : -1.0, std::memory_order_relaxed);
        return;
    }
    // About one second of average: the fill moves by a block with every packet and every block made. Read every 8 blocks
    // (it takes AoO's lock; every block it cost about 7% of the P4's network task)
    r.fillSampleBlocks += blocks;
    if (r.fillAverage >= 0.0 && r.fillSampleBlocks < 8) return;
    blocks = r.fillSampleBlocks;
    r.fillSampleBlocks = 0;
    if (r.sink->getBufferFillRatio(ep, ratio) != kAooOk) return;
    r.ratioOut.store(ratio, std::memory_order_relaxed);
    const double fill = ratio * r.capacitySeconds;
    // Lowest fill per window of kFillMinWindowSeconds (the P4's status line prints every 5 s); stats() only reads it
    if (r.fillMinWindowStart < 0.0) r.fillMinWindowStart = nowSeconds;
    r.fillMin = std::min(r.fillMin, fill);
    if (nowSeconds - r.fillMinWindowStart >= kFillMinWindowSeconds) {
        r.fillMinOut.store(r.fillMin, std::memory_order_relaxed);
        r.fillMin = 1e9;
        r.fillMinWindowStart = nowSeconds;
    }
    const double blockSeconds = static_cast<double>(config.blockFrames) / config.sampleRate;
    const double alpha = std::min(1.0, static_cast<double>(blocks) * blockSeconds / 1.0);
    if (r.fillAverage < 0.0) {
        r.fillAverage = fill;
        r.lastControl = nowSeconds;
    } else {
        r.fillAverage += alpha * (fill - r.fillAverage);
    }
    r.fillOut.store(r.fillAverage, std::memory_order_relaxed);
    if (!steersFill() || nowSeconds - r.lastControl < 0.1) return;
    r.lastControl = nowSeconds;
    // Where the fill will be recenterLeadSeconds from now, from its slope over the last second (the history's oldest entry)
    const size_t slots = r.fillHistory.size();
    double slope = 0.0;  // seconds of fill per second
    if (r.fillHistoryCount >= slots) slope = (r.fillAverage - r.fillHistory[r.fillHistoryCount % slots]) / (0.1 * slots);
    r.fillHistory[r.fillHistoryCount % slots] = r.fillAverage;
    ++r.fillHistoryCount;
    // Fill above the depth: the sink's clock runs fast, its resampler takes more of the stream per block, the fill drains
    const double depth = r.latency.load(std::memory_order_relaxed);
    const double errorMs = (r.fillAverage - depth) * 1000.0;
    const double predictedMs = (r.fillAverage + slope * config.recenterLeadSeconds - depth) * 1000.0;
    if (!r.correcting && std::abs(errorMs) > 0.5) r.correcting = true;  // dead band: the average still wanders a little
    if (r.correcting && std::abs(errorMs) < 0.15 && std::abs(predictedMs) < 0.15) r.correcting = false;
    r.warpPpm = r.correcting ? std::clamp(predictedMs * config.recenterPpmPerMs, -config.recenterMaxPpm, config.recenterMaxPpm) : 0.0;
    r.ppmOut.store(r.warpPpm, std::memory_order_relaxed);
}

AooSessionProfile AooSession::profile() const {
    AooSessionProfile p;
    for (uint32_t i = 0; i < AooSessionProfile::kParts; ++i) {
        p.ns[i] = impl_->profNs[i].load(std::memory_order_relaxed);
        p.calls[i] = impl_->profCalls[i].load(std::memory_order_relaxed);
    }
    return p;
}

void AooSession::sendPending() {
    // AoO's send() of every source and sink is costly (on the P4 about 100 us for four): it runs when a block was fed, else
    // at most every millisecond for the sinks' and sources' own messages (pings, resend requests, replies)
    constexpr double kIdleSendSeconds = 0.001;
    if (!impl_->sourcesFed && impl_->nowSeconds - impl_->lastSendAt < kIdleSendSeconds) return;
    impl_->sourcesFed = false;
    impl_->lastSendAt = impl_->nowSeconds;
    for (auto& s : impl_->sends) {
        const uint64_t p0 = Impl::steadyNs();
        impl_->transport.beginBatch();  // a block goes to every sink in datagrams that differ in their header only
        s->source->send(&Impl::sendCallback, impl_.get());
        impl_->transport.endBatch();
        impl_->prof(AooSessionProfile::SourceSend, p0);
    }
    for (auto& r : impl_->receives) {
        const uint64_t p0 = Impl::steadyNs();
        r->sink->send(&Impl::sendCallback, impl_.get());
        impl_->prof(r->heard.load(std::memory_order_relaxed) ? AooSessionProfile::SinkSendHeard : AooSessionProfile::SinkSendIdle, p0);
    }
}

void AooSession::onPacket(const uint8_t* data, uint32_t size, const Endpoint& from) {
    impl_->packetsReceived.add();
    impl_->bytesReceived.add(size);
    impl_->record(EventType::AOO_PACKET_RECEIVE, 0, metrics::kNoStream, size);

    AooMsgType type;
    AooId id;
    AooInt32 offset;
    if (aoo_parsePattern(data, static_cast<AooInt32>(size), &type, &id, &offset) != kAooOk) {
        impl_->malformed.add();
        return;
    }
    const PeerAddr* addr = impl_->peerFor(from);
    if (!addr) {
        impl_->malformed.add();
        return;
    }
    impl_->peerHeard[from] = impl_->nowSeconds;

    bool handled = false;
    if (type == kAooMsgTypeSource) {
        // Messages addressed to a source (requests/pings coming from a sink)
        for (auto& s : impl_->sends) {
            if (id < 0 || static_cast<uint32_t>(id) == s->id) {
                const uint64_t p0 = Impl::steadyNs();
                handled = s->source->handleMessage(data, static_cast<AooInt32>(size), addr->bytes, addr->length) ==
                              kAooOk ||
                          handled;
                impl_->prof(AooSessionProfile::SourceMessage, p0);
            }
        }
    } else if (type == kAooMsgTypeSink) {
        // Messages addressed to a sink (data, format, start/stop from a source)
        for (auto& r : impl_->receives) {
            if (id < 0 || static_cast<uint32_t>(id) == r->id) {
                const uint64_t p0 = Impl::steadyNs();
                handled = r->sink->handleMessage(data, static_cast<AooInt32>(size), addr->bytes, addr->length) ==
                              kAooOk ||
                          handled;
                impl_->prof(AooSessionProfile::SinkMessage, p0);
            }
        }
    }
    if (!handled) impl_->malformed.add();
}

// Any thread. It never calls into AoO: on ESP-IDF a sink's per-source lock is a pthread rwlock whose try-lock fails while
// another thread is inside it, even a reader, and AoO's process() then makes a block of silence and skips the next one
// (a click the receiver heard every 5-20 s: the status, the screen and the control protocol each read the fill here)
NetworkStats AooSession::stats() {
    NetworkStats s;
    const Impl& i = *impl_;
    s.packetsSent = i.packetsSent.get();
    s.packetsReceived = i.packetsReceived.get();
    s.bytesSent = i.bytesSent.get();
    s.bytesReceived = i.bytesReceived.get();
    s.malformedPackets = i.malformed.get();
    s.blocksDropped = i.blocksDropped.get();
    s.blocksResent = i.blocksResent.get();
    s.blocksXRun = i.blocksXRun.get();
    s.sinkSilentBlocks = i.sinkSilent.get();
    s.framesResent = i.framesResent.get();
    s.bufferOverruns = i.bufferOverruns.get();
    s.bufferUnderruns = i.bufferUnderruns.get();
    s.streamStarts = i.streamStarts.get();
    s.streamStops = i.streamStops.get();
    s.txQueueOverruns = i.txOverruns.get();
    s.rxQueueUnderruns = i.rxUnderruns.get();
    s.rxQueueOverruns = i.rxOverruns.get();
    s.rxQueueTrimmed = i.rxTrimmed.get();
    s.reportedPacketLoss = i.reportedLoss.load();
    auto meter = [](const HandoffMeter& m, double& mean, double& max) {
        mean = static_cast<double>(m.lastMeanNs.load(std::memory_order_relaxed)) * 1e-3;
        max = static_cast<double>(m.lastMaxNs.load(std::memory_order_relaxed)) * 1e-3;
    };
    meter(i.txHandoff, s.txHandoffMeanUs, s.txHandoffMaxUs);
    meter(i.rxHandoff, s.rxHandoffMeanUs, s.rxHandoffMaxUs);

    s.activePeers = i.recentPeers.load(std::memory_order_relaxed);

    for (const auto& snd : i.sends) {
        s.txQueueDepth = std::max(s.txQueueDepth, snd->ring.size());
        const double ppm = snd->driftPpmOut.load(std::memory_order_relaxed);
        if (std::abs(ppm) > std::abs(s.driftPpm)) s.driftPpm = ppm;
    }
    double fillSum = 0.0;
    uint32_t fillCount = 0;
    uint32_t minDepth = 0xFFFFFFFFu;
    for (const auto& r : i.receives) {
        minDepth = std::min(minDepth, r->ring.size());
        s.activeStreams += r->activeOut.load(std::memory_order_relaxed);
        const double ratio = r->ratioOut.load(std::memory_order_relaxed);
        if (ratio >= 0.0) {
            fillSum += ratio;
            ++fillCount;
        }
    }
    s.rxQueueDepth = i.receives.empty() ? 0 : minDepth;
    double fillSecondsSum = 0.0;
    uint32_t fillSecondsCount = 0;
    for (const auto& r : i.receives) {
        const double f = r->fillOut.load(std::memory_order_relaxed);
        if (f >= 0.0) {
            fillSecondsSum += f;
            ++fillSecondsCount;
            s.activeLatencySeconds = std::max(s.activeLatencySeconds, r->latency.load(std::memory_order_relaxed));
        }
        const double m = r->fillMinOut.load(std::memory_order_relaxed);
        if (m >= 0.0 && (s.jitterBufferFillMinSeconds < 0.0 || m < s.jitterBufferFillMinSeconds)) s.jitterBufferFillMinSeconds = m;
        const double ppm = r->ppmOut.load(std::memory_order_relaxed);
        if (std::abs(ppm) > std::abs(s.recenterPpm)) s.recenterPpm = ppm;
    }
    if (fillSecondsCount > 0) s.jitterBufferFillSeconds = fillSecondsSum / fillSecondsCount;
    for (const auto& r : i.receives) s.sinkLatencySeconds = std::max(s.sinkLatencySeconds, r->latency.load(std::memory_order_relaxed));
    s.latencyChanges = i.latencyChanges.load(std::memory_order_relaxed);
    if (fillCount > 0) s.jitterBufferFill = fillSum / fillCount;
    return s;
}

}  // namespace jamzero::network
