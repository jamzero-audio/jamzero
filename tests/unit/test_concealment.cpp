#include <doctest.h>

#include <cmath>
#include <functional>
#include <set>
#include <vector>

#include "jamzero/audiobus/audio_bus.hpp"
#include "jamzero/audiobus/concealment.hpp"
#include "jamzero/testkit/alloc_guard.hpp"

using namespace jamzero;
using namespace jamzero::audiobus;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;
constexpr double kPi = 3.14159265358979323846;

// A network input fed block by block from a signal; a dropped block is never submitted and its samples are never played
// (as on a node: the late block is trimmed and the next one follows). Returns the left output.
std::vector<float> run(const std::function<float(uint64_t)>& signal, uint32_t blocks, const std::set<uint32_t>& dropped,
                       uint32_t channels = 1, std::vector<float>* right = nullptr, InputOrigin origin = InputOrigin::Network) {
    RoutingSpec spec;
    InputSpec in;
    in.id = 7;
    in.name = "remote";
    in.channels = channels;
    in.origin = origin;
    spec.inputs = {in};
    spec.limiterEnabled = false;
    AudioBus bus;
    REQUIRE(bus.configure(spec, kRate, kBlock));
    std::vector<float> l(kBlock), r(kBlock), a(kBlock), b(kBlock), outL, outR;
    for (uint32_t k = 0; k < blocks; ++k) {
        if (dropped.count(k) == 0) {
            for (uint32_t i = 0; i < kBlock; ++i) {
                const uint64_t n = static_cast<uint64_t>(k) * kBlock + i;
                a[i] = signal(n);
                b[i] = -0.5f * signal(n);  // the right side differs (stereo)
            }
            const float* ch[2] = {a.data(), b.data()};
            REQUIRE(bus.submitInput(7, ConstAudioBlock(ch, channels, kBlock, 0)));
        }
        float* o[2] = {l.data(), r.data()};
        AudioBlock out{o, 2, kBlock, 0};
        bus.process(out);
        outL.insert(outL.end(), l.begin(), l.end());
        outR.insert(outR.end(), r.begin(), r.end());
    }
    if (right) *right = outR;
    return outL;
}

// Largest sample-to-sample step from block `first` to the end of block `last` (a click is a step far above what the signal
// itself does there)
float maxStep(const std::vector<float>& x, uint32_t first, uint32_t last) {
    float m = 0.0f;
    const size_t end = std::min(x.size(), static_cast<size_t>(last + 1) * kBlock);
    for (size_t i = std::max<size_t>(static_cast<size_t>(first) * kBlock, 1); i < end; ++i) m = std::max(m, std::fabs(x[i] - x[i - 1]));
    return m;
}

// Largest difference between two outputs over blocks first..last
float maxDiff(const std::vector<float>& a, const std::vector<float>& b, uint32_t first, uint32_t last) {
    float m = 0.0f;
    for (size_t i = static_cast<size_t>(first) * kBlock; i < static_cast<size_t>(last + 1) * kBlock; ++i) m = std::max(m, std::fabs(a[i] - b[i]));
    return m;
}

float sine(uint64_t n) { return 0.5f * static_cast<float>(std::sin(2.0 * kPi * 220.0 * static_cast<double>(n) / kRate)); }

// A plucked low E: six harmonics, the higher ones dying sooner
float pluck(uint64_t n) {
    const double t = static_cast<double>(n) / kRate;
    double s = 0.0;
    for (int h = 1; h <= 6; ++h) s += std::exp(-t * (1.5 + 0.8 * h)) / h * std::sin(2.0 * kPi * 82.41 * h * t + 0.3 * h);
    return static_cast<float>(0.4 * s);
}

}  // namespace

TEST_CASE("concealment: a block missing from a steady tone leaves no click") {
    const std::vector<float> clean = run(sine, 200, {});
    for (uint32_t drop : {60u, 101u, 150u}) {
        const std::vector<float> y = run(sine, 200, {drop});
        const float natural = maxStep(clean, drop - 1, drop + 1), step = maxStep(y, drop - 1, drop + 1);
        // The concealed block continues the tone where it stopped: close to the tone itself
        const float err = maxDiff(y, clean, drop, drop);
        MESSAGE("block " << drop << ": largest step " << step << " (tone " << natural << "), concealed block within " << err);
        CHECK(step < 1.2f * natural);
        CHECK(err < 0.02f);
    }
}

TEST_CASE("concealment: a plucked note keeps its shape across one and two missing blocks") {
    const std::vector<float> clean = run(pluck, 400, {});
    for (const std::set<uint32_t>& dropped : {std::set<uint32_t>{90}, std::set<uint32_t>{200, 201}, std::set<uint32_t>{333}}) {
        const std::vector<float> y = run(pluck, 400, dropped);
        const uint32_t first = *dropped.begin(), last = *dropped.rbegin();
        const float natural = maxStep(clean, first - 1, last + 1), step = maxStep(y, first - 1, last + 1);
        const float err = maxDiff(y, clean, first, last + 1), level = maxDiff(clean, std::vector<float>(clean.size()), first, last + 1);
        MESSAGE("dropped " << first << ".." << last << ": largest step " << step << " (note " << natural << "), within " << err << " of a note at " << level);
        CHECK(step < 1.3f * natural);
        CHECK(err < 0.15f * level);
    }
}

TEST_CASE("concealment: against the former fade-out (still the behaviour of a local input)") {
    // The former handling of a missing block replayed the last one from its start with a fade-out, then the next block came
    // back at full level: two steps in 1.33 ms, heard as a click
    const std::vector<float> clean = run(pluck, 200, {});
    const std::vector<float> concealed = run(pluck, 200, {120});
    const std::vector<float> former = run(pluck, 200, {120}, 1, nullptr, InputOrigin::Local);
    const float natural = maxStep(clean, 119, 121);
    MESSAGE("largest step around the gap: concealed " << maxStep(concealed, 119, 121) << ", former "
                                                      << maxStep(former, 119, 121) << ", the note itself " << natural);
    CHECK(maxStep(former, 119, 121) > 5.0f * natural);
    CHECK(maxStep(concealed, 119, 121) < 1.3f * natural);
}

TEST_CASE("concealment: a long gap fades to silence, the stream comes back with a fade-in") {
    std::set<uint32_t> gap;
    for (uint32_t k = 100; k < 140; ++k) gap.insert(k);  // 53 ms
    const std::vector<float> clean = run(sine, 200, {});
    const std::vector<float> y = run(sine, 200, gap);
    const std::vector<float> zero(y.size(), 0.0f);
    CHECK(maxDiff(y, clean, 100, 106) < 0.02f);  // the tone goes on at full level for 10 ms
    CHECK(maxDiff(y, zero, 111, 111) < 0.5f * maxDiff(clean, zero, 108, 114));  // fading
    CHECK(maxDiff(y, zero, 115, 139) == 0.0f);  // silent after 20 ms
    CHECK(std::fabs(y[140 * kBlock]) < 0.03f);  // back with a 1 ms fade-in, not at full level at once
    CHECK(maxDiff(y, clean, 141, 199) == 0.0f);
}

TEST_CASE("concealment: stereo sides are continued each on its own") {
    std::vector<float> cleanR, yR;
    const std::vector<float> clean = run(pluck, 200, {}, 2, &cleanR);
    const std::vector<float> y = run(pluck, 200, {120}, 2, &yR);
    CHECK(maxStep(y, 119, 121) < 1.3f * maxStep(clean, 119, 121));
    CHECK(maxStep(yR, 119, 121) < 1.3f * maxStep(cleanR, 119, 121));
    // The right side is the left one at -0.5: so is its concealment
    for (uint32_t i = 0; i < kBlock; ++i) CHECK(yR[120 * kBlock + i] == doctest::Approx(-0.5f * y[120 * kBlock + i]).epsilon(1e-3));
}

TEST_CASE("concealment: nothing is invented before enough was heard, nothing is allocated") {
    Concealer c;
    c.prepare(kRate, 1, kBlock);
    std::vector<float> x(kBlock, 0.3f);
    float* ch[1] = {x.data()};
    CHECK_FALSE(c.conceal(ch, kBlock));  // no history
    for (int k = 0; k < 5; ++k) c.onReal(ch, kBlock);
    CHECK_FALSE(c.conceal(ch, kBlock));  // 6.7 ms heard: under the 7.5 ms it needs
    c.reset();
    for (int k = 0; k < 40; ++k) {
        for (uint32_t i = 0; i < kBlock; ++i) x[i] = sine(static_cast<uint64_t>(k) * kBlock + i);
        c.onReal(ch, kBlock);
    }
    jamzero::testkit::AllocGuard guard;
    CHECK(c.conceal(ch, kBlock));
    CHECK(c.match() > 0.99f);  // a tone is periodic
    // The period found is a whole number of the tone's periods (218.18 samples at 220 Hz), within a sample
    const double periods = static_cast<double>(c.period()) / (kRate / 220.0);
    CHECK(std::fabs(periods - std::round(periods)) * (kRate / 220.0) < 1.5);
    c.onReal(ch, kBlock);
    CHECK(guard.allocations() == 0);
    CHECK(c.concealments() == 1);
}
