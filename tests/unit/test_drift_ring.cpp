#include "doctest.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "jamzero/desktop/drift_ring.hpp"

using jamzero::desktop::DriftRing;

namespace {

struct Run {
    double worstStep = 0.0;    // largest difference from the sample a steady sine predicts
    double worstMix = 0.0;     // the second channel is the first one inverted: what is left of their sum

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
            result.worstMix = std::max(result.worstMix, std::fabs(out[2 * i + 1] + x));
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
            CHECK(r.worstMix < 1e-5);    // the channels stay apart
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

namespace {

// A device that works in packets far larger than a callback, as WASAPI's shared mode does under RtAudio: each packet makes
// several callbacks in a row, the frames left over wait for the next one
struct PacketSide {
    double period;         // seconds between packets
    uint32_t packet;       // frames
    uint32_t call;         // frames of a callback
    double spacing;        // seconds between the callbacks of one packet
    double jitter;         // each packet late by up to this
    uint32_t seed;
    double at = 0.0;       // next callback
    uint64_t packets = 0;
    uint32_t held = 0;

    void nextPacket() {
        do {
            ++packets;
            held += packet;
        } while (held < call);
        seed = seed * 1664525u + 1013904223u;
        at = std::max(at + spacing, static_cast<double>(packets) * period + jitter * (seed >> 8) / 16777216.0);
    }
    void called() {
        held -= call;
        if (held >= call) at += spacing;
        else nextPacket();
    }
};

struct PacketRun {
    uint64_t gaps = 0;      // in all
    uint64_t lateGaps = 0;  // after the first 5 seconds
    double worstStep = 0.0; // after the first 5 seconds
    double level = 0.0;     // loudest sample of the last second: the sound does come through
    double target = 0.0;
};

PacketRun runPackets(uint32_t inPacket, uint32_t outPacket, double ppm, double jitter, double seconds = 40.0) {
    constexpr double kRate = 48000.0;
    constexpr uint32_t kCall = 64;
    const double w = 2.0 * 3.14159265358979 * 440.0 / kRate;
    DriftRing ring;
    ring.prepare(1, 48000, kCall, kCall, 48);
    PacketSide in{inPacket / (kRate * (1.0 + ppm * 1e-6)), inPacket, kCall, 20e-6, jitter, 1u};
    PacketSide out{outPacket / kRate, outPacket, kCall, 200e-6, jitter, 77u};
    in.nextPacket();
    out.nextPacket();
    out.at += 0.0037;
    std::vector<float> a(kCall), b(kCall);
    PacketRun r;
    uint64_t pushed = 0, gapsAtFive = 0;
    double y1 = 0.0, y2 = 0.0;
    while (out.at < seconds) {
        if (in.at <= out.at) {
            for (float& x : a) x = static_cast<float>(0.5 * std::sin(w * static_cast<double>(pushed++)));
            ring.push(a.data(), kCall, in.at);
            in.called();
            continue;
        }
        ring.pull(b.data(), kCall, out.at);
        const bool settled = out.at > 5.0;
        if (!settled) gapsAtFive = ring.gaps();
        for (float x : b) {
            if (settled) r.worstStep = std::max(r.worstStep, std::fabs(x - (2.0 * std::cos(w) * y1 - y2)));
            if (out.at > seconds - 1.0) r.level = std::max(r.level, static_cast<double>(std::fabs(x)));
            y2 = y1;
            y1 = x;
        }
        out.called();
    }
    r.gaps = ring.gaps();
    r.lateGaps = r.gaps - gapsAtFive;
    r.target = ring.targetFrames();
    return r;
}

}  // namespace

TEST_CASE("Devices that work in packets (WASAPI): no click either") {
    for (double ppm : {0.0, 100.0, -100.0}) {
        for (auto packets : {std::pair<uint32_t, uint32_t>{480, 480}, {480, 128}, {128, 480}, {441, 480}, {1056, 480}}) {
            CAPTURE(ppm);
            CAPTURE(packets.first);
            CAPTURE(packets.second);
            const PacketRun r = runPackets(packets.first, packets.second, ppm, 0.0003);
            CHECK(r.gaps == 0);
            CHECK(r.worstStep < 0.001);
            CHECK(r.level == doctest::Approx(0.5).epsilon(0.02));
            CHECK(r.target < packets.first + packets.second + 300.0);  // no more delay than the packets ask for
        }
    }
}

TEST_CASE("Threads later than the margin: the ring gives itself more room and the clicks stop") {
    for (double jitter : {0.002, 0.004}) {
        CAPTURE(jitter);
        const PacketRun r = runPackets(480, 480, 50.0, jitter, 120.0);
        CHECK(r.level == doctest::Approx(0.5).epsilon(0.02));
        CHECK(r.lateGaps <= 3);
        CHECK(r.target < 480 + 480 + 600.0);
    }
}

TEST_CASE("Packets measured from the times of the calls") {
    using jamzero::desktop::PacketMeter;
    // 10 ms packets delivered as 8 calls of 60 frames in a row, a few microseconds apart
    PacketMeter wasapi;
    for (int p = 0; p < 20; ++p) {
        for (int c = 0; c < 8; ++c) wasapi.add(60, p * 0.010 + c * 5e-6, 48000.0);
    }
    CHECK(wasapi.count >= 8);
    CHECK(wasapi.usual() == 480);
    // A device that calls at the pace of the sound: one call is one packet
    PacketMeter steady;
    for (int i = 0; i < 20; ++i) steady.add(128, i * 128.0 / 48000.0, 48000.0);
    CHECK(steady.usual() == 128);

    // The ring reports the capture's packet once 8 were seen
    DriftRing ring;
    ring.prepare(1, 48000, 64, 64, 48);
    std::vector<float> in(64, 0.0f);
    for (int i = 0; i < 4; ++i) ring.push(in.data(), 64, i * 64.0 / 48000.0);
    CHECK(ring.capturePacketFrames() == 0);
    for (int i = 4; i < 20; ++i) ring.push(in.data(), 64, i * 64.0 / 48000.0);
    CHECK(ring.capturePacketFrames() == 64);
}
