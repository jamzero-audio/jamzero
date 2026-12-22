// The Fuzz Maker stage on the light engine (the one the ESP32-P4 runs), against the full circuit solver.
// The limits are the gaps measured when the test was written, with some room; a change that worsens the sound or the solver shows here.
#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include "jamzero/dsp/fuzz_maker_effect.hpp"
#include "jamzero/testkit/alloc_guard.hpp"
#include "fuzz_maker/fuzz_engine.hpp"

using namespace jamzero;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;
constexpr double kPi = 3.14159265358979323846;
using Fx = dsp::FuzzMakerEffect;
using Signal = std::vector<float>;

struct Knobs {
    float volume, gate, comp, drive, stab;
};
constexpr Knobs kDefault{6.0f, 0.0f, 5.0f, 5.0f, 3.7f};

dsp::StageParams params(const Knobs& k, float inputDb = 0.0f, float outputDb = 0.0f) {
    dsp::StageParams p{};
    p[Fx::kVolume] = k.volume;
    p[Fx::kGate] = k.gate;
    p[Fx::kComp] = k.comp;
    p[Fx::kDrive] = k.drive;
    p[Fx::kStab] = k.stab;
    p[Fx::kInput] = inputDb;
    p[Fx::kOutput] = outputDb;
    return p;
}

Signal sine(double hz, double seconds, double volts) {
    Signal out(static_cast<size_t>(seconds * kRate) / kBlock * kBlock);
    for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<float>(volts * std::sin(2.0 * kPi * hz * static_cast<double>(i) / kRate));
    return out;
}

// 50 ms of a 110 Hz square wave, then silence: what is heard later is the circuit's own oscillation
Signal knock(double seconds) {
    Signal out(static_cast<size_t>(seconds * kRate) / kBlock * kBlock, 0.0f);
    for (size_t i = 0; i < kRate / 20; ++i) out[i] = (i / 218) % 2 ? 0.2f : -0.2f;
    return out;
}

void processBlock(Fx& fx, float* samples, const dsp::StageParams& p, uint64_t position) {
    float* chans[1] = {samples};
    AudioBlock block{chans, 1, kBlock, position};
    fx.process(block, block, p);
}

Signal run(Fx& fx, Signal x, const dsp::StageParams& p) {
    for (size_t at = 0; at + kBlock <= x.size(); at += kBlock) processBlock(fx, x.data() + at, p, at);
    return x;
}

Signal light(const Signal& in, const Knobs& k, long* refused = nullptr) {
    Fx fx;
    fx.prepare(kRate, kBlock);
    Signal out = run(fx, in, params(k));
    if (refused) *refused = fx.solverFailures();
    return out;
}

Signal full(const Signal& in, const Knobs& k) {
    fuzz::EngineT<float> engine(kRate, 2);
    fuzz::Knobs q;
    q.V = static_cast<double>(k.volume);
    q.G = static_cast<double>(k.gate);
    q.C = static_cast<double>(k.comp);
    q.D = static_cast<double>(k.drive);
    q.S = static_cast<double>(k.stab);
    engine.set_knobs_now(q);
    engine.recover();
    engine.set_target(q);
    Signal out(in.size());
    engine.process(in.data(), out.data(), static_cast<int>(in.size()));
    return out;
}

// Level around the mean over [from, to)
double level(const Signal& x, size_t from, size_t to) {
    double sum = 0.0, squares = 0.0;
    for (size_t i = from; i < to; ++i) {
        const double v = static_cast<double>(x[i]);
        sum += v;
        squares += v * v;
    }
    const double n = static_cast<double>(to - from);
    return std::sqrt(std::max(0.0, squares / n - sum * sum / n / n));
}

double toneLevel(const Signal& x, size_t from, size_t to, double hz) {
    double re = 0.0, im = 0.0;
    for (size_t i = from; i < to; ++i) {
        const double ph = 2.0 * kPi * hz * static_cast<double>(i) / kRate;
        re += static_cast<double>(x[i]) * std::cos(ph);
        im += static_cast<double>(x[i]) * std::sin(ph);
    }
    return 2.0 * std::hypot(re, im) / static_cast<double>(to - from);
}

// Pitch from the rising crossings of the mean, with a hysteresis
double pitch(const Signal& x, size_t from, size_t to) {
    double mean = 0.0, low = 1e9, high = -1e9;
    for (size_t i = from; i < to; ++i) {
        const double v = static_cast<double>(x[i]);
        mean += v / static_cast<double>(to - from);
        low = std::min(low, v);
        high = std::max(high, v);
    }
    const double band = 0.15 * (high - low);
    size_t first = 0, last = 0, count = 0;
    bool armed = true;
    for (size_t i = from; i < to; ++i) {
        const double v = static_cast<double>(x[i]) - mean;
        if (armed && v > band) {
            armed = false;
            if (count == 0) first = i;
            last = i;
            ++count;
        } else if (!armed && v < -band) {
            armed = true;
        }
    }
    return count > 1 ? static_cast<double>(kRate) * static_cast<double>(count - 1) / static_cast<double>(last - first) : 0.0;
}

double db(double ratio) { return 20.0 * std::log10(ratio); }

bool allFinite(const Signal& x) {
    return std::all_of(x.begin(), x.end(), [](float v) { return std::isfinite(v); });
}

constexpr size_t kFrom = 60000, kTo = 96000;  // the last 0.75 s of 2 s

}  // namespace

TEST_CASE("the light engine plays a note as the full circuit solver does") {
    const Knobs settings[] = {kDefault, {6, 0, 5, 5, 5}, {6, 3, 5, 5, 5}, {6, 7, 3, 8, 6}, {6, 2, 5, 7, 8}, {6, 8, 0, 7, 10}, {1.6f, 0.5f, 5, 7.2f, 0}, {2, 7.9f, 7.8f, 3.1f, 8.2f}};
    const struct { double hz, volts; } notes[] = {{220.0, 0.1}, {110.0, 0.02}};
    for (const Knobs& k : settings)
        for (const auto& note : notes) {
            CAPTURE(k.gate);
            CAPTURE(k.comp);
            CAPTURE(k.drive);
            CAPTURE(k.stab);
            CAPTURE(note.hz);
            const Signal in = sine(note.hz, 2.0, note.volts);
            const Signal a = light(in, k), b = full(in, k);
            REQUIRE(allFinite(a));
            CHECK(std::fabs(db(level(a, kFrom, kTo) / level(b, kFrom, kTo))) < 1.0);  // measured: 0.6 at most
            // The harmonics that make the sound: those within 12 dB of the fundamental, up to the fifth (measured: 2.3 dB at most)
            const double fundamental = toneLevel(b, kFrom, kTo, note.hz);
            for (int h = 1; h <= 5; ++h) {
                const double want = toneLevel(b, kFrom, kTo, note.hz * h);
                if (want < 0.25 * fundamental) continue;
                CAPTURE(h);
                CHECK(std::fabs(db(toneLevel(a, kFrom, kTo, note.hz * h) / want)) < 3.5);
            }
        }
}

TEST_CASE("the light engine whistles on its own at the settings where the circuit does, near its pitch") {
    const Signal in = knock(2.0);
    for (const Knobs& k : {kDefault, Knobs{6, 0, 5, 5, 5}, Knobs{6, 3, 5, 5, 5}, Knobs{1.6f, 0.5f, 5, 7.2f, 0}}) {
        CAPTURE(k.gate);
        CAPTURE(k.stab);
        const Signal a = light(in, k), b = full(in, k);
        CHECK(level(a, kFrom, kTo) > 0.05);
        CHECK(std::fabs(db(level(a, kFrom, kTo) / level(b, kFrom, kTo))) < 2.0);  // measured: 1.4 at most
        const double ratio = pitch(a, kFrom, kTo) / pitch(b, kFrom, kTo);
        CAPTURE(ratio);
        CHECK(ratio > 0.91);  // flat by 2 to 7 % at 48 kHz without oversampling
        CHECK(ratio < 1.02);
    }
}

TEST_CASE("the light engine goes quiet where the circuit does") {
    const Signal in = knock(5.0);
    const size_t from = 4 * kRate, to = in.size();
    for (const Knobs& k : {Knobs{6, 10, 0, 7, 10}, Knobs{6, 8, 0, 7, 10}, Knobs{6, 7, 3, 8, 6}, Knobs{2, 7.9f, 7.8f, 3.1f, 8.2f}}) {
        CAPTURE(k.gate);
        CAPTURE(k.comp);
        const Signal a = light(in, k);
        CHECK(level(a, from, to) < 0.02);  // the output capacitor still settles; a whistle is over 0.1
        CHECK(level(full(in, k), from, to) < 0.02);
    }
}

TEST_CASE("the light engine stays within the supply with every knob at 0, 5 or 10, from soft to loud") {
    for (double volts : {0.05, 0.3, 0.9}) {
        Signal in = sine(330.0, 0.15, volts);
        in.resize(in.size() + kRate / 20 / kBlock * kBlock, 0.0f);
        for (int n = 0; n < 243; ++n) {
            const auto at = [&](int place) { return 5.0f * static_cast<float>(n / place % 3); };
            const Knobs k{at(1), at(3), at(9), at(27), at(81)};
            CAPTURE(volts);
            CAPTURE(k.volume);
            CAPTURE(k.gate);
            CAPTURE(k.comp);
            CAPTURE(k.drive);
            CAPTURE(k.stab);
            const Signal out = light(in, k);
            float worst = 0.0f;
            for (float v : out) worst = std::isfinite(v) ? std::max(worst, std::fabs(v)) : 1e9f;
            CHECK(worst < 9.0f);  // volts at an output level of 0 dB: the supply; the full circuit reaches it too at a few corners
        }
    }
}

TEST_CASE("the whistle at high DRIVE has the swing of the circuit, without spikes") {
    // Without the 4 highest and 4 lowest samples of the half second: a lone step that does not converge remains at a setting or so of 270,
    // which one depends on the rounding of the machine
    const auto swing = [](const Signal& x) {
        Signal sorted(x.begin() + kRate / 2, x.end());
        std::sort(sorted.begin(), sorted.end());
        return sorted[sorted.size() - 5] - sorted[4];
    };
    const Signal in = knock(1.0);
    for (float drive : {8.0f, 9.5f, 9.8f, 10.0f})
        for (float stab : {2.0f, 3.7f, 7.0f})
            for (float comp : {3.0f, 5.0f, 8.0f}) {  // not 2: the threshold of the whistle, where a rounding decides whether it starts
                CAPTURE(drive);
                CAPTURE(stab);
                CAPTURE(comp);
                const Knobs k{6, 0, comp, drive, stab};
                CHECK(swing(light(in, k)) < swing(full(in, k)) + 0.5f);  // it was up to 18 V over
            }
}

TEST_CASE("the light engine sounds with COMP and STAB at 0 and DRIVE at 10") {
    const Signal in = sine(220.0, 2.0, 0.1);
    const Knobs k{6, 0, 0, 10, 0};  // COMP and DRIVE at their ends in parallel: the matrices were NaN and the stage silent
    const double a = level(light(in, k), kFrom, kTo), b = level(full(in, k), kFrom, kTo);
    CAPTURE(a);
    CAPTURE(b);
    CHECK(b > 0.05);
    CHECK(std::fabs(db(a / b)) < 1.5);
}

TEST_CASE("the light engine rarely redoes a step (what the worst blocks of the P4 are made of)") {
    const auto share = [](const Signal& in, const Knobs& k) {
        long refused = 0;
        light(in, k, &refused);
        return 100.0 * static_cast<double>(refused) / static_cast<double>(in.size());
    };
    const Signal note = sine(110.0, 2.0, 0.1), rest = knock(2.0);
    CHECK(share(rest, kDefault) < 0.5);              // self-oscillation, measured 0.05 %
    CHECK(share(rest, {6, 0, 5, 5, 5}) < 0.5);
    CHECK(share(note, kDefault) < 3.0);              // measured 0.7 to 1.6 % on notes
    CHECK(share(note, {1.6f, 0.5f, 5, 7.2f, 0}) < 3.0);
    CHECK(share(note, {6, 2, 5, 7, 8}) < 9.0);       // the worst setting known, measured 4 to 6 %
}

TEST_CASE("moving every knob of the light engine is allocation-free, stays bounded and ends at the new setting") {
    const Signal in = sine(196.0, 4.0, 0.1);
    Fx fx;
    fx.prepare(kRate, kBlock);
    Signal out = in;
    const Knobs target{6, 7, 3, 8, 6};
    testkit::AllocGuard guard;
    for (size_t at = 0; at + kBlock <= out.size(); at += kBlock) {
        const double t = static_cast<double>(at) / kRate;
        const auto turn = [&](double hz) { return static_cast<float>(5.0 + 5.0 * std::sin(2.0 * kPi * hz * t)); };
        const bool moving = t < 2.0;
        processBlock(fx, out.data() + at, params(moving ? Knobs{6, turn(0.7), turn(1.1), turn(1.7), turn(2.3)} : target), at);
    }
    CHECK(guard.allocations() == 0);
    REQUIRE(allFinite(out));
    for (float v : out) REQUIRE(std::fabs(v) < 16.0f);
    const Signal still = light(in, target);
    const size_t from = 3 * kRate, to = out.size();
    CHECK(std::fabs(db(level(out, from, to) / level(still, from, to))) < 0.5);
}

TEST_CASE("input and output levels of the light engine are plain gains around the circuit") {
    const Signal in = sine(220.0, 1.0, 0.1);
    Signal quiet = in;
    for (float& v : quiet) v *= 0.5f;
    Fx a, b, c;
    for (Fx* fx : {&a, &b, &c}) fx->prepare(kRate, kBlock);
    const Knobs k{6, 7, 3, 8, 6};
    const double base = level(run(a, in, params(k)), kRate / 2, kRate / 64 * 64);
    CHECK(level(run(b, in, params(k, 0.0f, -20.0f)), kRate / 2, kRate / 64 * 64) == doctest::Approx(0.1 * base).epsilon(0.001));
    CHECK(level(run(c, quiet, params(k, 6.0206f, 0.0f)), kRate / 2, kRate / 64 * 64) == doctest::Approx(base).epsilon(0.01));
}

TEST_CASE("the light engine recovers from an invalid sample and from a reset") {
    const Signal in = sine(220.0, 2.0, 0.1);
    const double normal = level(light(in, kDefault), kFrom, kTo);
    REQUIRE(normal > 0.1);
    for (float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()}) {
        CAPTURE(bad);
        Signal broken = in;
        broken[1000] = bad;
        Fx fx;
        fx.prepare(kRate, kBlock);
        const Signal out = run(fx, broken, params(kDefault));
        REQUIRE(allFinite(out));
        CHECK(std::fabs(db(level(out, kFrom, kTo) / normal)) < 0.5);  // it used to stay silent until the stage was built again
    }
    Fx fx;
    fx.prepare(kRate, kBlock);
    const Signal first = run(fx, in, params(kDefault));
    fx.reset();
    const Signal again = run(fx, in, params(kDefault));
    CHECK(std::fabs(db(level(again, kFrom, kTo) / level(first, kFrom, kTo))) < 0.2);
}
