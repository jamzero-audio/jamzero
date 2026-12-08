#include <doctest.h>

#include "jamzero/network/latency_policy.hpp"

using namespace jamzero::network;

TEST_CASE("The jitter buffer follows the measured round-trip spread") {
    LatencyPolicy p;  // 64 frames at 48 kHz, 1.33 ms .. 5 ms, margin 2
    const double block = 64.0 / 48000.0;

    // A quiet cable: 0.28-0.30 ms round trips -> (0.02 ms + one block) x 2, about 2.7 ms
    std::vector<double> cable;
    for (int i = 0; i < 40; ++i) cable.push_back(0.00028 + 0.00002 * (i % 3) / 2.0);
    CHECK(chooseSinkLatency(cable, p) == doctest::Approx((0.00002 + block) * 2.0).epsilon(0.01));

    // A jittery link: spread of 3 ms -> capped at the configured 5 ms
    std::vector<double> wifi;
    for (int i = 0; i < 40; ++i) wifi.push_back(0.002 + 0.003 * (i % 10) / 9.0);
    CHECK(chooseSinkLatency(wifi, p) == doctest::Approx(0.005));

    // Too few round trips: keep the configured depth
    CHECK(chooseSinkLatency({0.0003, 0.0003}, p) == doctest::Approx(0.005));

    // A margin below one: never under one block
    LatencyPolicy tight = p;
    tight.margin = 0.5;
    CHECK(chooseSinkLatency(cable, tight) == doctest::Approx(block));

    // One late round trip among 40 does not move the p95
    std::vector<double> spike = cable;
    spike[7] = 0.02;
    CHECK(chooseSinkLatency(spike, p) == doctest::Approx(chooseSinkLatency(cable, p)));
}

TEST_CASE("An underrun raises the jitter buffer up to the configured depth") {
    LatencyPolicy p;
    const double block = 64.0 / 48000.0;
    CHECK(backoffSinkLatency(0.002, p) == doctest::Approx(0.002 * 1.5 + block));
    CHECK(backoffSinkLatency(0.004, p) == doctest::Approx(0.005));
}

TEST_CASE("A quiet time lowers the jitter buffer a step, not below the measured depth") {
    LatencyPolicy p;
    const double block = 64.0 / 48000.0;
    // The inverse of the backoff
    CHECK(lowerSinkLatency(backoffSinkLatency(0.002, p), 0.001, p) == doctest::Approx(0.002));
    CHECK(lowerSinkLatency(0.005, 0.004, p) == doctest::Approx(0.004));
    CHECK(lowerSinkLatency(0.002, 0.0, p) == doctest::Approx(block));
}
