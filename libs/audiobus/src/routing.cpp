#include "audionode/audiobus/routing.hpp"

#include <cmath>
#include <set>

namespace audionode::audiobus {

std::string ValidationResult::message() const {
    std::string out;
    for (const auto& e : errors) {
        if (!out.empty()) out += "; ";
        out += e;
    }
    return out;
}

ValidationResult validateRouting(const RoutingSpec& spec, const RoutingLimits& limits) {
    ValidationResult result;
    auto fail = [&](std::string msg) { result.errors.push_back(std::move(msg)); };

    if (spec.inputs.size() > limits.maxInputs) {
        fail("too many inputs: " + std::to_string(spec.inputs.size()) + " > " + std::to_string(limits.maxInputs));
    }
    if (!std::isfinite(spec.masterGainDb)) fail("master gain is not finite");
    if (!std::isfinite(spec.limiterCeilingDb) || spec.limiterCeilingDb > 0.0f) {
        fail("limiter ceiling must be finite and <= 0 dBFS");
    }

    std::set<StreamId> seen;
    uint32_t networkSends = 0;
    for (const auto& in : spec.inputs) {
        const std::string label = "input " + std::to_string(in.id);
        if (!seen.insert(in.id).second) fail(label + ": duplicate stream id");
        if (in.channels < 1 || in.channels > limits.maxChannelsPerInput) {
            fail(label + ": channel count " + std::to_string(in.channels) + " out of range");
        }
        if (!std::isfinite(in.gainDb)) fail(label + ": gain is not finite");
        if (!std::isfinite(in.pan) || in.pan < -1.0f || in.pan > 1.0f) fail(label + ": pan must be within [-1, 1]");
        if (in.sendToNetwork) {
            if (in.origin == InputOrigin::Network) {
                fail(label + ": network input routed back to the network (feedback loop)");
            } else {
                ++networkSends;
            }
        }
    }
    if (networkSends > limits.maxNetworkSends) {
        fail("too many network send streams: " + std::to_string(networkSends));
    }
    return result;
}

}  // namespace audionode::audiobus
