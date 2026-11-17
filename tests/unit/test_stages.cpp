#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "audionode/dsp/delay_effect.hpp"
#include "audionode/dsp/pitch_effect.hpp"
#include "audionode/dsp/stage_registry.hpp"
#include "audionode/dsp/stage_slot.hpp"
#include "audionode/testkit/alloc_guard.hpp"
#include "audionode/testkit/wav.hpp"
#include "audionode/tuner/pitch_detector.hpp"

using namespace audionode;

namespace {

// A one-voice whammy on top of the pitch stage: the shifted voice at `mix`, the dry signal at the rest
struct WhammyParams {
    float semitones = 12.0f;
    float mix = 1.0f;
};

class Whammy {
public:
    explicit Whammy(const WhammyParams& p) { setParams(p); }
    void prepare(uint32_t rate, uint32_t block) { fx_.prepare(rate, block); }
    void setParams(const WhammyParams& p) {
        params_ = {p.semitones, p.mix * 100.0f, 0.0f, 0.0f, (1.0f - p.mix) * 100.0f};
    }
    void process(const ConstAudioBlock& in, AudioBlock& out) { fx_.process(in, out, params_); }
    float shiftedDelaySamples() const { return fx_.voiceDelaySamples(0); }

private:
    dsp::PitchEffect fx_;
    dsp::StageParams params_{};
};

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;
constexpr double kPi = 3.14159265358979323846;

// Sustained string stand-in: decaying harmonics with a slow decay
std::vector<float> note(double hz, double seconds, double decayPerSecond = 0.5) {
    const double weights[] = {1.0, 0.8, 0.6, 0.45, 0.3, 0.2, 0.15, 0.1};
    const size_t n = static_cast<size_t>(seconds * kRate);
    std::vector<float> out(n);
    for (size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / kRate;
        double v = 0.0;
        for (size_t h = 0; h < 8; ++h) v += weights[h] * std::sin(2.0 * kPi * hz * static_cast<double>(h + 1) * t + 0.3 * static_cast<double>(h));
        out[i] = static_cast<float>(0.3 * v / 3.6 * std::exp(-decayPerSecond * t));
    }
    return out;
}

// Runs a signal through the whammy block by block; `perBlock` may change the parameters between blocks
template <typename F>
std::vector<float> render(Whammy& w, const std::vector<float>& in, F perBlock) {
    std::vector<float> out(in.size());
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        perBlock(offset);
        float* ch = out.data() + offset;
        std::copy(in.begin() + static_cast<long>(offset), in.begin() + static_cast<long>(offset + kBlock), ch);
        float* chans[1] = {ch};
        AudioBlock block{chans, 1, kBlock, offset};
        w.process(block, block);
    }
    return out;
}

std::vector<float> render(Whammy& w, const std::vector<float>& in) {
    return render(w, in, [](size_t) {});
}

// Median pitch of the last `seconds` of a signal and the share of analyses within `cents` of `expected`
struct Measure {
    double medianHz = 0.0;
    double share = 0.0;
};

Measure measure(const std::vector<float>& signal, double seconds, double expectedHz, double cents) {
    tuner::PitchDetector detector;
    REQUIRE(detector.prepare(tuner::PitchConfig{}));
    std::vector<double> found;
    const size_t start = signal.size() - static_cast<size_t>(seconds * kRate);
    size_t offset = 0;
    size_t total = 0;
    size_t good = 0;
    while (offset < signal.size()) {
        bool ready = false;
        offset += detector.push(signal.data() + offset, std::min<size_t>(signal.size() - offset, kBlock), ready);
        if (ready && offset > start) {
            ++total;
            const auto r = detector.result();
            if (r.voiced) {
                found.push_back(r.frequencyHz);
                if (std::fabs(1200.0 * std::log2(r.frequencyHz / expectedHz)) < cents) ++good;
            }
        }
    }
    Measure m;
    if (!found.empty()) {
        std::sort(found.begin(), found.end());
        m.medianHz = found[found.size() / 2];
    }
    m.share = total ? static_cast<double>(good) / static_cast<double>(total) : 0.0;
    return m;
}

// Owns a prepared whammy (the processor is not movable)
struct Rig {
    Whammy whammy;
    Rig(float semitones, float mix = 1.0f) : whammy(WhammyParams{semitones, mix}) { whammy.prepare(kRate, kBlock); }
};

}  // namespace

TEST_CASE("whammy shifts a sustained note to the requested pitch") {
    struct Case { double hz; float semis; };
    const Case cases[] = {{82.41, 12}, {82.41, 7}, {82.41, 2}, {110.0, 5}, {110.0, -5}, {164.81, 12}, {164.81, -5}, {164.81, -12}, {329.63, -12}, {329.63, 12},
                          {110.0, 24}, {220.0, -24}};
    for (const auto& c : cases) {
        CAPTURE(c.hz);
        CAPTURE(c.semis);
        Rig wRig(c.semis);
        auto& w = wRig.whammy;
        const double expected = c.hz * std::pow(2.0, c.semis / 12.0);
        const auto out = render(w, note(c.hz, 2.0));
        const Measure m = measure(out, 1.0, expected, 20.0);
        CAPTURE(m.medianHz);
        CHECK(m.share > 0.8);
        CHECK(std::fabs(1200.0 * std::log2(m.medianHz / expected)) < 10.0);
    }
}

TEST_CASE("whammy at unison and with the mix at zero passes the input through") {
    const auto in = note(196.0, 0.5);
    Rig unisonRig(0.0f);
        auto& unison = unisonRig.whammy;
    Rig dryMixRig(7.0f, 0.0f);
        auto& dryMix = dryMixRig.whammy;
    const auto a = render(unison, in);
    const auto b = render(dryMix, in);
    for (size_t i = 0; i < in.size(); ++i) {
        CHECK(a[i] == doctest::Approx(in[i]).epsilon(1.0e-6));
        CHECK(b[i] == doctest::Approx(in[i]).epsilon(1.0e-6));
    }
}

TEST_CASE("whammy keeps its latency bounded") {
    for (float semis : {12.0f, -12.0f, 5.0f}) {
        Rig wRig(semis);
        auto& w = wRig.whammy;
        float worst = 0.0f;
        const auto in = note(110.0, 2.0);
        render(w, in, [&](size_t) { worst = std::max(worst, w.shiftedDelaySamples()); });
        CAPTURE(semis);
        CHECK(worst < 0.04f * kRate);
    }
}

TEST_CASE("whammy sweeps and splices without clicks") {
    // Pure tone: the output of a clean shifter has a bounded sample-to-sample step
    std::vector<float> in(2 * kRate);
    for (size_t i = 0; i < in.size(); ++i) in[i] = 0.3f * static_cast<float>(std::sin(2.0 * kPi * 220.0 * static_cast<double>(i) / kRate));
    for (float semis : {12.0f, -12.0f}) {
        Rig wRig(0.0f);
        auto& w = wRig.whammy;
        const auto out = render(w, in, [&](size_t offset) {
            if (offset == kRate / 2) w.setParams(WhammyParams{semis, 1.0f});
            if (offset == kRate + kRate / 2) w.setParams(WhammyParams{0.0f, 1.0f});
        });
        float worst = 0.0f;
        float peak = 0.0f;
        for (size_t i = 1; i < out.size(); ++i) {
            worst = std::max(worst, std::fabs(out[i] - out[i - 1]));
            peak = std::max(peak, std::fabs(out[i]));
        }
        CAPTURE(semis);
        CHECK(peak < 0.45f);
        CHECK(worst < 0.08f);
    }
}

TEST_CASE("whammy process does not allocate") {
    Rig rig(7.0f, 0.8f);
    auto& w = rig.whammy;
    std::vector<float> buffer = note(110.0, 0.5);
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= buffer.size(); offset += kBlock) {
        if (offset % 4096 == 0) w.setParams(WhammyParams{static_cast<float>(offset / 4096 % 7) - 3.0f, 0.7f});
        float* chans[1] = {buffer.data() + offset};
        AudioBlock block{chans, 1, kBlock, offset};
        w.process(block, block);
    }
    CHECK(guard.allocations() == 0);
}

TEST_CASE("whammy shifts the recorded DI pluck") {
    testkit::WavData wav;
    REQUIRE(testkit::readWav(std::string(AUDIONODE_FIXTURE_DIR) + "/di_pluck.wav", wav));
    REQUIRE(wav.sampleRate == kRate);
    for (float semis : {12.0f, 7.0f, 5.0f}) {
        Rig rig(semis);
        const auto out = render(rig.whammy, wav.channels[0]);
        // Only the clean first part is checked: from about 0.4 s the recording has more energy at three periods than at one
        // (the unshifted detector reads it as E2 only a third of the time), so any shifter follows that longer period
        tuner::PitchDetector detector;
        REQUIRE(detector.prepare(tuner::PitchConfig{}));
        const double expected = 82.5 * std::pow(2.0, semis / 12.0);
        size_t voiced = 0;
        size_t good = 0;
        for (size_t pos = 0; pos < out.size() && pos < kRate * 2 / 5;) {
            bool ready = false;
            pos += detector.push(out.data() + pos, std::min<size_t>(out.size() - pos, kBlock), ready);
            if (ready && pos > kRate / 7 && detector.result().voiced) {
                ++voiced;
                if (std::fabs(1200.0 * std::log2(detector.result().frequencyHz / expected)) < 25.0) ++good;
            }
        }
        CAPTURE(semis);
        CHECK(voiced >= 4);
        CHECK(good == voiced);
    }
}

namespace {

// Energy of a signal at one frequency (Goertzel, magnitude per sample)
double toneLevel(const std::vector<float>& x, size_t from, double hz) {
    const double w = 2.0 * kPi * hz / kRate;
    const double c = 2.0 * std::cos(w);
    double s1 = 0.0, s2 = 0.0;
    for (size_t i = from; i < x.size(); ++i) {
        const double s = x[i] + c * s1 - s2;
        s2 = s1;
        s1 = s;
    }
    const double power = s1 * s1 + s2 * s2 - c * s1 * s2;
    return std::sqrt(std::max(power, 0.0)) / static_cast<double>(x.size() - from);
}

// Runs an effect over a signal in blocks
std::vector<float> run(dsp::StageEffect& fx, const dsp::StageParams& params, const std::vector<float>& in) {
    std::vector<float> out(in.size());
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        float* chans[1] = {out.data() + offset};
        std::copy(in.begin() + static_cast<long>(offset), in.begin() + static_cast<long>(offset + kBlock), chans[0]);
        AudioBlock block{chans, 1, kBlock, offset};
        fx.process(block, block, params);
    }
    return out;
}

size_t peakAfter(const std::vector<float>& x, size_t from, size_t to) {
    size_t at = from;
    for (size_t i = from; i < to && i < x.size(); ++i) {
        if (std::fabs(x[i]) > std::fabs(x[at])) at = i;
    }
    return at;
}

std::vector<float> sine(double hz, double seconds, double amplitude) {
    std::vector<float> x(static_cast<size_t>(seconds * kRate));
    for (size_t i = 0; i < x.size(); ++i) x[i] = static_cast<float>(amplitude * std::sin(2.0 * kPi * hz * static_cast<double>(i) / kRate));
    return x;
}

std::vector<float> impulse(size_t frames) {
    std::vector<float> x(frames, 0.0f);
    x[64] = 1.0f;
    return x;
}

}  // namespace

TEST_CASE("the pitch stage plays two voices at once") {
    dsp::PitchEffect fx;
    fx.prepare(kRate, kBlock);
    // Octave up and octave down of E3, no dry signal
    const dsp::StageParams params = {12.0f, 100.0f, -12.0f, 100.0f, 0.0f};
    const auto out = run(fx, params, note(164.81, 2.5, 0.2));
    const size_t from = kRate;
    const double up = toneLevel(out, from, 329.62);
    const double down = toneLevel(out, from, 82.41);
    const double neutral = toneLevel(out, from, 123.6);
    CHECK(up > 8.0 * neutral);
    CHECK(down > 8.0 * neutral);
}

TEST_CASE("a pitch voice that is switched off and on again stays clean") {
    dsp::PitchEffect fx;
    fx.prepare(kRate, kBlock);
    const auto in = note(196.0, 3.0, 0.1);
    dsp::StageParams params = {7.0f, 50.0f, -5.0f, 0.0f, 100.0f};
    std::vector<float> out(in.size());
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        params[3] = (offset / (kRate / 2)) % 2 == 0 ? 0.0f : 80.0f;  // the second voice comes and goes every half second
        float* chans[1] = {out.data() + offset};
        std::copy(in.begin() + static_cast<long>(offset), in.begin() + static_cast<long>(offset + kBlock), chans[0]);
        AudioBlock block{chans, 1, kBlock, offset};
        fx.process(block, block, params);
    }
    float peak = 0.0f;
    for (float v : out) {
        REQUIRE(std::isfinite(v));
        peak = std::max(peak, std::fabs(v));
    }
    CHECK(peak < 1.0f);
}

TEST_CASE("every delay type repeats at its time and with its feedback") {
    struct Case { dsp::DelayEffect::Kind kind; float mod; };
    for (const Case c : {Case{dsp::DelayEffect::Kind::Digital, 0.0f}, Case{dsp::DelayEffect::Kind::Analog, 0.0f}, Case{dsp::DelayEffect::Kind::Tape, 0.0f}}) {
        dsp::DelayEffect fx(c.kind);
        fx.prepare(kRate, kBlock);
        // 100 ms, half of each repeat fed back, echo at full level, bright, no modulation
        const dsp::StageParams params = {100.0f, 50.0f, 100.0f, 100.0f, c.mod, 0.0f};
        const auto out = run(fx, params, impulse(kRate));
        const size_t first = peakAfter(out, 1000, 7000);
        const size_t second = peakAfter(out, 7000, 12000);
        CAPTURE(static_cast<int>(c.kind));
        CHECK(first == doctest::Approx(64.0 + 4800.0).epsilon(0.002));
        CHECK(second == doctest::Approx(64.0 + 9600.0).epsilon(0.002));
        // The repeat is quieter than the previous one by about the feedback (filters and saturation take a little more)
        const double ratio = std::fabs(out[second]) / std::fabs(out[first]);
        CHECK(ratio > (c.kind == dsp::DelayEffect::Kind::Digital ? 0.3 : 0.05));
        CHECK(ratio < 0.55);
        CHECK(std::fabs(out[64]) == doctest::Approx(1.0).epsilon(1.0e-6));  // the dry signal is untouched
    }
}

TEST_CASE("a delay with its level at zero is transparent and a long feedback stays bounded") {
    const dsp::DelayEffect::Kind kinds[] = {dsp::DelayEffect::Kind::Digital, dsp::DelayEffect::Kind::Analog, dsp::DelayEffect::Kind::Tape};
    for (const auto kind : kinds) {
        dsp::DelayEffect fx(kind);
        fx.prepare(kRate, kBlock);
        const auto in = note(220.0, 0.5);
        const auto dry = run(fx, {200.0f, 60.0f, 0.0f, 50.0f, 50.0f, 0.0f}, in);
        for (size_t i = 0; i < in.size(); ++i) CHECK(dry[i] == in[i]);

        dsp::DelayEffect loud(kind);
        loud.prepare(kRate, kBlock);
        std::vector<float> noise(4 * kRate);
        uint32_t seed = 1;
        for (auto& v : noise) {
            seed = seed * 1664525u + 1013904223u;
            v = (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f) * 0.3f;
        }
        const auto out = run(loud, {30.0f, 95.0f, 100.0f, 100.0f, 100.0f, 0.0f}, noise);
        float peak = 0.0f;
        for (float v : out) {
            REQUIRE(std::isfinite(v));
            peak = std::max(peak, std::fabs(v));
        }
        CHECK(peak < 8.0f);
    }
}

TEST_CASE("modulated delays move their repeats and keep them bounded in time") {
    for (const auto kind : {dsp::DelayEffect::Kind::Analog, dsp::DelayEffect::Kind::Tape}) {
        dsp::DelayEffect fx(kind);
        fx.prepare(kRate, kBlock);
        const auto out = run(fx, {100.0f, 0.0f, 100.0f, 100.0f, 100.0f, 0.0f}, impulse(kRate));
        const size_t at = peakAfter(out, 1000, 9000);
        // At most 2.5 ms of wow plus 0.25 ms of flutter around the set time
        CHECK(std::abs(static_cast<long>(at) - 4864) < 4 * 48 + 8);
    }
}

TEST_CASE("a stage slot switches effect types and enabled states without clicks or allocations") {
    dsp::StageSlot slot;
    slot.prepare(kRate, kBlock);
    auto install = [&](dsp::StageType type, const dsp::StageParams& params) {
        auto fx = dsp::makeStageEffect(type);
        fx->prepare(kRate, kBlock);
        slot.install(std::move(fx));
        slot.setParams(type, params);
    };
    install(dsp::StageType::DelayDigital, {100.0f, 40.0f, 60.0f, 70.0f, 0.0f, 0.0f});
    slot.setEnabled(true);
    CHECK(slot.installedType() == dsp::StageType::DelayDigital);

    const auto in = sine(196.0, 4.0, 0.3);
    std::vector<float> out(in.size());
    float worstStep = 0.0f;
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        const size_t half = offset / (kRate / 2);
        if (offset % (kRate / 2) == 0) {
            if (half == 2) slot.setParams(dsp::StageType::Pitch, {12.0f, 100.0f, 0.0f, 0.0f, 0.0f, 0.0f});  // another type's values: ignored
            if (half == 3) slot.setEnabled(false);
            if (half == 5) slot.setEnabled(true);
        }
        float* chans[1] = {out.data() + offset};
        std::copy(in.begin() + static_cast<long>(offset), in.begin() + static_cast<long>(offset + kBlock), chans[0]);
        AudioBlock block{chans, 1, kBlock, offset};
        slot.process(block, block);
    }
    CHECK(guard.allocations() == 0);
    for (size_t i = 1; i < out.size(); ++i) {
        REQUIRE(std::isfinite(out[i]));
        worstStep = std::max(worstStep, std::fabs(out[i] - out[i - 1]));
    }
    // A 196 Hz tone at 0.3 steps by about 0.0077 per sample and its echoes can double that; a click would be a jump of the signal's size
    CHECK(worstStep < 0.02f);

    // Disabled: the signal passes untouched
    for (size_t i = kRate * 2; i < kRate * 12 / 5; ++i) CHECK(out[i] == in[i]);
}

TEST_CASE("a stage slot swaps to a new effect type while audio runs") {
    dsp::StageSlot slot;
    slot.prepare(kRate, kBlock);
    slot.setEnabled(true);
    auto install = [&](dsp::StageType type, const dsp::StageParams& params) {
        auto fx = dsp::makeStageEffect(type);
        fx->prepare(kRate, kBlock);
        slot.install(std::move(fx));
        slot.setParams(type, params);
    };
    install(dsp::StageType::Pitch, {12.0f, 100.0f, 0.0f, 0.0f, 0.0f, 0.0f});
    const auto in = sine(196.0, 3.0, 0.3);
    std::vector<float> out(in.size());
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        if (offset == kRate) install(dsp::StageType::DelayTape, {150.0f, 30.0f, 50.0f, 50.0f, 20.0f, 0.0f});
        float* chans[1] = {out.data() + offset};
        std::copy(in.begin() + static_cast<long>(offset), in.begin() + static_cast<long>(offset + kBlock), chans[0]);
        AudioBlock block{chans, 1, kBlock, offset};
        slot.process(block, block);
        slot.reclaim();
    }
    CHECK(slot.installedType() == dsp::StageType::DelayTape);
    // Before the swap the octave dominates, after it the tone is back at its own pitch
    const std::vector<float> before(out.begin() + kRate / 2, out.begin() + kRate);
    const std::vector<float> after(out.begin() + 2 * kRate, out.end());
    CHECK(toneLevel(before, 0, 392.0) > 4.0 * toneLevel(before, 0, 196.0));
    CHECK(toneLevel(after, 0, 196.0) > 4.0 * toneLevel(after, 0, 392.0));
}
