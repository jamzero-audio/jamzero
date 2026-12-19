#include "doctest.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "jamzero/desktop/drift_ring.hpp"

using jamzero::desktop::DriftRing;

namespace {

struct Run {
    double worstStep = 0.0;    // largest difference from the sample a steady sine predicts

    uint64_t gaps = 0;

};

// A 440 Hz sine through the ring, the capture clock `ppm` fast, both threads up to `jitter` seconds late
Run run(double ppm, uint32_t push, uint32_t pull, double seconds, double jitter) {
    constexpr double kRate = 48000.0;
    const double w = 2.0 * 3.14159265358979 * 440.0 / kRate;
    DriftRing ring;
    ring.prepare(2, 48000, push, pull, 48);
    std::vector<float> in(push * 2), out(pull * 2);
    Run result;
    const double pushPeriod = push / (kRate * (1.0 + ppm * 1e-6)), pullPeriod = pull / kRate;
    uint64_t pushes = 0, pulls = 0, played = 0;
    uint32_t seed = 1;
    const auto late = [&] {
        seed = seed * 1664525u + 1013904223u;
        return jitter * (seed >> 8) / 16777216.0;
    };
    double nextPush = pushPeriod, nextPull = pullPeriod * 0.37;
    double a = 0.0, b = 0.0;
    while (nextPull < seconds) {
        if (nextPush <= nextPull) {
            for (uint32_t i = 0; i < push; ++i) {
                in[2 * i] = static_cast<float>(0.5 * std::sin(w * static_cast<double>(pushes * push + i)));
                in[2 * i + 1] = -in[2 * i];
            }
            ring.push(in.data(), push, nextPush);
            ++pushes;
            nextPush = static_cast<double>(pushes + 1) * pushPeriod + late();
            continue;
        }
        ring.pull(out.data(), pull, nextPull);
        for (uint32_t i = 0; i < pull; ++i) {
            const double x = out[2 * i];
            CHECK_MESSAGE(out[2 * i + 1] == doctest::Approx(-x), "the channels stay apart");
            if (played == 0 && x == 0.0) continue;
            if (++played > 4) result.worstStep = std::max(result.worstStep, std::fabs(x - (2.0 * std::cos(w) * a - b)));
            b = a;
            a = x;
        }
        ++pulls;
        nextPull = (static_cast<double>(pulls) + 0.37) * pullPeriod + late();
    }
    result.gaps = ring.gaps();
    return result;
}

}  // namespace

TEST_CASE("Two clocks apart: the sound goes through without a click") {
    for (double ppm : {0.0, 50.0, -50.0, 300.0, -300.0}) {
        for (auto sizes : {std::pair<uint32_t, uint32_t>{64, 64}, {128, 64}, {70, 64}, {480, 480}}) {
            CAPTURE(ppm);
            CAPTURE(sizes.first);
            const Run r = run(ppm, sizes.first, sizes.second, 40.0, 0.0003);
            CHECK(r.gaps == 0);
            CHECK(r.worstStep < 0.001);  // one frame lost or repeated would be about 0.03
        }
    }
}

TEST_CASE("A capture that stops plays silence, then comes back") {
    DriftRing ring;
    ring.prepare(1, 48000, 64, 64, 48);
    const std::vector<float> ones(64, 1.0f);
    std::vector<float> out(64);
    double t = 0.0;
    const auto turn = [&](bool capture) {
        t += 64.0 / 48000.0;
        if (capture) ring.push(ones.data(), 64, t);
        ring.pull(out.data(), 64, t + 0.0005);
    };
    for (int i = 0; i < 100; ++i) turn(true);
    CHECK(out[63] == 1.0f);
    for (int i = 0; i < 100; ++i) turn(false);
    CHECK(out[0] == 0.0f);
    CHECK(out[63] == 0.0f);
    CHECK(ring.gaps() == 1);
    for (int i = 0; i < 100; ++i) turn(true);
    CHECK(out[63] == 1.0f);
    CHECK(ring.gaps() == 1);
}

TEST_CASE("An output that stops does not leave a long delay behind") {
    DriftRing ring;
    ring.prepare(1, 48000, 64, 64, 48);
    std::vector<float> in(64), out(64);
    uint64_t n = 0;
    double t = 0.0;
    const auto turn = [&](bool play) {
        t += 64.0 / 48000.0;
        for (float& x : in) x = static_cast<float>(n++);
        ring.push(in.data(), 64, t);
        if (play) ring.pull(out.data(), 64, t + 0.0005);
    };
    for (int i = 0; i < 200; ++i) turn(true);
    for (int i = 0; i < 50; ++i) turn(false);
    for (int i = 0; i < 2000; ++i) turn(true);
    CHECK(static_cast<double>(n) - out[63] < ring.targetFrames() + 16);
}
