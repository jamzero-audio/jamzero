#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace audionode::audiobus {

using StreamId = uint32_t;

// Where an input comes from; network inputs can never be sent back to the network
enum class InputOrigin : uint8_t { Local, Network };

struct InputSpec {
    StreamId id = 0;
    std::string name;
    InputOrigin origin = InputOrigin::Local;
    uint32_t channels = 1;
    float gainDb = 0.0f;
    bool muted = false;
    float pan = 0.0f;            // -1 = left, +1 = right
    bool monitor = true;         // mixed into the local output
    bool sendToNetwork = false;  // exposed to the network sender (local inputs only)
};

struct RoutingLimits {
    uint32_t maxInputs = 32;
    uint32_t maxChannelsPerInput = 2;
    uint32_t maxNetworkSends = 8;
};

struct RoutingSpec {
    std::vector<InputSpec> inputs;
    float masterGainDb = 0.0f;
    bool limiterEnabled = true;
    float limiterCeilingDb = -0.5f;
};

struct ValidationResult {
    std::vector<std::string> errors;
    bool ok() const noexcept { return errors.empty(); }
    // All errors joined with "; "
    std::string message() const;
};

// Checks ids, channel counts, limits and feedback-loop rules of a routing graph
ValidationResult validateRouting(const RoutingSpec& spec, const RoutingLimits& limits = {});

}  // namespace audionode::audiobus
