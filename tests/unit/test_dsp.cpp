#include <doctest.h>

#include <algorithm>
#include <cmath>

#include "jamzero/dsp/bypass.hpp"
#include "jamzero/dsp/biquad.hpp"
#include "jamzero/dsp/channel_mixer.hpp"
#include "jamzero/dsp/db.hpp"
#include "jamzero/dsp/eq.hpp"
#include "jamzero/dsp/gain.hpp"
#include "jamzero/dsp/limiter.hpp"
#include "jamzero/dsp/noise_gate.hpp"
#include "jamzero/dsp/noise_reducer.hpp"
#include "jamzero/dsp/smoothed_value.hpp"
#include "jamzero/dsp/soft_clipper.hpp"
#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/signals.hpp"
#include "test_helpers.hpp"

using namespace jamzero;
using namespace jamzero::dsp;
using namespace jamzero::testkit;
using jamzero::testing::runProcessor;

namespace {
constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;
}  // namespace

TEST_CASE("dB conversions") {
    CHECK(dbToLinear(0.0f) == doctest::Approx(1.0f));
    CHECK(dbToLinear(-6.0206f) == doctest::Approx(0.5f).epsilon(1e-3));
    CHECK(dbToLinear(20.0f) == doctest::Approx(10.0f));
    CHECK(linearToDb(1.0f) == doctest::Approx(0.0f));
    CHECK(linearToDb(0.0f) == kSilenceDb);
}

TEST_CASE("SmoothedValue ramps linearly and lands exactly on the target") {
    SmoothedValue v;
    v.prepare(1000.0, 0.01);  // 10 samples
    v.setCurrentAndTarget(0.0f);
    v.setTarget(1.0f);
    CHECK(v.isSmoothing());
    float prev = 0.0f;
    for (int i = 0; i < 10; ++i) {
        const float x = v.next();
        CHECK(x > prev);
        prev = x;
    }
    CHECK(prev == 1.0f);
    CHECK_FALSE(v.isSmoothing());
    CHECK(v.next() == 1.0f);
}

TEST_CASE("Gain applies the requested level and never steps abruptly") {
    Gain g(0.0f, 0.02);
    g.prepare(kRate, kBlock);
    const auto in = std::vector<std::vector<float>>{makeSine(440.0, 0.5, kRate, 24000)};
    g.setGainDb(-6.0206f);
    const auto out = runProcessor(g, in, kBlock);

    // Settled amplitude is half
    CHECK(peak(out[0], 12000, 24000) == doctest::Approx(0.25).epsilon(0.01));

    // The ramp must not create sample-to-sample jumps larger than the signal itself could
    double maxStep = 0.0;
    for (size_t i = 1; i < out[0].size(); ++i) maxStep = std::max<double>(maxStep, std::abs(out[0][i] - out[0][i - 1]));
    CHECK(maxStep < 0.07);  // 2*pi*440/48000*0.5 ~ 0.029 plus ramp contribution
}

TEST_CASE("Gain at 0 dB is bit-exact") {
    Gain g(0.0f);
    g.prepare(kRate, kBlock);
    const auto in = std::vector<std::vector<float>>{makeNoise(0.8, 1024, 1), makeNoise(0.8, 1024, 2)};
    const auto out = runProcessor(g, in, kBlock);
    CHECK(out[0] == in[0]);
    CHECK(out[1] == in[1]);
}

TEST_CASE("Bypass is transparent when bypassed and crossfades when toggled") {
    Gain inner(-12.0f);
    inner.prepare(kRate, kBlock);
    Bypass bp(inner, true);
    bp.prepare(kRate, kBlock);

    const auto in = std::vector<std::vector<float>>{makeSine(300.0, 0.5, kRate, 9600)};
    auto out = runProcessor(bp, in, kBlock);
    CHECK(out[0] == in[0]);

    bp.setBypassed(false);
    out = runProcessor(bp, in, kBlock);
    CHECK(peak(out[0], 4000, 9600) == doctest::Approx(0.5 * dbToLinear(-12.0f)).epsilon(0.02));
    // No click: the first sample after toggling stays close to the dry signal
    CHECK(std::abs(out[0][1] - in[0][1]) < 0.05);
}

TEST_CASE("SoftClipper bounds the output and is transparent for small signals") {
    SoftClipper c(0.0f);
    c.prepare(kRate, kBlock);
    const auto loud = std::vector<std::vector<float>>{makeSine(200.0, 8.0, kRate, 4800)};
    const auto out = runProcessor(c, loud, kBlock);
    CHECK(peak(out[0]) <= 1.0);

    const auto quiet = std::vector<std::vector<float>>{makeSine(200.0, 0.01, kRate, 4800)};
    const auto q = runProcessor(c, quiet, kBlock);
    CHECK(peak(q[0]) == doctest::Approx(0.01).epsilon(0.02));
}

TEST_CASE("fastTanh is odd, monotonic and saturates") {
    CHECK(fastTanh(0.0f) == 0.0f);
    float prev = -2.0f;
    for (float x = -4.0f; x <= 4.0f; x += 0.01f) {
        const float y = fastTanh(x);
        CHECK(y >= prev - 1e-6f);
        CHECK(y == doctest::Approx(-fastTanh(-x)));
        prev = y;
    }
    CHECK(fastTanh(10.0f) == 1.0f);
    CHECK(std::abs(fastTanh(0.5f) - std::tanh(0.5f)) < 0.01f);
}

TEST_CASE("NoiseGate opens on signal and closes on noise floor") {
    NoiseGateParams p;
    p.thresholdDb = -40.0f;
    NoiseGate gate(p);
    gate.prepare(kRate, kBlock);

    // Loud tone then very quiet noise
    auto loud = makeSine(220.0, 0.5, kRate, 9600);
    auto quiet = makeNoise(0.0005, 24000, 5);
    std::vector<float> sig = loud;
    sig.insert(sig.end(), quiet.begin(), quiet.end());
    const auto out = runProcessor(gate, {sig}, kBlock);

    CHECK(peak(out[0], 4800, 9600) == doctest::Approx(0.5).epsilon(0.02));
    // After hold + release, the noise is attenuated well below its original level
    CHECK(rms(out[0], 20000, 33600) < 0.2 * rms(sig, 20000, 33600));
    CHECK_FALSE(gate.isOpen());
}

namespace {

// Hum of the mains (fundamental and two harmonics) at an amplitude
std::vector<float> makeHum(double hz, double amplitude, size_t frames) {
    std::vector<float> out(frames);
    for (size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / kRate;
        out[i] = static_cast<float>(amplitude * (std::sin(2 * M_PI * hz * t) + 0.5 * std::sin(2 * M_PI * 3 * hz * t) + 0.3 * std::sin(2 * M_PI * 5 * hz * t)));
    }
    return out;
}

std::vector<float> reduce(const std::vector<float>& in, NoiseReducerParams params = {}, float followingDb = NoiseReducer::kReferenceGainDb) {
    NoiseReducer r;
    r.setParams(params);
    r.prepare(kRate, kBlock);
    r.setFollowingGainDb(followingDb);
    return runProcessor(r, {in}, kBlock)[0];
}

// Energy of what lies above 2 kHz (a first difference twice: +12 dB per octave)
double treble(const std::vector<float>& x, size_t from, size_t to) {
    double e = 0.0;
    for (size_t i = from + 2; i < to; ++i) {
        const double d = x[i] - 2.0 * x[i - 1] + x[i - 2];
        e += d * d;
    }
    return e;
}

}  // namespace

TEST_CASE("The noise reduction does not depend on the sizes of the calls") {
    // Quiet, loud and quiet again, so the hum canceller and the low-pass open and close
    std::vector<float> in(24000);
    for (size_t i = 0; i < in.size(); ++i) {
        const float level = i > 8000 && i < 14000 ? 0.3f : 0.0004f;
        in[i] = level * std::sin(0.05f * static_cast<float>(i)) + 0.0003f * std::sin(0.00654f * static_cast<float>(i)) + 0.0001f * std::sin(2.1f * static_cast<float>(i));
    }
    for (uint32_t rate : {44100u, 48000u, 96000u}) {
        CAPTURE(rate);
        const auto settings = NoiseReducerCore::settingsFor(0.5, rate);
        const size_t period = rate / 50;
        std::vector<float> outputs[3];
        for (size_t which = 0; which < 3; ++which) {
            NoiseReducerCore core;
            core.allocate(period, period);
            std::vector<float>& out = outputs[which];
            out = in;  // in place
            const uint32_t sizes[3][4] = {{1, 1, 1, 1}, {64, 64, 64, 64}, {37, 4, 200, 1}};
            for (size_t pos = 0, i = 0; pos < out.size(); ++i) {
                const uint32_t n = static_cast<uint32_t>(std::min<size_t>(sizes[which][i % 4], out.size() - pos));
                core.process(settings, out.data() + pos, out.data() + pos, n);
                pos += n;
            }
        }
        float peak = 0.0f, blocks = 0.0f, mixed = 0.0f;
        for (size_t i = 0; i < in.size(); ++i) {
            peak = std::max(peak, std::fabs(outputs[0][i]));
            blocks = std::max(blocks, std::fabs(outputs[0][i] - outputs[1][i]));
            mixed = std::max(mixed, std::fabs(outputs[0][i] - outputs[2][i]));
        }
        CHECK(peak > 0.2f);
        CHECK(blocks < 1e-6f * peak);
        CHECK(mixed < 1e-6f * peak);
    }
}

TEST_CASE("NoiseReducer cancels quiet hum and hiss, and lets a played note through") {
    const size_t n = kRate;  // 1 s; the second half is measured
    NoiseReducerParams full;
    full.reduction = 10.0f;
    auto changeDb = [&](const std::vector<float>& in, const std::vector<float>& out) {
        return 20.0 * std::log10(rms(out, n / 2, n) / rms(in, n / 2, n));
    };
    // Hum at -66 dBFS: cancelled at the mains setting, hardly at the other
    const auto hum = makeHum(50.0, 0.0005, n);
    CHECK(changeDb(hum, reduce(hum, full)) < -40.0);
    NoiseReducerParams sixty = full;
    sixty.mainsHz = 60.0f;
    const auto hum60 = makeHum(60.0, 0.0005, n);
    CHECK(changeDb(hum60, reduce(hum60, sixty)) < -40.0);
    // Hiss at -70 dBFS: its treble taken away
    const auto hiss = makeNoise(0.0003, n, 4);
    CHECK(10.0 * std::log10(treble(reduce(hiss, full), n / 2, n) / treble(hiss, n / 2, n)) < -20.0);
    // A note at -12 dBFS goes through
    const auto note = makeSine(196.0, 0.25, kRate, n);
    const auto played = reduce(note, full);
    const std::vector<float> a(note.begin() + 4800, note.end()), b(played.begin() + 4800, played.end());
    CHECK(snrDb(a, b) > 60.0);
    // Off at 0, more with a higher setting and with more gain after it
    CHECK(NoiseReducer::sensitivity(3.0f, 24.0f) > NoiseReducer::sensitivity(7.0f, 24.0f));
    CHECK(NoiseReducer::sensitivity(6.0f, 0.0f) > NoiseReducer::sensitivity(6.0f, 24.0f));
    CHECK(NoiseReducer::sensitivity(6.0f, 24.0f) > NoiseReducer::sensitivity(6.0f, 48.0f));
    CHECK(NoiseReducer::sensitivity(6.0f, 48.0f) == NoiseReducer::sensitivity(6.0f, 90.0f));  // the following is bounded
    NoiseReducerParams mid;
    mid.reduction = 7.0f;
    CHECK(treble(reduce(hiss, mid, 48.0f), n / 2, n) < treble(reduce(hiss, mid, 0.0f), n / 2, n));
}

TEST_CASE("Biquad low-pass attenuates above the cutoff") {
    BiquadFilter f;
    f.prepare(kRate, kBlock);
    f.setParams(FilterType::LowPass, 1000.0, 0.707);
    const auto low = runProcessor(f, {makeSine(100.0, 0.5, kRate, 9600)}, kBlock);
    f.reset();
    const auto high = runProcessor(f, {makeSine(10000.0, 0.5, kRate, 9600)}, kBlock);
    CHECK(toneAmplitude(low[0], 100.0, kRate, 4800, 9600) == doctest::Approx(0.5).epsilon(0.02));
    CHECK(toneAmplitude(high[0], 10000.0, kRate, 4800, 9600) < 0.02);
}

TEST_CASE("Peaking filter produces its design gain at the center frequency") {
    BiquadFilter f;
    f.prepare(kRate, kBlock);
    f.setParams(FilterType::Peaking, 1000.0, 1.0, 6.0);
    const auto out = runProcessor(f, {makeSine(1000.0, 0.25, kRate, 14400)}, kBlock);
    CHECK(toneAmplitude(out[0], 1000.0, kRate, 7200, 14400) == doctest::Approx(0.25 * dbToLinear(6.0f)).epsilon(0.02));
}

TEST_CASE("Flat EQ is transparent") {
    ParametricEq eq;
    eq.prepare(kRate, kBlock);
    const auto in = std::vector<std::vector<float>>{makeNoise(0.5, 4096, 9)};
    const auto out = runProcessor(eq, in, kBlock);
    CHECK(maxAbsDiff(in[0], out[0]) < 1e-4);

    eq.setBand(1, {1000.0f, 12.0f, 1.0f});
    const auto boosted = runProcessor(eq, {makeSine(1000.0, 0.1, kRate, 9600)}, kBlock);
    CHECK(toneAmplitude(boosted[0], 1000.0, kRate, 4800, 9600) > 0.3);
}

TEST_CASE("ChannelMixer presets") {
    auto m2s = ChannelMixer::monoToStereo();
    const std::vector<std::vector<float>> mono{makeSine(440.0, 0.5, kRate, 256)};
    const auto st = runProcessor(m2s, mono, kBlock, 2);
    CHECK(st[0] == mono[0]);
    CHECK(st[1] == mono[0]);

    auto s2m = ChannelMixer::stereoToMono();
    const auto back = runProcessor(s2m, st, kBlock, 1);
    CHECK(maxAbsDiff(back[0], mono[0]) < 1e-6);

    auto sw = ChannelMixer::swapStereo();
    const std::vector<std::vector<float>> lr{std::vector<float>(64, 0.25f), std::vector<float>(64, -0.5f)};
    const auto swapped = runProcessor(sw, lr, kBlock, 2);
    CHECK(swapped[0][0] == -0.5f);
    CHECK(swapped[1][0] == 0.25f);
}

TEST_CASE("Limiter never exceeds its ceiling and recovers") {
    Limiter lim(-1.0f, 50.0f);
    lim.prepare(kRate, kBlock);
    const float ceiling = dbToLinear(-1.0f);

    auto sig = makeSine(500.0, 4.0, kRate, 9600);
    const auto quiet = makeSine(500.0, 0.1, kRate, 24000);
    sig.insert(sig.end(), quiet.begin(), quiet.end());
    const auto out = runProcessor(lim, {sig, sig}, kBlock);

    CHECK(peak(out[0], 0, 9600) <= ceiling + 1e-5);
    CHECK(lim.latencySamples() == 0);
    // Gain returns to unity after the loud part
    CHECK(peak(out[0], 28800, 33600) == doctest::Approx(0.1).epsilon(0.02));
}
