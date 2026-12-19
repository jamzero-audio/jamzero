#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "jamzero/audio_block.hpp"
#include "jamzero/clock.hpp"
#include "jamzero/metrics/trace_buffer.hpp"
#include "jamzero/network/endpoint.hpp"
#include "jamzero/network/network_stats.hpp"
#include "jamzero/network/packet_transport.hpp"

namespace jamzero::network {

// On-wire PCM sample format; negotiated through AoO's PCM codec, never assumed from the source resolution
enum class PcmBitDepth : uint8_t { Int16, Int24, Float32 };

struct AooSessionConfig {
    uint16_t nodeId = 0;  // used to label trace events
    uint32_t sampleRate = 48000;
    uint32_t blockFrames = 64;
    PcmBitDepth bitDepth = PcmBitDepth::Int24;
    double sinkLatencySeconds = 0.010;  // jitter buffer depth
    double sinkBurstSeconds = 0.030;    // jitter buffer room beyond the latency for a burst after a pause (ASSUMED: P4 stalls of 15-20 ms seen)
    bool dynamicResampling = true;      // AoO's DLL based clock drift compensation
    // Keeps each received stream's jitter buffer fill at its depth: the fill a stream settles at depends on how it started
    // (two boards: 2-3 ms apart between the two directions, 4-5 ms over the Internet) and nothing else moves it. The sink's
    // clock is stamped slightly fast or slow so AoO's resampler drains or fills it, never a gap (needs dynamicResampling).
    bool recenter = true;
    double recenterPpmPerMs = 50.0;  // per ms of error: AoO's rate estimate lags 3-4 s, so 80 and more oscillated (sim)
    double recenterMaxPpm = 300.0;    // 0.5 cent of pitch at most (ASSUMED inaudible)
    // The fill is steered on where it will be this long from now (its slope over the last second): AoO's rate estimate lags
    // 3-4 s, so steering on the fill itself drained it 0.5 ms below the depth on a board, and the next jitter underran
    double recenterLeadSeconds = 3.0;  // ASSUMED from that lag
    bool resendEnabled = true;          // retransmission requests for lost blocks
    double resendBufferSeconds = 0.25;  // source side history kept for retransmission
    uint32_t packetSizeBytes = 0;       // 0 = AoO default
    uint32_t txRingBlocks = 16;         // audio thread -> AoO source queue depth
    uint32_t rxRingBlocks = 16;         // AoO sink -> audio thread queue depth
    uint32_t rxPrefillBlocks = 1;       // blocks of silence queued at start; adds this much latency
    // For a sound card that asks for several blocks in a row (WASAPI's 10 ms packets, any device buffer above a block): the
    // receive queue then keeps the usual packet and a block, made one by one at the pace of the sound, so the jitter buffer
    // does not see the packets, and the blocks to send leave one by one, so the other nodes' do not either. Nothing changes
    // for a device that asks block by block. Needs the session's clock.
    bool devicePackets = false;
    // Measured jitter buffer (latency_policy.hpp): sinkLatencySeconds is the start value and the ceiling; each new source is
    // pinged for probeSeconds, then the depth drops to what the link needs; an underrun raises it again, and each
    // latencyQuietSeconds without one lowers it a step back towards the measured depth. With the recentering on, a depth
    // change only moves the fill's target (no AoO reset, no gap): AoO keeps sinkLatencySeconds as its own start depth
    bool adaptiveLatency = false;
    double probeSeconds = 2.0;
    double latencyQuietSeconds = 30.0;  // ASSUMED
    double latencyMargin = 2.0;  // ASSUMED, see LatencyPolicy
};

// One node's AoO transport: independent send streams (AoO sources) and receive streams (AoO sinks).
// The audio thread only touches bounded lock-free queues; AoO itself runs on the network side.
//
// Threading contract:
//  - pushSendBlock()/popReceiveBlock(): audio thread, real-time safe.
//  - everything else: one network-side thread (or externally serialized); never the audio thread.
// Time spent inside AoO by the network thread, per kind of call (steady clock, since the session started)
struct AooSessionProfile {
    enum Part : uint32_t {
        SinkProcessHeard,  // a sink making a block while a source sends to it
        SinkProcessIdle,   // a sink of an empty slot making its block
        SourceProcess,     // a source taking a block
        SourceSend,        // a source's send (its packets, sealed and sent through the callback)
        SinkSendHeard,     // a sink's send while a source sends to it (pings, resend requests)
        SinkSendIdle,      // a sink's send in an empty slot
        SourceMessage,     // a source handling a received message
        SinkMessage,       // a sink handling a received message (audio data)
        PumpRecenter,      // the recentering's fill sampling and rate (per stream and pump)
        PumpEvents,        // the sources' and sinks' events, polled at the end of a pump
        PumpTotal,         // the whole pump (the parts above that run in it, and the rest)
        kParts
    };
    uint64_t ns[kParts] = {};
    uint64_t calls[kParts] = {};
};

class AooSession {
public:
    // A remote endpoint silent this long no longer counts as a peer (the same delay as a LAN room member leaving)
    static constexpr double kPeerTimeoutSeconds = 3.0;

    AooSession(const AooSessionConfig& config, IPacketTransport& transport,
               metrics::TraceBuffer* trace = nullptr, const IClock* clock = nullptr);
    ~AooSession();

    AooSession(const AooSession&) = delete;
    AooSession& operator=(const AooSession&) = delete;

    // --- Setup (before start) ---

    // Creates an AoO source whose AoO id equals streamId
    bool addSendStream(uint32_t streamId, uint32_t channels, std::string* error = nullptr);
    // Creates an AoO sink whose AoO id equals sinkId; remote sources address it by this id
    bool addReceiveStream(uint32_t sinkId, uint32_t channels, std::string* error = nullptr);

    // Subscribes a remote sink to a local send stream
    bool addDestination(uint32_t sendStreamId, const Endpoint& peer, uint32_t remoteSinkId);
    bool removeDestination(uint32_t sendStreamId, const Endpoint& peer, uint32_t remoteSinkId);

    bool start();

    // Any thread: the time spent inside AoO so far
    AooSessionProfile profile() const;
    void stop();
    bool isStarted() const noexcept;

    // --- Audio thread ---

    // Queues one block for sending; false (and counted) when the bounded queue is full
    bool pushSendBlock(uint32_t streamId, const ConstAudioBlock& block) noexcept;
    // Fetches the next received block; valid=false means no remote audio (silence); false if none queued
    bool popReceiveBlock(uint32_t sinkId, AudioBlock& out, bool& valid) noexcept;

    // --- Network side ---

    // Moves queued blocks through AoO; ntpNow is the NTP time of the most recent audio block
    void pump(uint64_t ntpNow);
    // Lets AoO emit its pending packets through the transport
    void sendPending();
    // Feeds one received datagram into AoO
    void onPacket(const uint8_t* data, uint32_t size, const Endpoint& from);
    // Network thread: the nodes whose AoO packets arrived in the last kPeerTimeoutSeconds (at most `max`)
    size_t heardPeers(Endpoint* out, size_t max) const;

    // Snapshot of counters and live AoO measurements
    NetworkStats stats();

    static uint64_t ntpFromSeconds(double seconds);
    static double secondsFromNtp(uint64_t ntp);
    // The same in integers (microseconds), for the network thread's every pump and datagram: no double arithmetic
    static uint64_t ntpFromMicros(uint64_t us) noexcept {
        return ((us / 1000000) << 32) + (((us % 1000000) << 32) + 500000) / 1000000;  // to the nearest
    }
    static uint64_t microsFromNtp(uint64_t ntp) noexcept {
        return (ntp >> 32) * 1000000 + (((ntp & 0xFFFFFFFFu) * 1000000 + 0x80000000u) >> 32);  // to the nearest
    }

    // Implementation detail (public only so the .cpp helpers can name it)
    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace jamzero::network
