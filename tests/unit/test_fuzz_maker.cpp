#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "jamzero/dsp/fuzz_maker_effect.hpp"
#include "jamzero/dsp/stage_registry.hpp"
#include "jamzero/dsp/stage_slot.hpp"
#include "jamzero/testkit/alloc_guard.hpp"
#include "fuzz_maker/fuzz_engine.hpp"

using namespace jamzero;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;
constexpr double kPi = 3.14159265358979323846;
using Fx = dsp::FuzzMakerEffect;

dsp::StageParams params(float volume, float gate, float comp, float drive, float stab, float inputDb = 0.0f, float outputDb = -12.0f) {
    dsp::StageParams p{};
    p[Fx::kVolume] = volume;
    p[Fx::kGate] = gate;
    p[Fx::kComp] = comp;
    p[Fx::kDrive] = drive;
    p[Fx::kStab] = stab;
    p[Fx::kInput] = inputDb;
    p[Fx::kOutput] = outputDb;
    return p;
}

std::vector<float> sine(double hz, double seconds, double amplitude) {
    std::vector<float> out(static_cast<size_t>(seconds * kRate));
    for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<float>(amplitude * std::sin(2.0 * kPi * hz * static_cast<double>(i) / kRate));
    return out;
}

// Runs a signal through the effect block by block; `perBlock` may change the parameters between blocks
template <typename F>
std::vector<float> run(Fx& fx, const std::vector<float>& in, dsp::StageParams p, F perBlock) {
    std::vector<float> out(in.size());
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        perBlock(offset, p);
        float* chans[1] = {out.data() + offset};
        std::copy(in.begin() + static_cast<long>(offset), in.begin() + static_cast<long>(offset + kBlock), chans[0]);
        AudioBlock block{chans, 1, kBlock, offset};
        fx.process(block, block, p);
    }
    return out;
}

std::vector<float> run(Fx& fx, const std::vector<float>& in, const dsp::StageParams& p) {
    return run(fx, in, p, [](size_t, dsp::StageParams&) {});
}

double rms(const std::vector<float>& x, size_t from, size_t to) {
    double s = 0.0;
    for (size_t i = from; i < to; ++i) s += static_cast<double>(x[i]) * x[i];
    return std::sqrt(s / static_cast<double>(to - from));
}

// Level (linear amplitude) of the component at `hz` over the samples [from, to)
double toneLevel(const std::vector<float>& x, size_t from, size_t to, double hz) {
    double re = 0.0, im = 0.0;
    for (size_t i = from; i < to; ++i) {
        const double ph = 2.0 * kPi * hz * static_cast<double>(i) / kRate;
        re += x[i] * std::cos(ph);
        im += x[i] * std::sin(ph);
    }
    return 2.0 * std::hypot(re, im) / static_cast<double>(to - from);
}

bool allFinite(const std::vector<float>& x) {
    return std::all_of(x.begin(), x.end(), [](float v) { return std::isfinite(v); });
}

}  // namespace

TEST_CASE("the stage plays exactly what the vendored circuit engine plays") {
    Fx fx;
    fx.prepare(kRate, kBlock);
    const auto p = params(7.0f, 0.0f, 5.0f, 6.0f, 3.7f, -6.0f, -12.0f);
    const auto in = sine(196.0, 1.0, 0.1);
    const auto out = run(fx, in, p);

    fuzz::EngineT<float> ref(kRate, 2);
    fuzz::Knobs k;
    k.V = 7.0;
    k.G = 0.0;
    k.C = 5.0;
    k.D = 6.0;
    k.S = 3.7;
    ref.set_knobs_now(k);
    ref.recover();
    ref.set_target(k);
    const float inGain = std::pow(10.0f, -6.0f / 20.0f), outGain = std::pow(10.0f, -12.0f / 20.0f);
    std::vector<float> scaled(in.size()), volts(in.size());
    for (size_t i = 0; i < in.size(); ++i) scaled[i] = in[i] * inGain;
    ref.process(scaled.data(), volts.data(), static_cast<int>(in.size() / kBlock * kBlock));
    double worst = 0.0;
    for (size_t i = 0; i + kBlock <= in.size(); ++i) worst = std::max(worst, static_cast<double>(std::fabs(out[i] - volts[i] * outGain)));
    CHECK(worst < 1e-5);
    CHECK(rms(out, kRate / 2, kRate) > 0.01);
}

TEST_CASE("the stage is finite and bounded on silence and on loud input at every knob corner") {
    for (float v : {0.0f, 10.0f})
        for (float g : {0.0f, 10.0f})
            for (float c : {0.0f, 10.0f})
                for (float d : {0.0f, 10.0f})
                    for (float s : {0.0f, 10.0f}) {
                        CAPTURE(v);
                        CAPTURE(g);
                        CAPTURE(c);
                        CAPTURE(d);
                        CAPTURE(s);
                        Fx fx;
                        fx.prepare(kRate, kBlock);
                        const auto p = params(v, g, c, d, s, 0.0f, -12.0f);
                        auto loud = sine(330.0, 0.4, 0.9);
                        const auto silence = std::vector<float>(kRate / 4, 0.0f);
                        loud.insert(loud.end(), silence.begin(), silence.end());
                        const auto out = run(fx, loud, p);
                        REQUIRE(allFinite(out));
                        CHECK(*std::max_element(out.begin(), out.end()) < 4.0f);
                        CHECK(*std::min_element(out.begin(), out.end()) > -4.0f);
                    }
}

// Level of the harmonics 2 to 10 together
double harmonicLevel(const std::vector<float>& x, size_t from, size_t to, double hz) {
    double sum = 0.0;
    for (int n = 2; n <= 10; ++n) sum += std::pow(toneLevel(x, from, to, n * hz), 2.0);
    return std::sqrt(sum);
}

TEST_CASE("the pedal fuzzes a guitar tone and its knobs act as on the pedal") {
    const auto in = sine(220.0, 1.5, 0.1);
    const size_t from = kRate, to = kRate + kRate / 4;
    auto render = [&](float volume, float drive) {
        Fx fx;
        fx.prepare(kRate, kBlock);
        return run(fx, in, params(volume, 0.0f, 5.0f, drive, 3.7f));
    };
    const auto base = render(7.0f, 5.0f);
    REQUIRE(allFinite(base));
    const double fundamental = toneLevel(base, from, to, 220.0);
    const double harmonics = harmonicLevel(base, from, to, 220.0);
    INFO("fundamental " << fundamental << " harmonics " << harmonics << " rms " << rms(base, from, to));
    CHECK(fundamental > 0.002);
    CHECK(harmonics > 0.3 * fundamental);  // a fuzz: which harmonic is the strongest depends on the drive (the width of the pulses)

    // Volume is a plain level after the circuit
    const double quiet = rms(render(2.0f, 5.0f), from, to), loud = rms(render(9.0f, 5.0f), from, to);
    CHECK(loud > 2.0 * quiet);
    CHECK(rms(render(0.0f, 5.0f), from, to) < 0.01 * rms(base, from, to));
}

TEST_CASE("input and output levels scale the stage") {
    const auto in = sine(220.0, 1.0, 0.05);
    Fx a, b;
    a.prepare(kRate, kBlock);
    b.prepare(kRate, kBlock);
    const auto quietOut = run(a, in, params(7.0f, 0.0f, 5.0f, 5.0f, 3.7f, 0.0f, -24.0f));
    const auto loudOut = run(b, in, params(7.0f, 0.0f, 5.0f, 5.0f, 3.7f, 0.0f, -12.0f));
    const double ratio = rms(loudOut, kRate / 2, kRate) / rms(quietOut, kRate / 2, kRate);
    CHECK(ratio == doctest::Approx(std::pow(10.0, 12.0 / 20.0)).epsilon(0.01));

    // Less level into the circuit makes a gentler fuzz: fewer harmonics relative to the fundamental
    Fx c, d;
    c.prepare(kRate, kBlock);
    d.prepare(kRate, kBlock);
    const auto soft = run(c, in, params(7.0f, 0.0f, 5.0f, 5.0f, 3.7f, -40.0f, -12.0f));
    const auto hard = run(d, in, params(7.0f, 0.0f, 5.0f, 5.0f, 3.7f, 0.0f, -12.0f));
    const auto share = [&](const std::vector<float>& x) { return harmonicLevel(x, kRate / 2, kRate, 220.0) / toneLevel(x, kRate / 2, kRate, 220.0); };
    CHECK(share(hard) > share(soft));
}

TEST_CASE("moving knobs and levels while playing is click-free and allocation-free") {
    const auto in = sine(196.0, 4.0, 0.08);
    const auto worstStep = [](const std::vector<float>& x) {
        float worst = 0.0f;
        for (size_t i = 1; i < x.size(); ++i) worst = std::max(worst, std::fabs(x[i] - x[i - 1]));
        return worst;
    };
    Fx still;
    still.prepare(kRate, kBlock);
    const auto reference = run(still, in, params(6.0f, 0.0f, 5.0f, 5.0f, 3.7f));

    Fx fx;
    fx.prepare(kRate, kBlock);
    std::vector<float> out(in.size());
    dsp::StageParams p = params(6.0f, 0.0f, 5.0f, 5.0f, 3.7f);
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        const float t = static_cast<float>(offset) / kRate;
        p[Fx::kDrive] = 5.0f + 4.0f * std::sin(2.0f * 3.14159265f * 0.5f * t);
        p[Fx::kStab] = 3.7f + 2.0f * std::sin(2.0f * 3.14159265f * 0.3f * t);
        p[Fx::kInput] = -6.0f + 6.0f * std::sin(2.0f * 3.14159265f * 0.2f * t);
        p[Fx::kOutput] = -12.0f + 3.0f * std::sin(2.0f * 3.14159265f * 0.4f * t);
        float* chans[1] = {out.data() + offset};
        std::copy(in.begin() + static_cast<long>(offset), in.begin() + static_cast<long>(offset + kBlock), chans[0]);
        AudioBlock block{chans, 1, kBlock, offset};
        fx.process(block, block, p);
    }
    CHECK(guard.allocations() == 0);
    REQUIRE(allFinite(out));
    INFO("worst step " << worstStep(out) << " with still knobs " << worstStep(reference));
    // The fuzz itself steps by a good part of its swing on every edge: moving knobs must not add a jump of another order
    CHECK(worstStep(out) < 3.0f * worstStep(reference));
}

TEST_CASE("a stage slot runs the Fuzz Maker without allocations") {
    dsp::StageSlot slot;
    slot.prepare(kRate, kBlock);
    auto fx = dsp::makeStageEffect(dsp::StageType::FuzzMaker);
    REQUIRE(fx->type() == dsp::StageType::FuzzMaker);
    fx->prepare(kRate, kBlock);
    slot.install(std::move(fx));
    slot.setParams(dsp::StageType::FuzzMaker, params(7.0f, 0.0f, 5.0f, 5.0f, 3.7f));
    slot.setEnabled(true);
    const auto in = sine(196.0, 1.0, 0.1);
    std::vector<float> out(in.size());
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        float* chans[1] = {out.data() + offset};
        std::copy(in.begin() + static_cast<long>(offset), in.begin() + static_cast<long>(offset + kBlock), chans[0]);
        AudioBlock block{chans, 1, kBlock, offset};
        slot.process(block, block);
    }
    CHECK(guard.allocations() == 0);
    REQUIRE(allFinite(out));
    CHECK(rms(out, kRate / 2, kRate) > 0.005);
}
