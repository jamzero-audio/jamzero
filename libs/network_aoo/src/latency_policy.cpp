#include "jamzero/network/latency_policy.hpp"

#include <algorithm>

namespace jamzero::network {

double chooseSinkLatency(std::vector<double> rttSeconds, const LatencyPolicy& policy) {
    if (rttSeconds.size() < policy.minSamples) return policy.maxSeconds;
    std::sort(rttSeconds.begin(), rttSeconds.end());
    const double p95 = rttSeconds[std::min(rttSeconds.size() - 1, rttSeconds.size() * 95 / 100)];
    const double spread = std::max(0.0, p95 - rttSeconds.front());
    const double depth = (spread + policy.blockSeconds) * policy.margin;
    return std::clamp(depth, policy.minSeconds, policy.maxSeconds);
}

double backoffSinkLatency(double currentSeconds, const LatencyPolicy& policy) {
    return std::clamp(currentSeconds * 1.5 + policy.blockSeconds, policy.minSeconds, policy.maxSeconds);
}

double lowerSinkLatency(double currentSeconds, double floorSeconds, const LatencyPolicy& policy) {
    const double step = (currentSeconds - policy.blockSeconds) / 1.5;
    return std::clamp(std::max(step, floorSeconds), policy.minSeconds, policy.maxSeconds);
}

}  // namespace jamzero::network
