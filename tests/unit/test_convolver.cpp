#include <doctest.h>

#include <algorithm>
#include <cmath>

#include "audionode/dsp/convolver.hpp"
#include "audionode/dsp/fft.hpp"
#include "audionode/testkit/analysis.hpp"
#include "audionode/testkit/reference_models.hpp"
#include "audionode/testkit/signals.hpp"
#include "test_helpers.hpp"

using namespace audionode;
using namespace audionode::dsp;
using namespace audionode::testkit;
using audionode::testing::runProcessor;

namespace {

constexpr uint32_t kRate = 48000;

// Decaying noise with a nonzero first tap, deterministic per seed
Signal makeIr(size_t taps, uint64_t seed) {
    Signal ir = makeNoise(1.0, taps, seed);
    for (size_t i = 0; i < taps; ++i) ir[i] *= std::exp(-static_cast<float>(i) / (static_cast<float>(taps) * 0.3f + 1.0f));
    ir[0] = 0.5f;
    return ir;
}

// Convolver with the IR installed and its crossfade finished, state cleared
void installAndSettle(Convolver& c, const Signal& ir, uint32_t block) {
    std::string err;
    REQUIRE_MESSAGE(c.setImpulseResponse(ir.data(), ir.size(), kRate, &err), err);
    const std::vector<std::vector<float>> silence{Signal(block * 8, 0.0f)};
    runProcessor(c, silence, block);
    c.reset();
}

Signal run(Convolver& c, const Signal& in, uint32_t block) { return runProcessor(c, {in}, block)[0]; }

}  // namespace

TEST_CASE("RealFft validates sizes and round-trips") {
    CHECK_FALSE(RealFft::isValidSize(0));
    CHECK_FALSE(RealFft::isValidSize(16));
    CHECK_FALSE(RealFft::isValidSize(100));
    CHECK(RealFft::isValidSize(32));
    CHECK(RealFft::isValidSize(512));
    CHECK_THROWS(RealFft(48));

    RealFft fft(256);
    AlignedFloats x(256), spec(256), y(256), work(256);
    const Signal noise = makeNoise(1.0, 256, 5);
    for (size_t i = 0; i < 256; ++i) x[i] = noise[i];
    fft.forward(x.data(), spec.data(), work.data());
    fft.inverse(spec.data(), y.data(), work.data());
    for (size_t i = 0; i < 256; ++i) CHECK(y[i] / 256.0f == doctest::Approx(x[i]).epsilon(1e-4).scale(1.0));
}

TEST_CASE("RealFft multiplyAccumulate is circular convolution") {
    constexpr size_t n = 64;
    RealFft fft(n);
    AlignedFloats a(n), b(n), sa(n), sb(n), acc(n), out(n), work(n);
    const Signal na = makeNoise(1.0, n, 1), nb = makeNoise(1.0, n, 2);
    for (size_t i = 0; i < n; ++i) { a[i] = na[i]; b[i] = nb[i]; }
    fft.forward(a.data(), sa.data(), work.data());
    fft.forward(b.data(), sb.data(), work.data());
    fft.multiplyAccumulate(sa.data(), sb.data(), acc.data());
    fft.inverse(acc.data(), out.data(), work.data());
    for (size_t k = 0; k < n; ++k) {
        double expected = 0.0;
        for (size_t i = 0; i < n; ++i) expected += static_cast<double>(na[i]) * nb[(k + n - i) % n];
        CHECK(out[k] == doctest::Approx(expected).epsilon(1e-4).scale(1.0));
    }
}

TEST_CASE("Convolver passes audio through without an impulse response") {
    Convolver c;
    c.prepare(kRate, 64);
    const Signal in = makeNoise(0.5, 640, 3);
    CHECK(run(c, in, 64) == in);
    CHECK(c.impulseLength() == 0);
}

TEST_CASE("Convolver matches the double-precision reference for direct and partitioned IRs") {
    const Signal input = makeNoise(0.5, 20480, 9);  // whole number of blocks: the convolver processes full partitions
    for (const uint32_t block : {64u, 128u, 256u}) {
        for (const size_t taps : {size_t{1}, size_t{2}, size_t{64}, size_t{128}, size_t{129}, size_t{1000}, size_t{3000}, size_t{8192}}) {
            CAPTURE(block);
            CAPTURE(taps);
            Convolver c;
            c.prepare(kRate, block);
            REQUIRE(c.latencySamples() == 0);
            const Signal ir = makeIr(taps, taps);
            installAndSettle(c, ir, block);
            CHECK(c.impulseLength() == taps);
            const Signal out = run(c, input, block);
            CHECK(snrDb(referenceFir(input, ir), out) > 90.0);
            CHECK(c.underflows() == 0);
        }
    }
}

TEST_CASE("Convolver handles block sizes that are not powers of two") {
    const Signal input = makeNoise(0.5, 9600, 4);
    const Signal ir = makeIr(2000, 21);

    SUBCASE("96 frames use a 32-sample partition and stay zero latency") {
        Convolver c;
        c.prepare(kRate, 96);
        CHECK(c.partitionSize() == 32);
        CHECK(c.latencySamples() == 0);
        installAndSettle(c, ir, 96);
        CHECK(snrDb(referenceFir(input, ir), run(c, input, 96)) > 90.0);
    }
    SUBCASE("100 frames fall back to a 64-sample partition with that latency") {
        Convolver c;
        c.prepare(kRate, 100);
        CHECK(c.partitionSize() == 64);
        CHECK(c.latencySamples() == 64);
        installAndSettle(c, ir, 100);
        const Signal out = run(c, input, 100);
        const Signal ref = referenceFir(input, ir);
        const Signal delayed(out.begin() + 64, out.end());
        const Signal refCut(ref.begin(), ref.end() - 64);
        CHECK(snrDb(refCut, delayed) > 90.0);
    }
}

TEST_CASE("Convolver is independent of how the stream is split into blocks") {
    const Signal input = makeNoise(0.5, 6400, 12);
    const Signal ir = makeIr(1500, 33);
    Convolver big, small;
    big.prepare(kRate, 64);
    small.prepare(kRate, 16);
    CHECK(big.partitionSize() == 64);
    CHECK(small.partitionSize() == 16);
    installAndSettle(big, ir, 64);
    installAndSettle(small, ir, 16);
    // Different partitionings of the same stream must agree
    CHECK(snrDb(run(big, input, 64), run(small, input, 16)) > 90.0);
}

TEST_CASE("Convolver reset clears the tail") {
    Convolver c;
    c.prepare(kRate, 64);
    installAndSettle(c, makeIr(3000, 5), 64);
    Signal burst = makeImpulse(64, 0, 1.0f);
    run(c, burst, 64);
    c.reset();
    const Signal out = run(c, Signal(3200, 0.0f), 64);
    CHECK(peak(out) == 0.0);
}

TEST_CASE("Convolver swaps impulse responses without stepping and converges on the new one") {
    constexpr uint32_t block = 64;
    const Signal input = makeNoise(0.5, 24000, 14);
    const Signal irA = makeIr(2500, 41), irB = makeIr(1800, 42);
    Convolver c;
    c.prepare(kRate, block);
    installAndSettle(c, irA, block);

    Signal out(input.size());
    const size_t swapBlock = 150;
    for (size_t b = 0; b * block < input.size(); ++b) {
        if (b == swapBlock) {
            std::string err;
            REQUIRE_MESSAGE(c.setImpulseResponse(irB.data(), irB.size(), kRate, &err), err);
        }
        Signal in(input.begin() + b * block, input.begin() + (b + 1) * block);
        const Signal o = runProcessor(c, {in}, block)[0];
        std::copy(o.begin(), o.end(), out.begin() + b * block);
    }
    c.reclaim();

    const Signal refA = referenceFir(input, irA), refB = referenceFir(input, irB);
    // Before the swap: IR A
    CHECK(snrDb(Signal(refA.begin(), refA.begin() + swapBlock * block), Signal(out.begin(), out.begin() + swapBlock * block)) > 90.0);
    // Well after the swap: IR B applied to the full input history (the second stage lags by up to three tail blocks)
    const size_t from = swapBlock * block + 4 * 512;
    CHECK(snrDb(Signal(refB.begin() + from, refB.end()), Signal(out.begin() + from, out.end())) > 90.0);
    // During the transition the output never leaves the range of the two responses by more than their combined size
    const double bound = 1.5 * (peak(refA) + peak(refB));
    for (size_t i = swapBlock * block; i < from; ++i) CHECK(std::fabs(out[i]) <= bound);
    CHECK(c.impulseLength() == irB.size());
}

TEST_CASE("Convolver rejects invalid impulse responses") {
    Convolver c;
    std::string err;
    const Signal ir = makeIr(100, 1);

    CHECK_FALSE(c.setImpulseResponse(ir.data(), ir.size(), kRate, &err));
    CHECK(err.find("not prepared") != std::string::npos);

    c.prepare(kRate, 64);
    CHECK_FALSE(c.setImpulseResponse(nullptr, 10, kRate, &err));
    CHECK_FALSE(c.setImpulseResponse(ir.data(), 0, kRate, &err));
    CHECK_FALSE(c.setImpulseResponse(ir.data(), ir.size(), 44100, &err));
    CHECK(err.find("sample rate") != std::string::npos);

    const Signal tooLong(c.maxImpulseLength() + 1, 0.1f);
    CHECK_FALSE(c.setImpulseResponse(tooLong.data(), tooLong.size(), kRate, &err));
    CHECK(err.find("longer") != std::string::npos);

    Signal bad = ir;
    bad[10] = std::nanf("");
    CHECK_FALSE(c.setImpulseResponse(bad.data(), bad.size(), kRate, &err));
    bad[10] = INFINITY;
    CHECK_FALSE(c.setImpulseResponse(bad.data(), bad.size(), kRate, &err));

    const Signal silent(64, 0.0f);
    CHECK_FALSE(c.setImpulseResponse(silent.data(), silent.size(), kRate, &err, true));

    CHECK(c.impulseLength() == 0);
}

TEST_CASE("Convolver normalizes to unit energy on request") {
    Convolver c;
    c.prepare(kRate, 64);
    const Signal ir = makeIr(200, 8);
    std::string err;
    REQUIRE(c.setImpulseResponse(ir.data(), ir.size(), kRate, &err, true));
    runProcessor(c, {Signal(512, 0.0f)}, 64);
    c.reset();
    const Signal out = run(c, makeImpulse(512, 0, 1.0f), 64);
    double energy = 0.0;
    for (float v : out) energy += static_cast<double>(v) * v;
    CHECK(energy == doctest::Approx(1.0).epsilon(1e-3));
}

TEST_CASE("Convolver cost estimate grows with the impulse response") {
    const CostEstimate shortIr = estimateConvolverCost(64, 96, 1, 128);
    const CostEstimate longIr = estimateConvolverCost(64, 8192, 1, 128);
    CHECK(shortIr.macsPerSample >= 96.0);
    CHECK(longIr.macsPerSample > 0.0);
    CHECK(longIr.modelBytes > shortIr.modelBytes);
    CHECK(estimateConvolverCost(64, 8192, 2, 128).macsPerSample > longIr.macsPerSample);

    Convolver c;
    c.prepare(kRate, 64);
    CHECK(c.memoryBytes() > 0);
    installAndSettle(c, makeIr(3000, 3), 64);
    CHECK(c.estimateCost().modelBytes > 0);
}

TEST_CASE("Convolver two-stage partitioning places every tap exactly") {
    constexpr uint32_t block = 64;
    for (const size_t pos : {size_t{0}, size_t{1023}, size_t{1024}, size_t{1025}, size_t{1535}, size_t{1536}, size_t{2047},
                              size_t{2048}, size_t{2049}, size_t{4095}, size_t{5000}, size_t{8191}}) {
        CAPTURE(pos);
        Convolver c;
        c.prepare(kRate, block);
        CHECK(c.tailPartitionSize() == 512);
        Signal ir(pos + 1, 0.0f);
        ir[pos] = 0.5f;
        installAndSettle(c, ir, block);
        const Signal input = makeNoise(0.5, 12288, 77);
        const Signal out = run(c, input, block);
        Signal expected(input.size(), 0.0f);
        for (size_t i = pos; i < input.size(); ++i) expected[i] = 0.5f * input[i - pos];
        CHECK(snrDb(expected, out) > 100.0);
    }
}

TEST_CASE("Convolver enables the second stage only when needed and needs fewer operations than uniform partitions") {
    Convolver withTail;
    withTail.prepare(kRate, 64);
    CHECK(withTail.tailPartitionSize() == 512);
    ConvolverConfig small;
    small.maxImpulseLength = 1024;
    Convolver headOnly(small);
    headOnly.prepare(kRate, 64);
    CHECK(headOnly.tailPartitionSize() == 0);
    // The two-stage estimate beats a hypothetical uniform partitioning of the same IR (128 partitions of 64)
    const double uniformMacs = (128.0 * 2.0 * 128.0 + 2.0 * (32.0 * 6.0 * 4.0 + 128.0)) / 64.0;
    CHECK(estimateConvolverCost(64, 8192, 1, 128).macsPerSample < 0.5 * uniformMacs);
}
