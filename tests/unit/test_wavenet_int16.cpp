#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <string>
#include <vector>

#include "jamzero/fast_memory.hpp"
#include "jamzero/guitar/neural_model.hpp"
#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/signals.hpp"
#include "jamzero/testkit/wav.hpp"
#include "guitar_fixtures.hpp"
#include "nam_model.hpp"
#include "wavenet_int16.hpp"

using namespace jamzero;
using namespace jamzero::guitar;
using namespace jamzero::testkit;
using jamzero::testing::loadFixtureText;

namespace {

// SNR of test against ref after removing the DC part of the error
double acSnr(const std::vector<float>& ref, const std::vector<float>& test) {
    double me = 0.0, mr = 0.0;
    for (size_t i = 0; i < ref.size(); ++i) {
        me += static_cast<double>(ref[i]) - test[i];
        mr += ref[i];
    }
    me /= static_cast<double>(ref.size());
    mr /= static_cast<double>(ref.size());
    double pe = 0.0, pr = 0.0;
    for (size_t i = 0; i < ref.size(); ++i) {
        const double e = static_cast<double>(ref[i]) - test[i] - me;
        pe += e * e;
        pr += (ref[i] - mr) * (ref[i] - mr);
    }
    return pe > 0.0 ? 10.0 * std::log10(pr / pe) : 300.0;
}

template <int C>
struct Comparison {
    double snr = 0.0;
    uint64_t saturations = 0;
};

// Runs a float and an integer engine on the same input in uneven blocks
template <int C>
Comparison<C> compare(const WaveNetSpec& spec, const std::vector<float>& input) {
    NativeWaveNet<C> ref(spec);
    NativeWaveNetInt16<C> q(spec, calibrateWaveNet<C>(spec, 48000));
    std::vector<float> a(input.size()), b(input.size());
    const uint32_t blocks[] = {64, 17, 128, 1, 64, 33};
    size_t pos = 0, bi = 0;
    while (pos < input.size()) {
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(blocks[bi++ % 6], input.size() - pos));
        ref.process(input.data() + pos, a.data() + pos, n);
        q.process(input.data() + pos, b.data() + pos, n);
        pos += n;
    }
    // Skip the start: both engines begin from a prewarmed silence state, so everything counts
    return {acSnr(a, b), q.saturations()};
}

std::vector<float> scaled(const std::vector<float>& s, double peakValue) {
    double p = 0.0;
    for (const float v : s) p = std::max(p, static_cast<double>(std::fabs(v)));
    std::vector<float> out(s.size());
    for (size_t i = 0; i < s.size(); ++i) out[i] = static_cast<float>(s[i] * peakValue / p);
    return out;
}

// A random but well-conditioned network of C channels (stands in for a model that is not in the repository)
WaveNetSpec randomSpec(int channels, int layers, uint32_t seed) {
    WaveNetSpec spec;
    spec.channels = static_cast<uint32_t>(channels);
    std::mt19937 gen(seed);
    for (int i = 0; i < layers; ++i) {
        spec.kernelSizes.push_back(i % 3 == 2 ? 5 : 3);
        spec.dilations.push_back(1 << (i % 6));
    }
    std::normal_distribution<float> n01(0.0f, 1.0f);
    auto push = [&](size_t count, float sigma) {
        for (size_t i = 0; i < count; ++i) spec.weights.push_back(n01(gen) * sigma);
    };
    const size_t c = static_cast<size_t>(channels);
    push(c, 1.0f);  // rechannel
    for (int l = 0; l < layers; ++l) {
        const size_t k = static_cast<size_t>(spec.kernelSizes[static_cast<size_t>(l)]);
        push(k * c * c, 1.2f / std::sqrt(static_cast<float>(k * c)));  // conv
        push(c, 0.1f);                                                 // conv bias
        push(c, 1.0f);                                                 // mixin
        push(c * c, 0.6f / std::sqrt(static_cast<float>(c)));          // 1x1
        push(c, 0.05f);                                                // 1x1 bias
    }
    push(c * static_cast<size_t>(spec.headKernel), 0.5f / std::sqrt(static_cast<float>(c * 4)));
    spec.weights.push_back(0.01f);  // head bias
    spec.weights.push_back(0.5f);   // head scale
    REQUIRE(spec.weights.size() == waveNetWeightCount(spec));
    return spec;
}

}  // namespace

TEST_CASE("integer WaveNet follows the float engine on A2-Lite") {
    WaveNetSpec spec;
    NeuralModelInfo info;
    std::string err;
    REQUIRE_MESSAGE(parseNamModel(loadFixtureText("nam_a2_lite.nam"), spec, info, &err), err);
    REQUIRE(spec.channels == 3);
    WavData di;
    REQUIRE(readWav(std::string(JAMZERO_FIXTURE_DIR) + "/di_pluck.wav", di, &err));
    for (const double peak : {0.1, 1.0}) {
        const auto input = scaled(di.channels[0], peak);
        const auto r = compare<3>(spec, input);
        INFO("peak " << peak << " snr " << r.snr);
        CHECK(r.snr > 40.0);
        CHECK(r.saturations == 0);
    }
}

TEST_CASE("integer WaveNet follows the float engine at 8 channels") {
    const WaveNetSpec spec = randomSpec(8, 8, 7);
    std::vector<float> input = makeSweep(80.0, 8000.0, 0.8, 48000, 48000);
    const auto noise = makeNoise(0.3, 12000, 3);
    input.insert(input.end(), noise.begin(), noise.end());
    const auto r = compare<8>(spec, input);
    INFO("snr " << r.snr);
    CHECK(r.snr > 40.0);
    CHECK(r.saturations == 0);
}

TEST_CASE("integer WaveNet is reproducible and reset restores the silence state") {
    const WaveNetSpec spec = randomSpec(3, 6, 11);
    NativeWaveNetInt16<3> q(spec, calibrateWaveNet<3>(spec, 48000));
    const auto input = makeNoise(0.4, 4096, 5);
    std::vector<float> first(input.size()), second(input.size());
    q.process(input.data(), first.data(), static_cast<uint32_t>(input.size()));
    q.reset();
    q.process(input.data(), second.data(), static_cast<uint32_t>(input.size()));
    CHECK(first == second);
}

namespace {
// Runs the planar and the row layout of the integer engine side by side, in uneven blocks; they must agree sample for sample
template <int C>
void checkPlanarMatchesRows(const WaveNetSpec& spec, const std::vector<float>& input) {
    const WaveNetRanges ranges = calibrateWaveNet<C>(spec, 48000);
    NativeWaveNetInt16<C, false> rows(spec, ranges);
    NativeWaveNetInt16<C, true> planar(spec, ranges);
    std::vector<float> a(input.size()), b(input.size());
    const uint32_t blocks[] = {64, 17, 128, 1, 64, 33, 7, 200};
    size_t pos = 0, bi = 0;
    while (pos < input.size()) {
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(blocks[bi++ % 8], input.size() - pos));
        rows.process(input.data() + pos, a.data() + pos, n);
        planar.process(input.data() + pos, b.data() + pos, n);
        pos += n;
    }
    size_t differ = 0;
    for (size_t i = 0; i < a.size(); ++i) differ += a[i] != b[i] ? 1 : 0;
    CHECK(differ == 0);
    CHECK(planar.saturations() == rows.saturations());
    planar.reset();
    rows.reset();
    rows.process(input.data(), a.data(), 300);
    planar.process(input.data(), b.data(), 300);
    CHECK(std::equal(a.begin(), a.begin() + 300, b.begin()));
}
}  // namespace

TEST_CASE("the planar integer WaveNet gives the samples of the row layout, saturations included") {
    WaveNetSpec spec;
    NeuralModelInfo info;
    std::string err;
    REQUIRE_MESSAGE(parseNamModel(loadFixtureText("nam_a2_lite.nam"), spec, info, &err), err);
    REQUIRE(spec.channels == 3);
    std::vector<float> input = makeSweep(80.0, 8000.0, 0.8, 24000, 48000);
    const auto noise = makeNoise(0.5, 6000, 9);
    input.insert(input.end(), noise.begin(), noise.end());
    checkPlanarMatchesRows<3>(spec, input);
    checkPlanarMatchesRows<3>(randomSpec(3, 9, 4), scaled(makeNoise(1.0, 8000, 2), 4.0));  // driven into saturation
    checkPlanarMatchesRows<2>(randomSpec(2, 7, 6), makeNoise(0.4, 6000, 3));
}

TEST_CASE("a model plays the same samples from the platform's fast memory") {
    const WaveNetSpec spec = randomSpec(3, 9, 4), other = randomSpec(3, 7, 8);
    const WaveNetRanges ranges = calibrateWaveNet<3>(spec, 48000), otherRanges = calibrateWaveNet<3>(other, 48000);
    const auto input = makeNoise(0.4, 8000, 2);
    const auto run = [&](NativeWaveNetInt16<3>& net) {
        std::vector<float> out(input.size());
        for (size_t pos = 0; pos < input.size(); pos += 64) {
            net.process(input.data() + pos, out.data() + pos, static_cast<uint32_t>(std::min<size_t>(64, input.size() - pos)));
        }
        return out;
    };
    NativeWaveNetInt16<3> plain(spec, ranges), otherPlain(other, otherRanges);
    const auto expected = run(plain), otherExpected = run(otherPlain);

    // A block for every history, one for some of them, one for none; a guard after its end
    for (const size_t bytes : {size_t{64 * 1024}, size_t{6 * 1024}, size_t{16}}) {
        CAPTURE(bytes);
        AlignedI16 block(bytes / 2 + 8, int16_t{12345});
        setFastMemory(block.data(), bytes);
        NativeWaveNetInt16<3> a(spec, ranges), b(other, otherRanges);
        CHECK(run(a) == expected);
        CHECK(run(b) == otherExpected);  // takes the block over
        if (bytes > 16) CHECK(run(a) == expected);  // lost it: starts again from silence, never from the other model's data
        CHECK(std::all_of(block.end() - 8, block.end(), [](int16_t v) { return v == 12345; }));
        setFastMemory(nullptr, 0);
    }
}
