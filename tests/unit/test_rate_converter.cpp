#include <doctest.h>

#include <cmath>
#include <cstdio>
#include <random>
#include <tuple>
#include <utility>
#include <vector>

#include "audionode/dsp/rate_converter.hpp"
#include "audionode/testkit/alloc_guard.hpp"
#include "audionode/testkit/analysis.hpp"
#include "audionode/testkit/signals.hpp"

using namespace audionode;
using audionode::dsp::RateConverter;
using testkit::Signal;

namespace {

constexpr double kPi = 3.14159265358979323846;
const uint32_t kRates[] = {44100, 48000, 88200, 96000, 176400, 192000};

// Mono conversion of a whole signal fed in chunks of `chunk` frames
Signal convert(RateConverter& rc, const Signal& in, size_t chunk) {
    Signal out(rc.maxOutFrames(in.size()) + in.size() / chunk + 2);
    size_t produced = 0;
    for (size_t done = 0; done < in.size(); done += chunk) {
        const size_t n = std::min(chunk, in.size() - done);
        const float* src[1] = {in.data() + done};
        float* dst[1] = {out.data() + produced};
        produced += rc.process(src, n, dst);
    }
    out.resize(produced);
    return out;
}

// The sine the converter should give: the input tone at the output rate, delayed by the filter
Signal expectedSine(double freq, double amp, const RateConverter& rc, size_t frames) {
    Signal s(frames);
    for (size_t n = 0; n < frames; ++n) {
        const double t = static_cast<double>(n) / rc.outRate() - rc.latencySeconds();
        s[n] = static_cast<float>(amp * std::sin(2.0 * kPi * freq * t));
    }
    return s;
}

// SNR of a converted tone against the ideal one, after the filter has filled
double toneSnr(uint32_t inRate, uint32_t outRate, double freq) {
    RateConverter rc;
    REQUIRE(rc.prepare(inRate, outRate, 1));
    const Signal in = testkit::makeSine(freq, 0.5, inRate, inRate / 2);
    const Signal out = convert(rc, in, 64);
    const Signal ref = expectedSine(freq, 0.5, rc, out.size());
    const size_t skip = static_cast<size_t>(rc.latencySeconds() * outRate * 4) + 16;
    const size_t end = out.size() - skip;  // the tail is still in the filter
    return testkit::snrDb(Signal(ref.begin() + skip, ref.begin() + end), Signal(out.begin() + skip, out.begin() + end));
}

}  // namespace

TEST_CASE("rate converter: equal rates are a bypass without delay") {
    RateConverter rc;
    REQUIRE(rc.prepare(48000, 48000, 1));
    CHECK(rc.bypass());
    CHECK(rc.latencySeconds() == 0.0);
    const Signal in = testkit::makeNoise(0.5, 300, 3);
    CHECK(convert(rc, in, 64) == in);
}

TEST_CASE("rate converter: rejects unsupported rates") {
    RateConverter rc;
    CHECK_FALSE(rc.prepare(4000, 48000, 1));
    CHECK_FALSE(rc.prepare(48000, 500000, 1));
    CHECK_FALSE(rc.prepare(48000, 44100, 0));
    CHECK_FALSE(rc.prepare(48000, 47999, 1));  // 47999 phases
}

TEST_CASE("rate converter: tones keep their level and phase at every desktop rate") {
    for (const uint32_t a : kRates) {
        for (const uint32_t b : kRates) {
            if (a == b) continue;
            for (const double f : {100.0, 1000.0, 8000.0}) {
                const double snr = toneSnr(a, b, f);
                CAPTURE(a);
                CAPTURE(b);
                CAPTURE(f);
                CHECK(snr > 60.0);
            }
        }
    }
}

TEST_CASE("rate converter: pass band is flat up to 18 kHz") {
    for (const auto& rates : {std::pair<uint32_t, uint32_t>{44100, 48000}, {48000, 44100}, {96000, 48000}, {48000, 96000}}) {
        const uint32_t a = rates.first, b = rates.second;
        RateConverter rc;
        REQUIRE(rc.prepare(a, b, 1));
        for (const double f : {50.0, 1000.0, 10000.0, 15000.0, 18000.0}) {
            const Signal out = convert(rc, testkit::makeSine(f, 0.5, a, a / 2), 128);
            const size_t skip = static_cast<size_t>(rc.latencySeconds() * b * 4) + 16;
            const double amp = testkit::toneAmplitude(out, f, b, skip, out.size() - skip);
            CAPTURE(a);
            CAPTURE(b);
            CAPTURE(f);
            CHECK(std::fabs(20.0 * std::log10(amp / 0.5)) < 0.25);
        }
    }
}

TEST_CASE("rate converter: content above the output Nyquist frequency is rejected") {
    // 48 -> 44.1 kHz: 23.5 kHz would fold to 20.6 kHz, 22.5 kHz to 21.6 kHz
    for (const auto& c : {std::tuple<uint32_t, uint32_t, double>{48000, 44100, 23500.0}, {48000, 44100, 22500.0},
                                  {96000, 48000, 26000.0}, {96000, 48000, 40000.0}, {192000, 48000, 60000.0}}) {
        const uint32_t a = std::get<0>(c), b = std::get<1>(c);
        const double f = std::get<2>(c);
        RateConverter rc;
        REQUIRE(rc.prepare(a, b, 1));
        const Signal out = convert(rc, testkit::makeSine(f, 0.5, a, a / 2), 64);
        const size_t skip = static_cast<size_t>(rc.latencySeconds() * b * 4) + 16;
        const double level = testkit::rms(out, skip, out.size() - skip) / (0.5 / std::sqrt(2.0));
        CAPTURE(a);
        CAPTURE(f);
        CHECK(20.0 * std::log10(level + 1e-12) < -60.0);
    }
}

TEST_CASE("rate converter: the output does not depend on how the input is cut") {
    RateConverter whole, pieces;
    REQUIRE(whole.prepare(44100, 48000, 1));
    REQUIRE(pieces.prepare(44100, 48000, 1));
    const Signal in = testkit::makeNoise(0.5, 20000, 9);
    const Signal a = convert(whole, in, in.size());
    std::mt19937 rng(4);
    Signal b(pieces.maxOutFrames(in.size()) + 2000);
    size_t produced = 0;
    for (size_t done = 0; done < in.size();) {
        const size_t n = std::min<size_t>(1 + rng() % 700, in.size() - done);
        const float* src[1] = {in.data() + done};
        float* dst[1] = {b.data() + produced};
        const size_t got = pieces.process(src, n, dst);
        CHECK(got <= pieces.maxOutFrames(n));
        produced += got;
        done += n;
    }
    b.resize(produced);
    CHECK(a == b);
}

TEST_CASE("rate converter: frame counts follow the exact ratio") {
    for (const uint32_t a : kRates) {
        for (const uint32_t b : kRates) {
            RateConverter rc;
            REQUIRE(rc.prepare(a, b, 1));
            const Signal out = convert(rc, Signal(static_cast<size_t>(a), 0.0f), 64);  // one second
            CAPTURE(a);
            CAPTURE(b);
            CHECK(std::llabs(static_cast<long long>(out.size()) - static_cast<long long>(b)) <= 1);
        }
    }
}

TEST_CASE("rate converter: round trip 48 -> 44.1 -> 48 kHz keeps a guitar-range signal") {
    RateConverter down, up;
    REQUIRE(down.prepare(48000, 44100, 1));
    REQUIRE(up.prepare(44100, 48000, 1));
    // Sum of tones under 10 kHz
    Signal in(48000);
    for (size_t n = 0; n < in.size(); ++n) {
        const double t = static_cast<double>(n) / 48000.0;
        in[n] = static_cast<float>(0.3 * std::sin(2 * kPi * 82.4 * t) + 0.2 * std::sin(2 * kPi * 1234.5 * t) + 0.1 * std::sin(2 * kPi * 7000.0 * t));
    }
    const Signal out = convert(up, convert(down, in, 64), 64);
    const double delay = (down.latencySeconds() + up.latencySeconds()) * 48000.0;
    const int64_t lag = testkit::bestLag(in, out, 200);
    CHECK(std::fabs(static_cast<double>(lag) - delay) <= 1.0);
    const size_t skip = 400;
    // The same tones delayed by the exact (fractional) latency
    Signal ref(out.size());
    for (size_t n = 0; n < ref.size(); ++n) {
        const double t = (static_cast<double>(n) - delay) / 48000.0;
        ref[n] = static_cast<float>(0.3 * std::sin(2 * kPi * 82.4 * t) + 0.2 * std::sin(2 * kPi * 1234.5 * t) + 0.1 * std::sin(2 * kPi * 7000.0 * t));
    }
    const size_t end = out.size() - skip;
    const double snr = testkit::snrDb(Signal(ref.begin() + skip, ref.begin() + end), Signal(out.begin() + skip, out.begin() + end));
    CHECK(snr > 60.0);
    // Latency of each direction stays near half a millisecond at the default length
    CHECK(down.latencySeconds() < 0.0006);
    CHECK(up.latencySeconds() < 0.0006);
}

TEST_CASE("rate converter: stereo channels are independent and process() does not allocate") {
    RateConverter rc;
    REQUIRE(rc.prepare(96000, 48000, 2));
    const Signal left = testkit::makeSine(440.0, 0.5, 96000, 4096);
    const Signal right(4096, 0.0f);
    Signal outL(rc.maxOutFrames(4096)), outR(rc.maxOutFrames(4096));
    const float* src[2] = {left.data(), right.data()};
    float* dst[2] = {outL.data(), outR.data()};
    size_t produced = 0;
    {
        testkit::AllocGuard guard;
        produced = rc.process(src, 4096, dst);
        CHECK(guard.allocations() == 0);
    }
    CHECK(produced > 2000);
    CHECK(testkit::peak(outR, 0, produced) == 0.0);
    CHECK(testkit::peak(outL, 0, produced) > 0.4);
}
