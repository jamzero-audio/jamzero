#pragma once

#include <cstdint>

namespace jamzero::network {

// Snapshot of transport health; every value originates from the running AoO session
struct NetworkStats {
    uint64_t packetsSent = 0;
    uint64_t packetsReceived = 0;
    uint64_t bytesSent = 0;
    uint64_t bytesReceived = 0;
    uint64_t malformedPackets = 0;

    // Sink-side AoO diagnostics; "dropped" covers blocks that were lost or arrived too late
    uint64_t blocksDropped = 0;
    uint64_t blocksResent = 0;     // blocks recovered through resend requests
    uint64_t blocksXRun = 0;       // empty blocks caused by a source xrun
    uint64_t sinkSilentBlocks = 0; // blocks a sink holding a stream did not make (AoO busy or not ready): played as silence
    uint64_t framesResent = 0;     // source side: frames re-sent on request (retransmissions)
    uint64_t bufferOverruns = 0;   // jitter buffer overrun events
    uint64_t bufferUnderruns = 0;  // jitter buffer underrun events
    uint64_t streamStarts = 0;
    uint64_t streamStops = 0;

    // Bounded queues between the audio thread and AoO
    uint64_t txQueueOverruns = 0;   // audio blocks that could not be queued for sending
    uint64_t rxQueueUnderruns = 0;  // audio blocks that were not ready when the audio thread asked (while a source sends)
    uint64_t rxQueueOverruns = 0;
    uint64_t rxQueueTrimmed = 0;    // late blocks dropped so the queue keeps its depth (each would have added a block of latency)
    uint32_t txQueueDepth = 0;      // current queued blocks (max over send streams)
    uint32_t rxQueueDepth = 0;      // current queued blocks (min over receive streams)
    // Time a block spends between the two threads: queued by the audio thread until AoO's source takes it (tx), made by
    // AoO's sink until the audio thread plays it (rx); mean and largest of the last whole second (us)
    double txHandoffMeanUs = 0.0, txHandoffMaxUs = 0.0;
    double rxHandoffMeanUs = 0.0, rxHandoffMaxUs = 0.0;

    uint32_t activeStreams = 0;     // incoming streams currently in the active state
    uint32_t activePeers = 0;       // distinct remote endpoints heard within the last 3 s

    // Jitter buffer fill ratio averaged over incoming sources (0 empty .. 1 full), -1 if no source
    double jitterBufferFill = -1.0;
    // Jitter buffer fill in seconds averaged over about 1 s (mean over the receive streams), -1 while none is measured
    double jitterBufferFillSeconds = -1.0;
    double jitterBufferFillMinSeconds = -1.0;  // lowest fill of the last whole 5 s window (receive streams together), -1: none
    double activeLatencySeconds = -1.0;        // depth of the streams whose fill is measured (largest)
    // Rate the recentering stamps a sink's clock with (ppm, largest in magnitude over the receive streams); 0 when centered
    double recenterPpm = 0.0;
    // Largest jitter buffer depth over the receive streams (s), -1 without one; moves with adaptiveLatency
    double sinkLatencySeconds = -1.0;
    uint32_t latencyChanges = 0;  // depth changes made by adaptiveLatency (measurements and backoffs)
    // Largest measured local clock deviation vs. the NTP reference in ppm (from AoO's DLL), 0 if unknown
    double driftPpm = 0.0;
    // Last packet loss ratio reported by a sink ping (0..1)
    double reportedPacketLoss = 0.0;
};

}  // namespace jamzero::network
