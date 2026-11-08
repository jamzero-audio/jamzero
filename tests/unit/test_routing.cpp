#include <doctest.h>

#include "audionode/audiobus/routing.hpp"

using namespace audionode::audiobus;

namespace {
InputSpec in(StreamId id, InputOrigin o = InputOrigin::Local, uint32_t ch = 1) {
    InputSpec s;
    s.id = id;
    s.origin = o;
    s.channels = ch;
    return s;
}
}  // namespace

TEST_CASE("a valid routing graph passes") {
    RoutingSpec spec;
    spec.inputs = {in(1), in(2, InputOrigin::Network, 2)};
    spec.inputs[0].sendToNetwork = true;
    CHECK(validateRouting(spec).ok());
}

TEST_CASE("duplicate ids are rejected") {
    RoutingSpec spec;
    spec.inputs = {in(1), in(1)};
    CHECK_FALSE(validateRouting(spec).ok());
}

TEST_CASE("channel counts and pan range are validated") {
    RoutingSpec spec;
    spec.inputs = {in(1, InputOrigin::Local, 0)};
    CHECK_FALSE(validateRouting(spec).ok());
    spec.inputs = {in(1, InputOrigin::Local, 3)};
    CHECK_FALSE(validateRouting(spec).ok());
    spec.inputs = {in(1)};
    spec.inputs[0].pan = 1.5f;
    CHECK_FALSE(validateRouting(spec).ok());
}

TEST_CASE("network inputs can never be sent back to the network") {
    RoutingSpec spec;
    spec.inputs = {in(1, InputOrigin::Network)};
    spec.inputs[0].sendToNetwork = true;
    const ValidationResult r = validateRouting(spec);
    CHECK_FALSE(r.ok());
    CHECK(r.message().find("feedback") != std::string::npos);
}

TEST_CASE("limits are enforced") {
    RoutingSpec spec;
    for (StreamId i = 1; i <= 5; ++i) spec.inputs.push_back(in(i));
    RoutingLimits limits;
    limits.maxInputs = 4;
    CHECK_FALSE(validateRouting(spec, limits).ok());

    RoutingSpec sends;
    for (StreamId i = 1; i <= 3; ++i) {
        sends.inputs.push_back(in(i));
        sends.inputs.back().sendToNetwork = true;
    }
    RoutingLimits sendLimits;
    sendLimits.maxNetworkSends = 2;
    CHECK_FALSE(validateRouting(sends, sendLimits).ok());
}
