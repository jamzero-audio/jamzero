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

// Energy of the last second of a signal that is not at the given frequencies, in dB of the whole (whole numbers of Hz only: they are orthogonal over one second)
double strayDb(const std::vector<float>& x, const std::vector<double>& hz) {
    const size_t from = x.size() - kRate;
    double total = 0.0;
    for (size_t i = from; i < x.size(); ++i) total += static_cast<double>(x[i]) * x[i];
    double lines = 0.0;
    for (double f : hz) {
        REQUIRE(f == std::round(f));
        const double c = 2.0 * std::cos(2.0 * kPi * f / kRate);
        double s1 = 0.0, s2 = 0.0;
        for (size_t i = from; i < x.size(); ++i) {
            const double s = x[i] + c * s1 - s2;
            s2 = s1;
            s1 = s;
        }
        lines += 2.0 * (s1 * s1 + s2 * s2 - c * s1 * s2) / kRate;
    }
    return 10.0 * std::log10(std::max(1.0 - lines / std::max(total, 1.0e-30), 1.0e-12));
}

// Steady partials of one or more notes, each note given by the pitch it has after a shift by `ratio`
std::vector<float> steadyNotes(const std::vector<double>& shiftedHz, double ratio, int partials, double seconds, double amplitude = 0.1) {
    std::vector<float> out(static_cast<size_t>(seconds * kRate));
    for (size_t i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / kRate;
        double v = 0.0;
        for (size_t n = 0; n < shiftedHz.size(); ++n) {
            for (int h = 1; h <= partials; ++h) v += std::sin(2.0 * kPi * shiftedHz[n] / ratio * h * t + 0.7 * static_cast<double>(n) + 0.3 * h) / h;
        }
        out[i] = static_cast<float>(amplitude * v);
    }
    return out;
}

}  // namespace

TEST_CASE("whammy holds a pure tone exactly on the shifted pitch") {
    for (double hz : {220.0, 880.0}) {
        for (float semis : {-24.0f, -12.0f, -5.0f, 7.0f, 12.0f, 24.0f}) {
            const double ratio = std::pow(2.0, semis / 12.0);
            const double shifted = std::round(hz * ratio);
            Rig rig(semis);
            const auto out = render(rig.whammy, steadyNotes({shifted}, ratio, 1, 2.0, 0.3));
            CAPTURE(hz);
            CAPTURE(semis);
            // Measured: -44 to -90 dB; 0 to -33 dB when a jump dropped the fraction of the head position, which left the tone sharp
            CHECK(strayDb(out, {shifted}) < -40.0);
        }
    }
}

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

namespace {

using Kind = dsp::DelayEffect::Kind;

// The shared character block of a delay, neutral by default (filters wide open, nothing modulated)
struct Common {
    float lowCut = 20.0f, highCut = 20000.0f, modulation = 0.0f, flutter = 0.0f, flutterRate = 50.0f, grit = 0.0f, ducking = 0.0f, swell = 0.0f,
          reverse = 0.0f, infinity = 0.0f, freeze = 0.0f;
};

// Kind specific values first, then the shared block, as the effect table lays them out
dsp::StageParams delayParams(Kind kind, std::initializer_list<float> specific, const Common& c = {}) {
    dsp::StageParams p{};
    REQUIRE(static_cast<int>(specific.size()) == dsp::DelayEffect::specificCount(kind));
    size_t i = 0;
    for (float v : specific) p[i++] = v;
    for (float v : {c.lowCut, c.highCut, c.modulation, c.flutter, c.flutterRate, c.grit, c.ducking, c.swell, c.reverse, c.infinity, c.freeze}) p[i++] = v;
    return p;
}

std::vector<float> delayRun(Kind kind, const dsp::StageParams& params, const std::vector<float>& in) {
    dsp::DelayEffect fx(kind);
    fx.prepare(kRate, kBlock);
    return run(fx, params, in);
}

// Level of a signal over a span of seconds
double rms(const std::vector<float>& x, double from, double to) {
    const size_t a = static_cast<size_t>(from * kRate), b = std::min(x.size(), static_cast<size_t>(to * kRate));
    double acc = 0.0;
    for (size_t i = a; i < b; ++i) acc += static_cast<double>(x[i]) * x[i];
    return std::sqrt(acc / static_cast<double>(std::max<size_t>(1, b - a)));
}

// The echoes alone: the output minus the input
std::vector<float> wetOf(const std::vector<float>& out, const std::vector<float>& in) {
    std::vector<float> w(out.size());
    for (size_t i = 0; i < out.size(); ++i) w[i] = out[i] - in[i];
    return w;
}

// A tone at `hz` from `from` to `to` seconds, silence elsewhere
std::vector<float> toneBurst(double hz, double from, double to, double seconds, double amplitude = 0.4) {
    std::vector<float> x(static_cast<size_t>(seconds * kRate), 0.0f);
    for (size_t i = static_cast<size_t>(from * kRate); i < std::min(x.size(), static_cast<size_t>(to * kRate)); ++i) {
        x[i] = static_cast<float>(amplitude * std::sin(2.0 * kPi * hz * static_cast<double>(i) / kRate));
    }
    return x;
}

}  // namespace

TEST_CASE("a single delay repeats at its time and with its feedback") {
    // 100 ms, half of each repeat fed back, echo at full level, filters wide open
    const auto out = delayRun(Kind::Single, delayParams(Kind::Single, {100.0f, 50.0f, 100.0f}), impulse(kRate));
    const size_t first = peakAfter(out, 1000, 7000);
    const size_t second = peakAfter(out, 7000, 12000);
    CHECK(first == doctest::Approx(64.0 + 4800.0).epsilon(0.002));
    CHECK(second == doctest::Approx(64.0 + 9600.0).epsilon(0.002));
    const double ratio = std::fabs(out[second]) / std::fabs(out[first]);
    CHECK(ratio > 0.3);
    CHECK(ratio < 0.55);
    CHECK(std::fabs(out[64]) == doctest::Approx(1.0).epsilon(1.0e-6));  // the dry signal is untouched
}

TEST_CASE("the taps of two-tap and rhythm delays sit at their ratios with their volumes") {
    // Two taps: the second at half the time, no feedback
    const auto two = delayRun(Kind::TwoTap, delayParams(Kind::TwoTap, {100.0f, 50.0f, 0.0f, 100.0f}), impulse(kRate));
    CHECK(peakAfter(two, 1000, 3600) == doctest::Approx(64.0 + 2400.0).epsilon(0.002));
    CHECK(peakAfter(two, 3600, 7000) == doctest::Approx(64.0 + 4800.0).epsilon(0.002));
    CHECK(std::fabs(two[64 + 2400]) > 0.8);
    CHECK(std::fabs(two[64 + 4800]) > 0.8);

    // Four taps at 100, 75, 50 and 25 ms with falling volumes
    const auto four = delayRun(Kind::Rhythm, delayParams(Kind::Rhythm, {100.0f, 75.0f, 50.0f, 25.0f, 100.0f, 80.0f, 60.0f, 40.0f, 0.0f, 100.0f}), impulse(kRate));
    const struct { size_t at; double gain; } taps[] = {{1200, 0.4}, {2400, 0.6}, {3600, 0.8}, {4800, 1.0}};
    for (const auto& t : taps) {
        CAPTURE(t.at);
        CHECK(std::fabs(four[64 + t.at]) == doctest::Approx(t.gain).epsilon(0.1));
    }
    // A tap at volume 0 is silent
    const auto muted = delayRun(Kind::Rhythm, delayParams(Kind::Rhythm, {100.0f, 75.0f, 50.0f, 25.0f, 100.0f, 0.0f, 60.0f, 40.0f, 0.0f, 100.0f}), impulse(kRate));
    CHECK(std::fabs(muted[64 + 3600]) < 0.05);
}

TEST_CASE("a dual delay runs two lines and feeds one into the other") {
    // 100 ms and 150 ms side by side
    const auto both = delayRun(Kind::Dual, delayParams(Kind::Dual, {100.0f, 150.0f, 0.0f, 0.0f, 0.0f, 50.0f, 100.0f}), impulse(kRate));
    CHECK(std::fabs(both[64 + 4800]) > 0.8);
    CHECK(std::fabs(both[64 + 7200]) > 0.8);
    // The balance picks a line
    const auto onlyA = delayRun(Kind::Dual, delayParams(Kind::Dual, {100.0f, 150.0f, 0.0f, 0.0f, 0.0f, 0.0f, 100.0f}), impulse(kRate));
    CHECK(std::fabs(onlyA[64 + 4800]) > 0.8);
    CHECK(std::fabs(onlyA[64 + 7200]) < 0.05);

    // Without cross feedback the first line does not repeat what the second played; with it, it does
    const auto none = delayRun(Kind::Dual, delayParams(Kind::Dual, {100.0f, 150.0f, 0.0f, 0.0f, 0.0f, 0.0f, 100.0f}), impulse(kRate));
    const auto cross = delayRun(Kind::Dual, delayParams(Kind::Dual, {100.0f, 150.0f, 0.0f, 0.0f, 60.0f, 0.0f, 100.0f}), impulse(kRate));
    const size_t echo = 64 + 7200 + 4800;  // line B plays at 150 ms, line A repeats it 100 ms later
    CHECK(std::fabs(none[echo]) < 0.02);
    CHECK(std::fabs(cross[echo]) > 0.1);
}

TEST_CASE("a serial two-tap delay plays its second line from the first tap") {
    const auto out = delayRun(Kind::Serial, delayParams(Kind::Serial, {100.0f, 50.0f, 50.0f, 0.0f, 0.0f, 100.0f, 100.0f}), impulse(kRate));
    CHECK(std::fabs(out[64 + 2400]) > 0.8);         // the parallel tap
    CHECK(std::fabs(out[64 + 4800]) > 0.8);         // the first tap
    CHECK(std::fabs(out[64 + 4800 + 2400]) > 0.8);  // the serial line, 50% of the time after the first tap
    const auto noSerial = delayRun(Kind::Serial, delayParams(Kind::Serial, {100.0f, 50.0f, 50.0f, 0.0f, 0.0f, 100.0f, 0.0f}), impulse(kRate));
    CHECK(std::fabs(noSerial[64 + 4800 + 2400]) < 0.02);
}

TEST_CASE("delay cuts shape the repeats") {
    // A high cut darkens a 6 kHz repeat, a low cut thins a 60 Hz one
    auto level = [&](double hz, const Common& c) {
        const auto in = toneBurst(hz, 0.0, 0.5, 1.0);
        const auto out = delayRun(Kind::Single, delayParams(Kind::Single, {50.0f, 0.0f, 100.0f}, c), in);
        return rms(wetOf(out, in), 0.2, 0.45);
    };
    Common dark;
    dark.highCut = 1000.0f;
    CHECK(level(6000.0, dark) < 0.3 * level(6000.0, Common{}));
    Common thin;
    thin.lowCut = 1000.0f;
    CHECK(level(60.0, thin) < 0.2 * level(60.0, Common{}));
}

TEST_CASE("infinity and freeze hold the repeats") {
    // A 0.3 s burst into 100 ms of delay with 50% feedback: without infinity it is gone after two seconds
    const auto in = toneBurst(1000.0, 0.0, 0.3, 3.0);
    Common inf;
    inf.infinity = 1.0f;
    const auto normal = delayRun(Kind::Single, delayParams(Kind::Single, {100.0f, 50.0f, 100.0f}), in);
    const auto infinite = delayRun(Kind::Single, delayParams(Kind::Single, {100.0f, 50.0f, 100.0f}, inf), in);
    CHECK(rms(normal, 2.0, 3.0) < 0.001);
    CHECK(rms(infinite, 2.0, 3.0) > 0.3 * rms(in, 0.0, 0.3));

    // Freeze keeps the loop and shuts the input: a new tone does not enter it
    Common frozen;
    frozen.freeze = 1.0f;
    auto mixed = toneBurst(1000.0, 0.0, 0.3, 3.0);
    const auto later = toneBurst(2500.0, 1.0, 2.0, 3.0);
    for (size_t i = 0; i < mixed.size(); ++i) mixed[i] += later[i];
    dsp::DelayEffect fx(Kind::Single);
    fx.prepare(kRate, kBlock);
    // Freeze from the first block on only after the burst has been recorded: run in two parts
    std::vector<float> out(mixed.size());
    {
        const dsp::StageParams open = delayParams(Kind::Single, {100.0f, 50.0f, 100.0f});
        const dsp::StageParams shut = delayParams(Kind::Single, {100.0f, 50.0f, 100.0f}, frozen);
        for (size_t offset = 0; offset + kBlock <= mixed.size(); offset += kBlock) {
            float* ch = out.data() + offset;
            std::copy(mixed.begin() + static_cast<long>(offset), mixed.begin() + static_cast<long>(offset + kBlock), ch);
            float* chans[1] = {ch};
            AudioBlock block{chans, 1, kBlock, offset};
            fx.process(block, block, offset < static_cast<size_t>(0.25 * kRate) ? open : shut);
        }
    }
    const auto wet = wetOf(out, mixed);
    CHECK(toneLevel(wet, static_cast<size_t>(1.5 * kRate), 1000.0) > 0.1);
    CHECK(toneLevel(wet, static_cast<size_t>(1.5 * kRate), 2500.0) < 0.1 * toneLevel(wet, static_cast<size_t>(1.5 * kRate), 1000.0));
}

TEST_CASE("ducking lowers the echoes while the player plays, swell fades them in") {
    const auto steady = toneBurst(440.0, 0.0, 2.0, 2.0, 0.4);
    Common duck;
    duck.ducking = 100.0f;
    const auto plain = delayRun(Kind::Single, delayParams(Kind::Single, {100.0f, 50.0f, 100.0f}), steady);
    const auto ducked = delayRun(Kind::Single, delayParams(Kind::Single, {100.0f, 50.0f, 100.0f}, duck), steady);
    CHECK(rms(wetOf(ducked, steady), 1.0, 2.0) < 0.2 * rms(wetOf(plain, steady), 1.0, 2.0));

    // A note after a pause: with swell the echo of its first moments is quieter than the echo a second later
    const auto note1 = toneBurst(440.0, 0.5, 3.0, 3.0, 0.4);
    Common swell;
    swell.swell = 100.0f;
    const auto swelled = wetOf(delayRun(Kind::Single, delayParams(Kind::Single, {100.0f, 0.0f, 100.0f}, swell), note1), note1);
    CHECK(rms(swelled, 0.7, 0.8) < 0.35 * rms(swelled, 1.8, 1.9));
    const auto straight = wetOf(delayRun(Kind::Single, delayParams(Kind::Single, {100.0f, 0.0f, 100.0f}), note1), note1);
    CHECK(rms(straight, 0.7, 0.8) > 0.8 * rms(straight, 1.8, 1.9));
}

TEST_CASE("the reverse mix plays the repeat backwards") {
    // A burst that decays fast: its envelope falls forward and rises when reversed
    std::vector<float> in(2 * kRate, 0.0f);
    for (size_t i = 0; i < static_cast<size_t>(0.2 * kRate); ++i) {
        const double t = static_cast<double>(i) / kRate;
        in[i] = static_cast<float>(0.5 * std::exp(-t / 0.04) * std::sin(2.0 * kPi * 500.0 * t));
    }
    // Envelope on a 1 ms grid
    auto envelope = [](const std::vector<float>& x, size_t from, size_t to) {
        std::vector<double> e;
        for (size_t i = from; i + 48 <= to; i += 48) {
            double acc = 0.0;
            for (size_t k = 0; k < 48; ++k) acc += std::fabs(static_cast<double>(x[i + k]));
            e.push_back(acc / 48.0);
        }
        return e;
    };
    // Around the loudest moment of the echo: a decaying burst is quiet before it, a reversed one is quiet after it
    auto asymmetry = [&](float reverse) {
        Common c;
        c.reverse = reverse;
        const auto out = delayRun(Kind::Single, delayParams(Kind::Single, {200.0f, 0.0f, 100.0f}, c), in);
        const auto e = envelope(wetOf(out, in), static_cast<size_t>(0.05 * kRate), static_cast<size_t>(0.9 * kRate));
        size_t peak = 0;
        for (size_t i = 0; i < e.size(); ++i) {
            if (e[i] > e[peak]) peak = i;
        }
        REQUIRE(peak > 40);
        REQUIRE(peak + 40 < e.size());
        double before = 0.0, after = 0.0;
        for (size_t k = 5; k < 25; ++k) {
            before += e[peak - k];
            after += e[peak + k];
        }
        return std::make_pair(before, after);
    };
    const auto forward = asymmetry(0.0f);
    const auto reversed = asymmetry(100.0f);
    CHECK(forward.second > 5.0 * forward.first);
    CHECK(reversed.first > 5.0 * reversed.second);
}

TEST_CASE("a delay with its mix at zero is transparent and long feedback stays bounded") {
    const struct { Kind kind; int specific; } kinds[] = {{Kind::Single, 3}, {Kind::Dual, 7}, {Kind::TwoTap, 4}, {Kind::Serial, 7}, {Kind::Rhythm, 10}};
    for (const auto& k : kinds) {
        CAPTURE(static_cast<int>(k.kind));
        const auto in = note(220.0, 0.5);
        auto build = [&](float feedback, float mix, const Common& c) {
            dsp::StageParams p{};
            switch (k.kind) {
                case Kind::Single: p = delayParams(k.kind, {200.0f, feedback, mix}, c); break;
                case Kind::TwoTap: p = delayParams(k.kind, {200.0f, 50.0f, feedback, mix}, c); break;
                case Kind::Serial: p = delayParams(k.kind, {200.0f, 50.0f, 50.0f, feedback, feedback, mix, mix}, c); break;
                case Kind::Dual: p = delayParams(k.kind, {200.0f, 300.0f, feedback, feedback, feedback, 50.0f, mix}, c); break;
                case Kind::Rhythm: p = delayParams(k.kind, {200.0f, 75.0f, 50.0f, 25.0f, 100.0f, 100.0f, 100.0f, 100.0f, feedback, mix}, c); break;
            }
            return p;
        };
        const auto dry = delayRun(k.kind, build(60.0f, 0.0f, Common{}), in);
        for (size_t i = 0; i < in.size(); ++i) REQUIRE(dry[i] == in[i]);

        std::vector<float> noise(4 * kRate);
        uint32_t seed = 1;
        for (auto& v : noise) {
            seed = seed * 1664525u + 1013904223u;
            v = (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f) * 0.3f;
        }
        for (const bool infinite : {false, true}) {
            Common wild;
            wild.grit = 100.0f;
            wild.modulation = 100.0f;
            wild.flutter = 100.0f;
            wild.reverse = 50.0f;
            wild.infinity = infinite ? 1.0f : 0.0f;
            const auto out = delayRun(k.kind, build(95.0f, 100.0f, wild), noise);
            float peak = 0.0f;
            for (float v : out) {
                REQUIRE(std::isfinite(v));
                peak = std::max(peak, std::fabs(v));
            }
            CHECK(peak < 10.0f);
        }
    }
}

TEST_CASE("modulation and flutter move the repeats within their depth") {
    Common c;
    c.modulation = 100.0f;
    c.flutter = 100.0f;
    const auto out = delayRun(Kind::Single, delayParams(Kind::Single, {100.0f, 0.0f, 100.0f}, c), impulse(kRate));
    const size_t at = peakAfter(out, 1000, 9000);
    // At most 3 ms of modulation plus 0.6 ms of flutter around the set time
    CHECK(std::abs(static_cast<long>(at) - 4864) < 4 * 48 + 8);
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
    install(dsp::StageType::DelaySingle, delayParams(Kind::Single, {100.0f, 40.0f, 60.0f}));
    slot.setEnabled(true);
    CHECK(slot.installedType() == dsp::StageType::DelaySingle);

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
        if (offset == kRate) install(dsp::StageType::DelayTwoTap, delayParams(Kind::TwoTap, {150.0f, 75.0f, 30.0f, 50.0f}));
        float* chans[1] = {out.data() + offset};
        std::copy(in.begin() + static_cast<long>(offset), in.begin() + static_cast<long>(offset + kBlock), chans[0]);
        AudioBlock block{chans, 1, kBlock, offset};
        slot.process(block, block);
        slot.reclaim();
    }
    CHECK(slot.installedType() == dsp::StageType::DelayTwoTap);
    // Before the swap the octave dominates, after it the tone is back at its own pitch
    const std::vector<float> before(out.begin() + kRate / 2, out.begin() + kRate);
    const std::vector<float> after(out.begin() + 2 * kRate, out.end());
    CHECK(toneLevel(before, 0, 392.0) > 4.0 * toneLevel(before, 0, 196.0));
    CHECK(toneLevel(after, 0, 196.0) > 4.0 * toneLevel(after, 0, 392.0));
}
