#pragma once

#include <cstddef>
#include <vector>

namespace jamzero::network {

// Jitter buffer depth from a measurement of the link: a stream starts with the configured (safe) depth, the sink pings the
// source for a moment, then the depth drops to what the measured jitter needs; an underrun later raises it again, and a
// quiet time lowers it back step by step to the measured depth.
struct LatencyPolicy {
    double blockSeconds = 64.0 / 48000.0;
    double minSeconds = 64.0 / 48000.0;  // never below one block
    double maxSeconds = 0.005;           // the configured depth: the start value and the ceiling
    double margin = 2.0;                 // ASSUMED: twice the measured spread plus one block
    double probeSeconds = 2.0;           // measurement time after a source appears
    size_t minSamples = 8;               // fewer round trips: keep the configured depth
};

// Depth for measured round trips: (p95 - min + one block) x margin, within [minSeconds, maxSeconds]. The round-trip spread
// stands for the arrival jitter; the block covers the sender's scheduling (it hands blocks to the network at block boundaries).
double chooseSinkLatency(std::vector<double> rttSeconds, const LatencyPolicy& policy);

// Depth after an underrun: x1.5 plus one block, up to maxSeconds
double backoffSinkLatency(double currentSeconds, const LatencyPolicy& policy);

// One step back down after a quiet time: the inverse of the backoff, not below floorSeconds (what the probe measured)
double lowerSinkLatency(double currentSeconds, double floorSeconds, const LatencyPolicy& policy);

}  // namespace jamzero::network
