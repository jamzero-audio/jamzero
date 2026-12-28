#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <fstream>
#include <vector>

#include "jamzero/dsp/centaur_effect.hpp"
#include "jamzero/dsp/big_fuzz_effect.hpp"
#include "jamzero/dsp/metal_2_effect.hpp"
#include "jamzero/dsp/morning_drive_effect.hpp"
#include "jamzero/dsp/remy_drive_effect.hpp"
#include "jamzero/dsp/round_fuzz_effect.hpp"
#include "jamzero/dsp/chorus_effect.hpp"
#include "jamzero/dsp/compressor_effect.hpp"
#include "jamzero/dsp/delay_effect.hpp"
#include "jamzero/dsp/equalizer_effect.hpp"
#include "jamzero/dsp/phaser_effect.hpp"
#include "jamzero/dsp/pitch_effect.hpp"
#include "jamzero/dsp/pitch_sequencer_effect.hpp"
#include "jamzero/dsp/biquad.hpp"
#include "jamzero/dsp/reverb_effect.hpp"
#include "jamzero/dsp/spring_reverb_effect.hpp"
#include "jamzero/dsp/screamer_effect.hpp"
#include "jamzero/dsp/stage_registry.hpp"
#include "jamzero/dsp/stage_slot.hpp"
#include "jamzero/dsp/synth_sequencer_effect.hpp"
#include "jamzero/dsp/treble_booster_effect.hpp"
#include "jamzero/dsp/spread_effect.hpp"
#include "jamzero/dsp/tremolo_effect.hpp"
#include "jamzero/testkit/alloc_guard.hpp"
#include "jamzero/testkit/wav.hpp"
#include "jamzero/tuner/pitch_detector.hpp"

using namespace jamzero;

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

// How pure a shifted signal is over its last `seconds`
struct Purity {
    double strayDb = 0.0;  // energy that is not at the expected frequencies, in dB of the whole
    double cents = 0.0;    // how far all of them sit from where they were expected
};

// Hann-windowed line energies; the lines must be multiples of 1 / seconds and two of those apart, which keeps them orthogonal.
// A jump of the read head is good to a thousandth of a sample, so the pitch drifts by a hundredth of a cent: the lines are looked for within a cent.
Purity purity(const std::vector<float>& x, const std::vector<double>& hz, double seconds = 1.0) {
    const size_t n = static_cast<size_t>(seconds * kRate);
    REQUIRE(x.size() >= n);
    double top = 0.0;
    for (size_t i = 0; i < hz.size(); ++i) {
        REQUIRE(std::fabs(hz[i] * seconds - std::round(hz[i] * seconds)) < 1.0e-9);
        for (size_t k = 0; k < i; ++k) REQUIRE(std::fabs(hz[i] - hz[k]) * seconds > 1.5);
        top = std::max(top, hz[i]);
    }
    std::vector<double> w(n);
    double sumW = 0.0, total = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double hann = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(n));
        w[i] = hann * x[x.size() - n + i];
        sumW += hann;
        total += w[i] * w[i];
    }
    // Energy the lines carry when they are all scaled by 1 + offset (a Hann window squares to 3/8 and averages 1/2)
    auto lines = [&](double offset) {
        double energy = 0.0;
        for (double f : hz) {
            const double c = 2.0 * std::cos(2.0 * kPi * f * (1.0 + offset) / kRate);
            double s1 = 0.0, s2 = 0.0;
            for (size_t i = 0; i < n; ++i) {
                const double s = w[i] + c * s1 - s2;
                s2 = s1;
                s1 = s;
            }
            const double amplitude2 = 4.0 * (s1 * s1 + s2 * s2 - c * s1 * s2) / (sumW * sumW);
            energy += 0.5 * amplitude2 * 0.375 * static_cast<double>(n);
        }
        return energy;
    };
    // Coarse steps of a quarter of a line width at the highest line, then a ternary search around the best one
    const double cent = std::pow(2.0, 1.0 / 1200.0) - 1.0;
    const double step = 0.25 / (seconds * top);
    double best = 0.0, bestEnergy = -1.0;
    for (double offset = -cent; offset <= cent; offset += step) {
        const double e = lines(offset);
        if (e > bestEnergy) {
            bestEnergy = e;
            best = offset;
        }
    }
    double lo = best - step, hi = best + step;
    for (int i = 0; i < 24; ++i) {
        const double a = lo + (hi - lo) / 3.0, b = hi - (hi - lo) / 3.0;
        if (lines(a) < lines(b)) lo = a;
        else hi = b;
    }
    Purity p;
    p.cents = 1200.0 * std::log2(1.0 + 0.5 * (lo + hi));
    p.strayDb = 10.0 * std::log10(std::max(1.0 - lines(0.5 * (lo + hi)) / std::max(total, 1.0e-300), 1.0e-12));
    return p;
}

// Steady partials (1/h) of one or more notes
std::vector<float> steadyNotes(const std::vector<double>& notesHz, int partials, double seconds, double amplitude = 0.1) {
    std::vector<float> out(static_cast<size_t>(seconds * kRate));
    for (size_t i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / kRate;
        double v = 0.0;
        for (size_t n = 0; n < notesHz.size(); ++n) {
            for (int h = 1; h <= partials; ++h) v += std::sin(2.0 * kPi * notesHz[n] * h * t + 0.7 * static_cast<double>(n) + 0.3 * h) / h;
        }
        out[i] = static_cast<float>(amplitude * v);
    }
    return out;
}

// Energy of the last 2.7 s of a signal further than 1.2 % + 3 Hz from every partial of the notes once shifted by `ratio`, in dB of the whole.
// The band leaves room for the few cents by which period-long jumps pull the notes of a chord towards a common period.
double outsideDb(const std::vector<float>& x, const std::vector<double>& notesHz, int partials, double ratio) {
    const size_t n = size_t{1} << 17;
    REQUIRE(x.size() >= n);
    std::vector<std::complex<double>> bins(n);
    for (size_t i = 0; i < n; ++i) bins[i] = (0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(n))) * x[x.size() - n + i];
    // In-place radix-2 FFT
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(bins[i], bins[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const std::complex<double> step = std::polar(1.0, -2.0 * kPi / static_cast<double>(len));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w = 1.0;
            for (size_t k = 0; k < len / 2; ++k, w *= step) {
                const std::complex<double> a = bins[i + k], b = bins[i + k + len / 2] * w;
                bins[i + k] = a + b;
                bins[i + k + len / 2] = a - b;
            }
        }
    }
    const double binHz = static_cast<double>(kRate) / static_cast<double>(n);
    double total = 0.0, outside = 0.0;
    for (size_t k = 0; k < n / 2; ++k) {
        const double f = static_cast<double>(k) * binHz;
        bool near = false;
        for (size_t i = 0; i < notesHz.size() && !near; ++i) {
            for (int h = 1; h <= partials && !near; ++h) near = std::fabs(f - notesHz[i] * h * ratio) < 0.012 * notesHz[i] * h * ratio + 3.0;
        }
        const double e = std::norm(bins[k]);
        total += e;
        if (!near) outside += e;
    }
    return 10.0 * std::log10(std::max(outside / std::max(total, 1.0e-300), 1.0e-12));
}

// Milliseconds from `at` until the output first reaches `share` of the peak it has in the 100 ms after `at`
double onsetMs(const std::vector<float>& out, size_t at, float share) {
    const size_t end = std::min(out.size(), at + kRate / 10);
    float peak = 0.0f;
    for (size_t i = at; i < end; ++i) peak = std::max(peak, std::fabs(out[i]));
    for (size_t i = at; i < end; ++i) {
        if (std::fabs(out[i]) >= share * peak) return 1000.0 * static_cast<double>(i - at) / kRate;
    }
    return 100.0;
}

}  // namespace

namespace {

// What a period tracker reports block by block over a signal
struct Tracked {
    std::vector<int> period;        // period after each block, 0 while it is not trusted
    std::vector<size_t> attacks;    // sample index of every pick attack
};

Tracked track(const std::vector<float>& in, uint32_t rate = kRate) {
    dsp::PeriodTracker tracker;
    REQUIRE(tracker.prepare(rate));
    Tracked out;
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        tracker.push(in.data() + offset, kBlock);
        out.period.push_back(tracker.trusted() ? tracker.period() : 0);
        if (tracker.attackAt() >= 0) out.attacks.push_back(offset + static_cast<size_t>(tracker.attackAt()));
    }
    return out;
}

}  // namespace

TEST_CASE("period tracker measures one period of a note and the common period of a fifth") {
    struct Case { std::vector<double> notes; double period; };
    // A period under 2.5 ms is followed over its first multiple that is not; the fifth repeats every two periods of the E, three of the B
    const Case cases[] = {{{82.41}, kRate / 82.41}, {{196.0}, kRate / 196.0}, {{880.0}, 3.0 * kRate / 880.0}, {{82.41, 123.47}, 2.0 * kRate / 82.41}};
    for (const auto& c : cases) {
        const Tracked t = track(steadyNotes(c.notes, 8, 4.0));
        double worst = 0.0;
        size_t untrusted = 0;
        for (size_t b = kRate / 10 / kBlock; b < t.period.size(); ++b) {
            if (t.period[b] == 0) ++untrusted;
            else worst = std::max(worst, std::fabs(t.period[b] - c.period));
        }
        CAPTURE(c.period);
        CHECK(untrusted == 0);
        // Measured: 0.1 to 1.1 samples off (the matching spot of a jump is searched 8 samples around it)
        CHECK(worst < 3.0);
    }
}

TEST_CASE("period tracker keeps the common period of a plucked fifth") {
    // Two plucked strings: partials a little sharper than multiples (stiffness), the high ones fading first. Lags shorter than
    // the common period then score within a hair of the tolerance of the best one.
    for (uint32_t rate : {44100u, 48000u}) {
        for (double cents : {-12.0, -8.0, -4.0, 0.0, 4.0, 8.0, 12.0}) {
            std::vector<float> in(3 * rate);
            for (size_t i = 0; i < in.size(); ++i) {
                const double t = static_cast<double>(i) / rate;
                double v = 0.0;
                for (double hz : {82.41, 123.47 * std::pow(2.0, cents / 1200.0)}) {
                    for (int h = 1; h <= 24; ++h) v += std::sin(2.0 * kPi * hz * h * std::sqrt(1.0 + 1.0e-4 * h * h) * t + h) / h * std::exp(-t * (1.2 + 0.25 * h));
                }
                in[i] = static_cast<float>(0.03 * v * std::min(t / 0.002, 1.0));
            }
            const Tracked t = track(in, rate);
            // After the first 100 ms: how often the period moves by more than the matching range of a jump
            size_t moves = 0;
            for (size_t b = rate / 10 / kBlock + 1; b < t.period.size(); ++b) {
                if (std::abs(t.period[b] - t.period[b - 1]) > 8) ++moves;
            }
            CAPTURE(rate);
            CAPTURE(cents);
            // Measured: none. When any peak within the tolerance of the best may take over: 2 to 6 at five of these fourteen tunings.
            CHECK(moves == 0);
        }
    }
}

TEST_CASE("period tracker flags a pick attack and nothing in a ringing note") {
    // A low E rings, then a G is picked five times as loud
    std::vector<float> in = note(82.41, 2.0);
    for (float& v : in) v *= 0.2f;
    const size_t at = kRate;
    const auto second = note(196.0, 1.0);
    for (size_t i = 0; i < second.size(); ++i) in[at + i] += second[i];
    const Tracked t = track(in);
    // The first one is the E coming out of silence
    REQUIRE(t.attacks.size() == 2);
    CHECK(t.attacks[0] < kRate / 500);
    CHECK(t.attacks[1] >= at);
    CHECK(t.attacks[1] < at + kRate / 500);
    // The period of the E is dropped at the attack and the G is followed soon after
    const size_t block = at / kBlock;
    size_t found = t.period.size();
    for (size_t b = block; b < t.period.size() && found == t.period.size(); ++b) {
        if (std::fabs(t.period[b] - kRate / 196.0) < 4.0) found = b;
    }
    CHECK(t.period[block] == 0);
    // Measured: 21.3 ms (the E still rings under the G)
    CHECK((found + 1) * kBlock - at < 3 * kRate / 100);
}

TEST_CASE("period tracker follows a note slurred into another") {
    // No pick attack: one note fades into the next over 20 ms
    const double notes[] = {82.41, 98.0, 164.81, 110.0, 220.0, 146.83};
    const size_t length = 6 * kRate / 10, fade = kRate / 50;
    std::vector<float> in(length * 6 + fade, 0.0f);
    for (size_t n = 0; n < 6; ++n) {
        const auto one = steadyNotes({notes[n]}, 8, static_cast<double>(length + fade) / kRate);
        for (size_t i = 0; i < one.size(); ++i) {
            const float g = i < fade ? static_cast<float>(i) / fade : (i >= length ? static_cast<float>(length + fade - i) / fade : 1.0f);
            in[n * length + i] += g * one[i];
        }
    }
    const Tracked t = track(in);
    CHECK(t.attacks.size() == 1);
    for (size_t n = 1; n < 6; ++n) {
        // From the end of the fade: blocks until the new period is reported, and nothing else after it
        const size_t from = (n * length + fade) / kBlock;
        size_t found = from;
        while (found < t.period.size() && std::fabs(t.period[found] - kRate / notes[n]) >= 4.0) ++found;
        size_t wrong = 0;
        for (size_t b = found; b < ((n + 1) * length) / kBlock; ++b) {
            if (std::fabs(t.period[b] - kRate / notes[n]) >= 4.0) ++wrong;
        }
        CAPTURE(notes[n]);
        // Measured: 8.0 to 16.0 ms after the fade; 9.3 to 18.7 ms when a measurement scores one lag every two samples
        CHECK((found + 1) * kBlock - (n * length + fade) < 18 * kRate / 1000);
        CHECK(wrong == 0);
    }
}

TEST_CASE("whammy holds a pure tone exactly on the shifted pitch") {
    // The second level is -70 dBFS: a quiet tail is shifted like a loud note
    for (double amplitude : {0.3, 0.0003}) {
        for (double hz : {220.0, 880.0}) {
            for (float semis : {-24.0f, -12.0f, -5.0f, 7.0f, 12.0f, 24.0f}) {
                const double ratio = std::pow(2.0, semis / 12.0);
                const double shifted = std::round(hz * ratio);
                Rig rig(semis);
                const auto out = render(rig.whammy, steadyNotes({shifted / ratio}, 1, 2.0, amplitude));
                const Purity p = purity(out, {shifted});
                CAPTURE(amplitude);
                CAPTURE(hz);
                CAPTURE(semis);
                // Measured: -67 to -120 dB, within 0.017 cent. A jump that drops the fraction of the head position leaves the tone 0.13 cent or more off.
                CHECK(p.strayDb < -50.0);
                CHECK(std::fabs(p.cents) < 0.05);
            }
        }
    }
}

TEST_CASE("whammy keeps the notes of a chord apart") {
    const std::vector<double> fifth = {82.41, 123.47};                                    // E2 B2
    const std::vector<double> sixStrings = {82.41, 123.47, 164.81, 207.65, 246.94, 329.63};  // E major, equal temperament
    for (float semis : {-12.0f, -5.0f, 7.0f, 12.0f}) {
        const double ratio = std::pow(2.0, semis / 12.0);
        CAPTURE(semis);
        // Measured: -55.0 to -57.8 dB. On the shifter before this one, a head that jumped as soon as one of the two notes matched gave
        // -2.8 dB a fourth down; a fade over a quarter of the time between jumps -45.3 to -47.5 dB.
        Rig a(semis);
        CHECK(outsideDb(render(a.whammy, steadyNotes(fifth, 8, 4.0)), fifth, 8, ratio) < -52.0);
        // Measured: -35.8 to -39.5 dB; -4.1 dB a fourth down and -7.8 dB an octave down in the first case, -27.2 to -29.0 dB in the second
        Rig b(semis);
        CHECK(outsideDb(render(b.whammy, steadyNotes(sixStrings, 6, 4.0, 0.05)), sixStrings, 6, ratio) < -33.0);
    }
}

TEST_CASE("whammy plays a note that starts after a pause without the delay of the last one") {
    // A low E, a pause, then a G: the read head must not sit a period of the E behind when the G starts
    std::vector<float> in = note(82.41, 1.0);
    in.resize(in.size() + 3 * kRate / 10, 0.0f);
    const size_t at = in.size();
    const auto second = note(196.0, 0.5);
    in.insert(in.end(), second.begin(), second.end());
    for (float semis : {-24.0f, -12.0f, -5.0f, 7.0f, 12.0f, 24.0f}) {
        Rig rig(semis);
        const auto out = render(rig.whammy, in);
        CAPTURE(semis);
        // Measured: 0.4 to 2.1 ms; 8.3 to 14.5 ms without the attack detection
        CHECK(onsetMs(out, at, 0.25f) < 5.0);
    }
}

TEST_CASE("whammy plays a note after a pause of any length without delay") {
    // In the pause the head keeps jumping; wherever it is and whatever fade runs when the note starts, the note comes out at once
    const auto first = note(82.41, 0.5);
    const auto second = note(196.0, 0.3);
    for (float semis : {-24.0f, -12.0f, -5.0f, 7.0f, 12.0f, 24.0f}) {
        double worst = 0.0;
        for (size_t pause = kRate / 5; pause < kRate / 5 + kRate / 20; pause += 97) {
            std::vector<float> in = first;
            in.resize(in.size() + pause, 0.0f);
            const size_t at = in.size();
            in.insert(in.end(), second.begin(), second.end());
            Rig rig(semis);
            worst = std::max(worst, onsetMs(render(rig.whammy, in), at, 0.25f));
        }
        CAPTURE(semis);
        // Measured: 0.4 to 2.1 ms; 9.9 ms an octave down when a long fade that started in the pause is left to run
        CHECK(worst < 5.0);
    }
}

TEST_CASE("whammy brings a hard attack out over a ringing note") {
    // A low E rings, then a G is picked five times as loud
    std::vector<float> in = note(82.41, 2.0);
    for (float& v : in) v *= 0.2f;
    const size_t at = kRate;
    const auto second = note(196.0, 1.0);
    for (size_t i = 0; i < second.size(); ++i) in[at + i] += second[i];
    for (float semis : {-24.0f, -12.0f, -5.0f, 7.0f, 12.0f, 24.0f}) {
        Rig rig(semis);
        const auto out = render(rig.whammy, in);
        CAPTURE(semis);
        // Measured: 0.7 to 8.6 ms; 9.6 to 30.6 ms without the attack detection
        CHECK(onsetMs(out, at, 0.5f) < 10.0);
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

TEST_CASE("whammy plays a ringing note about one period late") {
    for (double hz : {82.41, 196.0}) {
        for (float semis : {-24.0f, -12.0f, -5.0f, 7.0f, 12.0f, 24.0f}) {
            Rig rig(semis);
            auto& w = rig.whammy;
            float worst = 0.0f;
            render(w, note(hz, 2.0), [&](size_t offset) {
                if (offset > kRate / 10) worst = std::max(worst, w.shiftedDelaySamples());
            });
            CAPTURE(hz);
            CAPTURE(semis);
            // Measured: the period plus 0.1 to 0.2 ms (E2 12.2 to 12.3 ms, G3 5.2 to 5.3 ms)
            CHECK(worst < kRate / hz + 0.001 * kRate);
        }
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
    REQUIRE(testkit::readWav(std::string(JAMZERO_FIXTURE_DIR) + "/di_pluck.wav", wav));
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
    const auto in = note(196.0, 3.0, 1.7);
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

// The note, the tempo and the width of a delay: by default its time in ms and everything in the middle
struct Place {
    float note = 0.0f, tempo = 120.0f, width = 0.0f, note2 = 0.0f;
};

// Note and tempo, kind specific values, width, then the shared block, as the effect table lays them out
dsp::StageParams delayParams(Kind kind, std::initializer_list<float> specific, const Common& c = {}, const Place& place = {}) {
    dsp::StageParams p{};
    REQUIRE(static_cast<int>(specific.size()) + (kind == Kind::Dual ? 4 : 3) == dsp::DelayEffect::specificCount(kind));
    size_t i = 0;
    p[i++] = place.note;
    if (kind == Kind::Dual) p[i++] = place.note2;
    p[i++] = place.tempo;
    for (float v : specific) p[i++] = v;
    p[i++] = place.width;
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
    const struct { Kind kind; int specific; } kinds[] = {{Kind::Single, 3}, {Kind::Dual, 7}, {Kind::TwoTap, 4}, {Kind::Serial, 7}, {Kind::Rhythm, 10}, {Kind::Crystal, 6}};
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
                case Kind::Crystal: p = delayParams(k.kind, {200.0f, 75.0f, 12.0f, 7.0f, feedback, mix}, c); break;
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

namespace {

// Parameters of a sequencer: tempo, division index, the steps used, glide, mix, then the pattern
dsp::StageParams sequencer(float bpm, int division, std::vector<float> pattern, float glideMs = 1.0f, float mix = 100.0f) {
    dsp::StageParams p{};
    p[dsp::PitchSequencerEffect::kTempo] = bpm;
    p[dsp::PitchSequencerEffect::kDivision] = static_cast<float>(division);
    p[dsp::PitchSequencerEffect::kSteps] = static_cast<float>(pattern.size());
    p[dsp::PitchSequencerEffect::kGlide] = glideMs;
    p[dsp::PitchSequencerEffect::kMix] = mix;
    for (size_t i = 0; i < pattern.size(); ++i) p[dsp::PitchSequencerEffect::kFirstStep + i] = pattern[i];
    return p;
}

// The part of `x` between two times, in seconds
std::vector<float> window(const std::vector<float>& x, double from, double to) {
    return {x.begin() + static_cast<long>(from * kRate), x.begin() + static_cast<long>(to * kRate)};
}

}  // namespace

TEST_CASE("the pitch sequencer plays each step's interval for the length of its division") {
    dsp::PitchSequencerEffect fx;
    fx.prepare(kRate, kBlock);
    // 120 BPM in quarter notes: half a second per step, an octave up then an octave down
    const auto out = run(fx, sequencer(120.0f, 0, {12.0f, -12.0f}), sine(220.0, 2.0, 0.2));
    const auto up = window(out, 0.15, 0.45), down = window(out, 0.65, 0.95), upAgain = window(out, 1.15, 1.45);
    CHECK(toneLevel(up, 0, 440.0) > 8.0 * toneLevel(up, 0, 110.0));
    CHECK(toneLevel(up, 0, 440.0) > 8.0 * toneLevel(up, 0, 220.0));
    CHECK(toneLevel(down, 0, 110.0) > 8.0 * toneLevel(down, 0, 440.0));
    CHECK(toneLevel(upAgain, 0, 440.0) > 8.0 * toneLevel(upAgain, 0, 110.0));  // the pattern starts over
}

TEST_CASE("the pitch sequencer counts its steps at the tempo and division, whatever the block size") {
    dsp::PitchSequencerEffect fx;
    fx.prepare(kRate, kBlock);
    // 150 BPM in sixteenths: 100 ms per step, three steps
    const auto params = sequencer(150.0f, 3, {0.0f, 5.0f, 7.0f});
    const auto in = sine(196.0, 1.0, 0.1);
    std::vector<float> out(in.size());
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        float* chans[1] = {out.data() + offset};
        std::copy(in.begin() + static_cast<long>(offset), in.begin() + static_cast<long>(offset + kBlock), chans[0]);
        AudioBlock block{chans, 1, kBlock, offset};
        fx.process(block, block, params);
        // The step of the last sample of the block
        const double seconds = static_cast<double>(offset + kBlock - 1) / kRate;
        CHECK(fx.currentStep() == static_cast<int>(seconds / 0.1) % 3);
    }
}

TEST_CASE("the pitch sequencer passes the guitar through on unison steps when mixed, and with the mix at zero") {
    const auto in = sine(196.0, 1.0, 0.2);
    for (const float mix : {50.0f, 0.0f}) {
        dsp::PitchSequencerEffect fx;
        fx.prepare(kRate, kBlock);
        const auto out = run(fx, sequencer(120.0f, 3, mix > 0.0f ? std::vector<float>{0.0f, 0.0f} : std::vector<float>{12.0f, -7.0f}, 1.0f, mix), in);
        float diff = 0.0f;
        for (size_t i = 0; i < out.size(); ++i) diff = std::max(diff, std::fabs(out[i] - in[i]));
        CAPTURE(mix);
        CHECK(diff < 1e-5f);
    }
}

TEST_CASE("the pitch sequencer glides between steps and does not allocate") {
    dsp::PitchSequencerEffect fx;
    fx.prepare(kRate, kBlock);
    // A 300 ms glide over half-second steps: a quarter into the second step the pitch is between the two
    const auto params = sequencer(120.0f, 0, {0.0f, 12.0f}, 300.0f);
    const auto in = sine(220.0, 1.0, 0.2);
    std::vector<float> out(in.size());
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        float* chans[1] = {out.data() + offset};
        std::copy(in.begin() + static_cast<long>(offset), in.begin() + static_cast<long>(offset + kBlock), chans[0]);
        AudioBlock block{chans, 1, kBlock, offset};
        fx.process(block, block, params);
    }
    CHECK(guard.allocations() == 0);
    const auto gliding = window(out, 0.60, 0.70), arrived = window(out, 0.85, 0.99);
    // Halfway the pitch is about 6 semitones up (311 Hz), neither at the start nor at the end
    CHECK(toneLevel(gliding, 0, 440.0) < 0.5 * toneLevel(arrived, 0, 440.0));
    CHECK(toneLevel(arrived, 0, 440.0) > 8.0 * toneLevel(arrived, 0, 220.0));
    float peak = 0.0f;
    for (float v : out) peak = std::max(peak, std::fabs(v));
    CHECK(peak < 0.6f);
}

TEST_CASE("the pitch sequencer changes steps without clicks") {
    // A sustained E3 through the Map of the Problematique pattern, fully wet, at 124 BPM in sixteenths. A clean tone has a small
    // second difference (0.2 x (2 pi 330 / 48000)^2 = 0.00037 an octave up); a filter that switched its coefficients at every step
    // rang at 0.22, a dry / shifted switch on the unison steps at about 0.01.
    const std::vector<float> pattern = {-12, 0, 12, 0, 12, 0, -12, 0, 12, 0, 12, 0, -12, 0, 12, 0};
    for (const auto& steps : {pattern, std::vector<float>{12, 7}, std::vector<float>{12, -12}}) {
        dsp::PitchSequencerEffect fx;
        fx.prepare(kRate, kBlock);
        const auto out = run(fx, sequencer(124.0f, 3, steps, 1.0f, 100.0f), sine(164.81, 8.0, 0.2));
        float worst = 0.0f;
        for (size_t i = kRate; i < out.size(); ++i) worst = std::max(worst, std::fabs(out[i] - 2 * out[i - 1] + out[i - 2]));
        CAPTURE(steps.size());
        CHECK(worst < 0.006f);
    }
}

TEST_CASE("every octave-up step of the pattern is an octave up, also right after a unison step") {
    // A sustained low C (66 Hz, a drop C string) with its harmonics through the Map of the Problematique pattern, fully wet.
    // A head left behind by the unison step before ran into the write head and played the note unshifted for most of the step.
    std::vector<float> in(static_cast<size_t>(10 * kRate));
    for (size_t i = 0; i < in.size(); ++i) {
        const double t = static_cast<double>(i) / kRate;
        in[i] = static_cast<float>(0.15 * std::sin(2 * kPi * 65.41 * t) + 0.08 * std::sin(2 * kPi * 130.81 * t) + 0.04 * std::sin(2 * kPi * 196.22 * t));
    }
    const std::vector<float> pattern = {-12, 0, 12, 0, 12, 0, -12, 0, 12, 0, 12, 0, -12, 0, 12, 0};
    dsp::PitchSequencerEffect fx;
    fx.prepare(kRate, kBlock);
    const auto out = run(fx, sequencer(124.0f, 3, pattern, 1.0f, 100.0f), in);
    const double step = 60.0 / 124.0 / 4.0;
    int octaveSteps = 0, shifted = 0;
    for (int k = 8; (k + 1) * step < 9.5; ++k) {
        if (pattern[static_cast<size_t>(k % 16)] != 12.0f) continue;
        const auto part = window(out, k * step + 0.02, (k + 1) * step);
        ++octaveSteps;
        // An octave up has no 65 Hz left and its fundamental at 131 Hz; unshifted, the 65 Hz is the strongest
        if (toneLevel(part, 0, 130.81) > 3.0 * toneLevel(part, 0, 65.41)) ++shifted;
    }
    REQUIRE(octaveSteps > 20);
    CHECK(shifted == octaveSteps);
}

namespace {

// Parameters of a synth sequencer at 125 BPM in sixteenths (120 ms a step)
dsp::StageParams synthSequencer(std::vector<float> pattern, float synth, float snap = 6.0f, float resonance = 4.0f, float cutoff = 2000.0f, float decayMs = 80.0f) {
    dsp::StageParams p{125.0f, 3.0f, static_cast<float>(pattern.size()), synth, snap, resonance, cutoff, decayMs};
    for (size_t i = 0; i < pattern.size(); ++i) p[dsp::SynthSequencerEffect::kFirstStep + i] = pattern[i];
    return p;
}

const std::vector<float> kMotpPattern = {-12, 0, 12, 0, 12, 0, -12, 0, 12, 0, 12, 0, -12, 0, 12, 0};

// A held note with harmonics falling as 1/n
std::vector<float> richNote(double hz, double seconds, double amplitude) {
    std::vector<float> x(static_cast<size_t>(seconds * kRate));
    for (size_t i = 0; i < x.size(); ++i) {
        for (int h = 1; h * hz < 9000.0; ++h) x[i] += static_cast<float>(amplitude / h * std::sin(2 * kPi * hz * h * static_cast<double>(i) / kRate));
    }
    return x;
}

}  // namespace

TEST_CASE("the synth sequencer plays the right octave at each step, plain or through its voices") {
    for (const float synth : {0.0f, 100.0f}) {
        dsp::SynthSequencerEffect fx;
        fx.prepare(kRate, kBlock);
        const auto out = run(fx, synthSequencer(kMotpPattern, synth, 0.0f, 0.0f, 3000.0f), sine(261.63, 4.0, 0.2));
        for (int k = 4; k < 32; ++k) {
            const auto part = window(out, k * 0.12 + 0.03, (k + 1) * 0.12);
            const double low = toneLevel(part, 0, 130.81), same = toneLevel(part, 0, 261.63), high = toneLevel(part, 0, 523.25);
            CAPTURE(synth);
            CAPTURE(k);
            const float st = kMotpPattern[static_cast<size_t>(k % 16)];
            if (st > 0.0f) CHECK(high > 4.0 * same);
            if (st == 0.0f) CHECK(same > 4.0 * std::max(low, high));
            if (st < 0.0f) CHECK(low > 4.0 * high);
            if (st < 0.0f && synth > 0.0f) CHECK(same > low);  // the low voice adds to the direct one
        }
    }
}

TEST_CASE("the snap of the synth sequencer puts treble at the start of a step") {
    const auto in = richNote(261.63, 3.0, 0.15);
    // Energy above about 2 kHz (second difference) 2 to 12 ms after a step against the middle of the step, in dB
    const auto accent = [&](float snap) {
        dsp::SynthSequencerEffect fx;
        fx.prepare(kRate, kBlock);
        const auto out = run(fx, synthSequencer({0.0f, 0.0f}, 100.0f, snap), in);
        double start = 0.0, middle = 0.0;
        for (int k = 4; k < 24; ++k) {
            const auto power = [&](double from, double to) {
                const auto x = window(out, k * 0.12 + from, k * 0.12 + to);
                double sum = 0.0;
                for (size_t i = 2; i < x.size(); ++i) sum += std::pow(x[i] - 2 * x[i - 1] + x[i - 2], 2);
                return sum / static_cast<double>(x.size());
            };
            start += power(0.002, 0.012);
            middle += power(0.05, 0.10);
        }
        return 10 * std::log10(start / middle);
    };
    const double without = accent(0.0f), with = accent(8.0f);
    MESSAGE("treble at a step against its middle: " << without << " dB without snap, " << with << " dB at 8");
    CHECK(with > without + 4.0);
}

TEST_CASE("fat keeps the lows under a high step of the synth sequencer, punch opens a gap before each step and an attack after it") {
    const auto in = richNote(130.81, 4.0, 0.15);
    const auto play = [&](std::vector<float> pattern, float fat, float punch) {
        dsp::SynthSequencerEffect fx;
        fx.prepare(kRate, kBlock);
        auto p = synthSequencer(std::move(pattern), 100.0f, 0.0f, 2.0f, 4000.0f, 500.0f);
        p[dsp::SynthSequencerEffect::kFat] = fat;
        p[dsp::SynthSequencerEffect::kPunch] = punch;
        return run(fx, p, in);
    };
    // The guitar's own note under a pattern that is always an octave up
    CHECK(toneLevel(play({12.0f, 12.0f}, 8.0f, 0.0f), kRate, 130.81) > 4.0 * toneLevel(play({12.0f, 12.0f}, 0.0f, 0.0f), kRate, 130.81));
    const auto level = [&](const std::vector<float>& x, double from, double to) {
        double sum = 0.0;
        for (int k = 8; k < 30; ++k) {
            for (float y : window(x, k * 0.12 + from, k * 0.12 + to)) sum += y * y;
        }
        return 10 * std::log10(sum / (to - from));
    };
    const auto flat = play({0.0f, 0.0f}, 0.0f, 0.0f), punchy = play({0.0f, 0.0f}, 0.0f, 10.0f);
    CHECK(level(punchy, 0.114, 0.12) < level(flat, 0.114, 0.12) - 12.0);
    CHECK(level(punchy, 0.002, 0.01) > level(flat, 0.002, 0.01) + 1.0);
    CHECK(std::fabs(level(punchy, 0.05, 0.10) - level(flat, 0.05, 0.10)) < 0.5);  // the middle of the step does not move
}

TEST_CASE("octaves moves the shifted voices of the synth sequencer and leaves the direct one") {
    const auto play = [&](float st, float db) {
        dsp::SynthSequencerEffect fx;
        fx.prepare(kRate, kBlock);
        auto p = synthSequencer({st, st}, 100.0f, 0.0f, 0.0f, 6000.0f, 500.0f);
        p[dsp::SynthSequencerEffect::kOctaves] = db;
        return run(fx, p, sine(261.63, 3.0, 0.2));
    };
    CHECK(toneLevel(play(12.0f, 6.0f), kRate, 523.25) / toneLevel(play(12.0f, 0.0f), kRate, 523.25) == doctest::Approx(1.995).epsilon(0.02));
    CHECK(toneLevel(play(-12.0f, 6.0f), kRate, 130.81) / toneLevel(play(-12.0f, 0.0f), kRate, 130.81) == doctest::Approx(1.995).epsilon(0.02));
    CHECK(toneLevel(play(0.0f, 6.0f), kRate, 261.63) == doctest::Approx(toneLevel(play(0.0f, 0.0f), kRate, 261.63)));
}

TEST_CASE("the synth sequencer starts its pattern over with the first note after a silence") {
    // Seven steps and a half, 0.9 s of silence, then a note: it must open step 1 (an octave down), not the step the clock is at
    std::vector<float> in = sine(261.63, 0.9, 0.2);
    in.resize(in.size() + static_cast<size_t>(0.95 * kRate), 0.0f);
    const size_t at = in.size() / kBlock * kBlock;
    in.resize(at);
    const auto note = sine(261.63, 1.0, 0.2);
    in.insert(in.end(), note.begin(), note.end());
    dsp::SynthSequencerEffect fx;
    fx.prepare(kRate, kBlock);
    const auto out = run(fx, synthSequencer({-12.0f, 12.0f, 12.0f, 12.0f, 12.0f}, 0.0f), in);
    const double t = static_cast<double>(at) / kRate;
    const auto first = window(out, t + 0.03, t + 0.12), second = window(out, t + 0.15, t + 0.24);
    CHECK(toneLevel(first, 0, 130.81) > 3.0 * toneLevel(first, 0, 523.25));
    CHECK(toneLevel(second, 0, 523.25) > 3.0 * toneLevel(second, 0, 130.81));
}

TEST_CASE("the synth sequencer stays bounded at its extremes, silent on silence, the same at any block size, and does not allocate") {
    const auto in = richNote(130.81, 3.0, 0.4);
    for (const float resonance : {0.0f, 10.0f}) {
        for (const float cutoff : {100.0f, 12000.0f}) {
            dsp::SynthSequencerEffect fx;
            fx.prepare(kRate, kBlock);
            auto params = synthSequencer(kMotpPattern, 100.0f, 10.0f, resonance, cutoff, 5.0f);
            params[dsp::SynthSequencerEffect::kFat] = params[dsp::SynthSequencerEffect::kPunch] = resonance;
            for (float y : run(fx, params, in)) REQUIRE(std::fabs(y) < 8.0f);
        }
    }
    dsp::SynthSequencerEffect quiet;
    quiet.prepare(kRate, kBlock);
    for (float y : run(quiet, synthSequencer(kMotpPattern, 60.0f), std::vector<float>(kRate, 0.0f))) REQUIRE(y == 0.0f);

    const auto params = synthSequencer({0.0f, 0.0f, 0.0f}, 100.0f);  // the shifter itself works by block
    const auto blocks = [&](uint32_t size) {
        dsp::SynthSequencerEffect fx;
        fx.prepare(kRate, size);
        std::vector<float> out = in;
        testkit::AllocGuard guard;
        for (size_t offset = 0; offset + size <= out.size(); offset += size) {
            float* chans[1] = {out.data() + offset};
            AudioBlock block{chans, 1, size, offset};
            fx.process(block, block, params);
        }
        CHECK(guard.allocations() == 0);
        return out;
    };
    const auto a = blocks(64), b = blocks(32);
    float diff = 0.0f;
    for (size_t i = 0; i + 64 < a.size(); ++i) diff = std::max(diff, std::fabs(a[i] - b[i]));
    CHECK(diff < 1e-4f);
}

namespace {

using ReverbKind = dsp::ReverbEffect::Kind;

// Reverb parameters with the cuts wide open and no modulation unless asked
dsp::StageParams reverbParams(float mix, float decay, float size, float preDelay, float highCut = 20000.0f, float lowCut = 20.0f, float modulation = 0.0f,
                              float width = 100.0f) {
    return {mix, decay, size, preDelay, width, highCut, lowCut, modulation};
}

dsp::StageParams ambienceParams(float mix, float size, float preDelay, float highCut = 20000.0f, float lowCut = 20.0f, float width = 100.0f) {
    return {mix, size, preDelay, width, highCut, lowCut};
}

std::vector<float> reverbRun(ReverbKind kind, const dsp::StageParams& params, const std::vector<float>& in) {
    dsp::ReverbEffect fx(kind);
    fx.prepare(kRate, kBlock);
    return run(fx, params, in);
}

double db(double ratio) { return 20.0 * std::log10(std::max(ratio, 1.0e-12)); }

// White noise in -amplitude..amplitude
std::vector<float> noiseOf(double seconds, float amplitude) {
    std::vector<float> x(static_cast<size_t>(seconds * kRate));
    uint32_t seed = 7;
    for (auto& v : x) {
        seed = seed * 1664525u + 1013904223u;
        v = (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f) * amplitude;
    }
    return x;
}

}  // namespace

TEST_CASE("a reverb tail falls by 60 dB over its decay time") {
    for (const float decay : {0.5f, 2.0f, 8.0f, 20.0f}) {
        CAPTURE(decay);
        const auto in = impulse(static_cast<size_t>(3.0 * kRate));
        auto wet = wetOf(reverbRun(ReverbKind::Reverb, reverbParams(100.0f, decay, 60.0f, 0.0f), in), in);
        // The decay time is the one of the lows and mids (the highs die sooner, as in a room): one-pole low-pass at about 300 Hz
        float state = 0.0f;
        for (float& v : wet) v = state += (v - state) * 0.04f;
        // Level drop between two windows 0.5 s apart, in dB per second, against 60 dB per decay time
        const double slope = db(rms(wet, 0.8, 0.9) / rms(wet, 0.3, 0.4)) / 0.5;
        CHECK(slope == doctest::Approx(-60.0 / decay).epsilon(0.2));  // measured: 0.5 to 8 s within 4%, 20 s gives 17 s
    }
}

TEST_CASE("the reverb waits for its pre-delay and leaves the dry signal untouched") {
    const auto in = impulse(kRate);
    const auto out = reverbRun(ReverbKind::Reverb, reverbParams(100.0f, 2.0f, 60.0f, 50.0f), in);
    CHECK(out[64] == doctest::Approx(1.0).epsilon(1.0e-6));
    // Nothing before the pre-delay (2400 samples after the impulse), the room after it
    float before = 0.0f;
    for (size_t i = 65; i < 64 + 2400; ++i) before = std::max(before, std::fabs(out[i]));
    CHECK(before < 1.0e-6f);
    CHECK(rms(out, (64.0 + 2400.0) / kRate, 0.2) > 1.0e-3);
}

TEST_CASE("a reverb fed with noise sounds about as loud as its input at any decay") {
    const auto in = noiseOf(4.0, 0.3);
    for (const float decay : {0.5f, 2.0f, 20.0f}) {
        CAPTURE(decay);
        const auto wet = wetOf(reverbRun(ReverbKind::Reverb, reverbParams(100.0f, decay, 60.0f, 0.0f), in), in);
        CHECK(std::fabs(db(rms(wet, 2.0, 4.0) / rms(in, 2.0, 4.0))) < 3.0);
    }
}

TEST_CASE("an ambience is mostly early reflections and dies out quickly") {
    const auto in = impulse(kRate);
    const auto wet = wetOf(reverbRun(ReverbKind::Ambience, ambienceParams(100.0f, 50.0f, 0.0f), in), in);
    const double early = rms(wet, 0.0, 0.08);
    CHECK(early > 1.0e-3);
    CHECK(db(rms(wet, 0.6, 0.7) / early) < -40.0);
    // A larger room rings longer
    const auto big = wetOf(reverbRun(ReverbKind::Ambience, ambienceParams(100.0f, 100.0f, 0.0f), in), in);
    const auto small = wetOf(reverbRun(ReverbKind::Ambience, ambienceParams(100.0f, 0.0f, 0.0f), in), in);
    CHECK(rms(big, 0.2, 0.3) / rms(big, 0.0, 0.08) > 4.0 * rms(small, 0.2, 0.3) / rms(small, 0.0, 0.08));
}

TEST_CASE("the reverb high cut darkens the tail") {
    const auto in = noiseOf(0.5, 0.3);
    const auto bright = wetOf(reverbRun(ReverbKind::Reverb, reverbParams(100.0f, 2.0f, 60.0f, 0.0f, 20000.0f), in), in);
    const auto dark = wetOf(reverbRun(ReverbKind::Reverb, reverbParams(100.0f, 2.0f, 60.0f, 0.0f, 2000.0f), in), in);
    const double brightRatio = toneLevel(bright, kRate / 4, 8000.0) / toneLevel(bright, kRate / 4, 500.0);
    const double darkRatio = toneLevel(dark, kRate / 4, 8000.0) / toneLevel(dark, kRate / 4, 500.0);
    CHECK(darkRatio < 0.1 * brightRatio);
}

TEST_CASE("a reverb with its mix at zero is transparent, stays bounded and does not allocate") {
    for (const ReverbKind kind : {ReverbKind::Reverb, ReverbKind::Ambience}) {
        CAPTURE(static_cast<int>(kind));
        const auto in = note(220.0, 0.5);
        const dsp::StageParams silent = kind == ReverbKind::Reverb ? reverbParams(0.0f, 8.0f, 100.0f, 30.0f) : ambienceParams(0.0f, 100.0f, 30.0f);
        const auto dry = reverbRun(kind, silent, in);
        for (size_t i = 0; i < in.size(); ++i) REQUIRE(dry[i] == in[i]);

        // Longest decay, largest room, deepest modulation, full mix, on loud noise; every parameter moves while it runs
        dsp::ReverbEffect fx(kind);
        fx.prepare(kRate, kBlock);
        auto buffer = noiseOf(6.0, 0.5);
        testkit::AllocGuard guard;
        float peak = 0.0f;
        for (size_t offset = 0; offset + kBlock <= buffer.size(); offset += kBlock) {
            const float t = static_cast<float>(offset % kRate) / static_cast<float>(kRate);
            const dsp::StageParams p = kind == ReverbKind::Reverb ? reverbParams(100.0f, 20.0f, 100.0f * t, 200.0f * t, 20000.0f, 20.0f, 100.0f)
                                                                 : ambienceParams(100.0f, 100.0f * t, 200.0f * t, 20000.0f, 20.0f);
            float* chans[1] = {buffer.data() + offset};
            AudioBlock block{chans, 1, kBlock, offset};
            fx.process(block, block, p);
            for (size_t i = 0; i < kBlock; ++i) {
                REQUIRE(std::isfinite(chans[0][i]));
                peak = std::max(peak, std::fabs(chans[0][i]));
            }
        }
        CHECK(guard.allocations() == 0);
        CHECK(peak < 10.0f);
    }
}

namespace {

// Runs a reverb on a two-channel block fed with the same signal on both sides; returns the two output channels
std::pair<std::vector<float>, std::vector<float>> reverbRunStereo(ReverbKind kind, const dsp::StageParams& params, const std::vector<float>& in) {
    dsp::ReverbEffect fx(kind);
    fx.prepare(kRate, kBlock);
    std::vector<float> l(in), r(in);
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        float* chans[2] = {l.data() + offset, r.data() + offset};
        AudioBlock block{chans, 2, kBlock, offset};
        fx.process(block, block, params);
    }
    return {l, r};
}

// Normalized correlation of two signals over a span of seconds
double correlation(const std::vector<float>& a, const std::vector<float>& b, double from, double to) {
    double ab = 0.0, aa = 0.0, bb = 0.0;
    for (size_t i = static_cast<size_t>(from * kRate); i < static_cast<size_t>(to * kRate); ++i) {
        ab += static_cast<double>(a[i]) * b[i];
        aa += static_cast<double>(a[i]) * a[i];
        bb += static_cast<double>(b[i]) * b[i];
    }
    return ab / std::sqrt(std::max(aa * bb, 1.0e-30));
}

}  // namespace

TEST_CASE("a reverb answers a mono guitar with two decorrelated sides, and with the mono room at width zero") {
    const auto in = noiseOf(3.0, 0.3);
    for (const ReverbKind kind : {ReverbKind::Reverb, ReverbKind::Ambience}) {
        CAPTURE(static_cast<int>(kind));
        auto params = [&](float width) {
            return kind == ReverbKind::Reverb ? reverbParams(100.0f, 2.0f, 60.0f, 0.0f, 20000.0f, 20.0f, 30.0f, width)
                                              : ambienceParams(100.0f, 50.0f, 0.0f, 20000.0f, 20.0f, width);
        };
        const auto [wideL, wideR] = reverbRunStereo(kind, params(100.0f), in);
        const auto wetL = wetOf(wideL, in), wetR = wetOf(wideR, in);
        CHECK(std::fabs(correlation(wetL, wetR, 1.0, 3.0)) < 0.2);
        // Each side keeps the level of the mono room
        const auto monoWet = wetOf(reverbRun(kind, params(100.0f), in), in);
        CHECK(std::fabs(db(rms(wetL, 1.0, 3.0) / rms(monoWet, 1.0, 3.0))) < 1.5);
        CHECK(std::fabs(db(rms(wetR, 1.0, 3.0) / rms(monoWet, 1.0, 3.0))) < 1.5);

        // Width zero: both sides are the one-channel output, sample for sample
        const auto [narrowL, narrowR] = reverbRunStereo(kind, params(0.0f), in);
        const auto mono = reverbRun(kind, params(0.0f), in);
        for (size_t i = 0; i < in.size(); ++i) {
            REQUIRE(narrowL[i] == mono[i]);
            REQUIRE(narrowR[i] == mono[i]);
        }
    }
}

TEST_CASE("a stage slot gives a mono effect the mean of a stereo input and reports the width it outputs") {
    dsp::StageSlot slot;
    slot.prepare(kRate, kBlock);
    auto prepared = [](dsp::StageType type) {
        auto fx = dsp::makeStageEffect(type);
        fx->prepare(kRate, kBlock);
        return fx;
    };
    slot.install(prepared(dsp::StageType::Pitch));
    slot.setParams(dsp::StageType::Pitch, {0.0f, 0.0f, 0.0f, 0.0f, 100.0f});  // dry only: a pass-through of what it hears
    slot.setEnabled(true);
    std::vector<float> l(kBlock), r(kBlock);
    for (int b = 0; b < 40; ++b) {
        for (size_t i = 0; i < kBlock; ++i) {
            l[i] = 0.4f;
            r[i] = -0.2f;
        }
        float* chans[2] = {l.data(), r.data()};
        AudioBlock block{chans, 2, kBlock, 0};
        slot.setStereoInput(true);
        slot.process(ConstAudioBlock(block), block);
    }
    CHECK_FALSE(slot.stereoOutput());
    CHECK(l[kBlock - 1] == doctest::Approx(0.1f));
    CHECK(r[kBlock - 1] == doctest::Approx(0.1f));

    slot.install(prepared(dsp::StageType::Reverb));
    slot.setParams(dsp::StageType::Reverb, reverbParams(50.0f, 2.0f, 60.0f, 0.0f));
    const auto noise = noiseOf(1.0, 0.3);
    for (size_t offset = 0; offset + kBlock <= noise.size(); offset += kBlock) {
        std::copy(noise.begin() + static_cast<long>(offset), noise.begin() + static_cast<long>(offset + kBlock), l.begin());
        std::copy(l.begin(), l.end(), r.begin());
        float* chans[2] = {l.data(), r.data()};
        AudioBlock block{chans, 2, kBlock, 0};
        slot.setStereoInput(false);
        slot.process(ConstAudioBlock(block), block);
    }
    CHECK(slot.stereoOutput());
    double diff = 0.0;
    for (size_t i = 0; i < kBlock; ++i) diff = std::max(diff, std::fabs(static_cast<double>(l[i]) - r[i]));
    CHECK(diff > 1.0e-3);
}

namespace {

// Spring parameters: low cut wide open unless asked
dsp::StageParams springParams(float mix, float decay, float size, float dispersion = 50.0f, float width = 100.0f, float dwell = 5.0f, float lowCut = 20.0f) {
    return {mix, decay, dwell, size, dispersion, width, lowCut};
}

// Runs a spring on two equal channels; returns the two outputs
std::pair<std::vector<float>, std::vector<float>> springRunStereo(const dsp::StageParams& params, const std::vector<float>& in) {
    dsp::SpringReverbEffect fx;
    fx.prepare(kRate, kBlock);
    std::vector<float> l(in), r(in);
    for (size_t offset = 0; offset + kBlock <= in.size(); offset += kBlock) {
        float* chans[2] = {l.data() + offset, r.data() + offset};
        AudioBlock block{chans, 2, kBlock, offset};
        fx.process(block, block, params);
    }
    return {l, r};
}

std::vector<float> springRunMono(const dsp::StageParams& params, const std::vector<float>& in) {
    dsp::SpringReverbEffect fx;
    fx.prepare(kRate, kBlock);
    return run(fx, params, in);
}

// Envelope of one band of a signal (band-pass, then a 1 ms one-pole on the magnitude)
std::vector<float> bandEnvelope(const std::vector<float>& x, double hz, double q = 4.0) {
    const dsp::BiquadCoeffs k = dsp::designBiquad(dsp::FilterType::BandPass, kRate, hz, q, 0.0);
    dsp::BiquadState st;
    std::vector<float> env(x.size());
    float e = 0.0f;
    const float a = 1.0f - std::exp(-1.0f / (0.001f * kRate));
    for (size_t i = 0; i < x.size(); ++i) {
        e += (std::fabs(dsp::processBiquad(k, st, x[i])) - e) * a;
        env[i] = e;
    }
    return env;
}

double peakTime(const std::vector<float>& x, double from, double to) {
    return static_cast<double>(peakAfter(x, static_cast<size_t>(from * kRate), static_cast<size_t>(to * kRate))) / kRate;
}

}  // namespace

TEST_CASE("a spring chirps: below its transition frequency the highs of an echo come tens of ms after the lows") {
    const auto in = impulse(kRate / 2);
    // Full width: the left side is the first spring alone (plus the faint wide-band chirps)
    const auto [l, r] = springRunStereo(springParams(100.0f, 2.5f, 50.0f), in);
    const auto wet = wetOf(l, in);
    const double fc = dsp::SpringReverbEffect::transitionHz(kRate);
    const double low = peakTime(bandEnvelope(wet, 500.0), 0.0, 0.052);
    const double high = peakTime(bandEnvelope(wet, 0.95 * fc), 0.0, 0.052);
    CHECK(low < 0.010);
    CHECK(high - low > 0.020);
    // Above the transition frequency only the wide-band chirps remain, far below the main ones
    // (per hertz: a constant-Q band at 7 kHz is 7 times as wide as at 1 kHz; measured -17.6 dB)
    const double perHertz = db(rms(bandEnvelope(wet, 7000.0), 0.0, 0.5) / rms(bandEnvelope(wet, 1000.0), 0.0, 0.5)) - 10.0 * std::log10(7.0);
    CHECK(perHertz < -15.0);
}

TEST_CASE("a spring repeats its echoes at the period its size sets") {
    const auto in = impulse(kRate / 2);
    for (const float size : {0.0f, 50.0f, 100.0f}) {
        CAPTURE(size);
        const auto [l, r] = springRunStereo(springParams(100.0f, 2.5f, size), in);
        const auto env = bandEnvelope(wetOf(l, in), 500.0);
        const double first = peakTime(env, 0.0, 0.015);
        const double second = peakTime(env, first + 0.015, first + 0.12);
        // Loop of 25..75 ms plus the alignment of the low band (3.6 ms at the default dispersion)
        const double expected = 0.025 + 0.0005 * size + 0.0036;
        CHECK(second - first == doctest::Approx(expected).epsilon(0.08));
    }
}

TEST_CASE("a spring decays at its decay time and stays near the input level on noise") {
    for (const float decay : {1.0f, 4.0f}) {
        CAPTURE(decay);
        const auto in = impulse(static_cast<size_t>(2.5 * kRate));
        auto wet = wetOf(springRunMono(springParams(100.0f, decay, 50.0f), in), in);
        float state = 0.0f;
        for (float& v : wet) v = state += (v - state) * 0.04f;  // the lows (about 300 Hz), where the decay is set
        const double slope = db(rms(wet, 1.0, 1.4) / rms(wet, 0.2, 0.6)) / 0.8;
        CHECK(slope == doctest::Approx(-60.0 / decay).epsilon(0.25));
    }
    const auto noise = noiseOf(4.0, 0.3);
    for (const float decay : {0.5f, 2.5f, 6.0f}) {
        CAPTURE(decay);
        // One side (a one-channel output is the mean of two decorrelated springs, about 3 dB lower)
        const auto [l, r] = springRunStereo(springParams(100.0f, decay, 50.0f), noise);
        CHECK(std::fabs(db(rms(wetOf(l, noise), 2.0, 4.0) / rms(noise, 2.0, 4.0))) < 3.0);
    }
}

TEST_CASE("the two springs make two sides, summed on both at width zero") {
    const auto in = noiseOf(3.0, 0.3);
    const auto [l, r] = springRunStereo(springParams(100.0f, 2.5f, 50.0f), in);
    CHECK(std::fabs(correlation(wetOf(l, in), wetOf(r, in), 1.0, 3.0)) < 0.2);  // measured 0.06
    const auto [nl, nr] = springRunStereo(springParams(100.0f, 2.5f, 50.0f, 50.0f, 0.0f), in);
    const auto mono = springRunMono(springParams(100.0f, 2.5f, 50.0f, 50.0f, 0.0f), in);
    for (size_t i = 0; i < in.size(); ++i) {
        REQUIRE(nl[i] == mono[i]);
        REQUIRE(nr[i] == mono[i]);
    }
}

TEST_CASE("a spring with its mix at zero is transparent, stays bounded and does not allocate") {
    const auto in = note(220.0, 0.5);
    const auto dry = springRunMono(springParams(0.0f, 6.0f, 100.0f), in);
    for (size_t i = 0; i < in.size(); ++i) REQUIRE(dry[i] == in[i]);

    dsp::SpringReverbEffect fx;
    fx.prepare(kRate, kBlock);
    auto l = noiseOf(6.0, 0.9);
    auto r = l;
    testkit::AllocGuard guard;
    float peak = 0.0f;
    for (size_t offset = 0; offset + kBlock <= l.size(); offset += kBlock) {
        const float t = static_cast<float>(offset % kRate) / static_cast<float>(kRate);
        // Longest decay, hardest dwell, every loop control moving
        const dsp::StageParams p = springParams(100.0f, 6.0f, 100.0f * t, 100.0f * (1.0f - t), 100.0f * t, 10.0f, 20.0f);
        float* chans[2] = {l.data() + offset, r.data() + offset};
        AudioBlock block{chans, 2, kBlock, offset};
        fx.process(block, block, p);
        for (size_t i = 0; i < kBlock; ++i) {
            REQUIRE(std::isfinite(chans[0][i]));
            REQUIRE(std::isfinite(chans[1][i]));
            peak = std::max({peak, std::fabs(chans[0][i]), std::fabs(chans[1][i])});
        }
    }
    CHECK(guard.allocations() == 0);
    CHECK(peak < 10.0f);
}

namespace {

// Runs a signal through a compressor in blocks of `blockSize`
std::vector<float> compress(const std::vector<float>& in, const dsp::StageParams& params, uint32_t blockSize = kBlock) {
    dsp::CompressorEffect fx;
    fx.prepare(kRate, blockSize);
    std::vector<float> out = in;
    for (size_t offset = 0; offset < out.size(); offset += blockSize) {
        float* chans[1] = {out.data() + offset};
        AudioBlock block{chans, 1, static_cast<uint32_t>(std::min<size_t>(blockSize, out.size() - offset)), offset};
        fx.process(block, block, params);
    }
    return out;
}

float peakDb(const std::vector<float>& x, double from, double to) {
    float peak = 0.0f;
    for (size_t i = static_cast<size_t>(from * kRate); i < static_cast<size_t>(to * kRate); ++i) peak = std::max(peak, std::fabs(x[i]));
    return 20.0f * std::log10(peak);
}

float levelAfter(float inDb, const dsp::StageParams& params) {
    return peakDb(compress(sine(196.0, 2.0, std::pow(10.0, inDb / 20.0)), params), 1.5, 2.0);
}

}  // namespace

TEST_CASE("a compressor brings quiet and loud notes together and keeps the reference level") {
    for (float intensity : {2.0f, 5.0f, 10.0f}) {
        CAPTURE(intensity);
        CHECK(levelAfter(-12.0f, {intensity, 5.0f, 0.0f, 100.0f}) == doctest::Approx(-12.0f).epsilon(0.05));
    }
    // 24 dB between two notes: about 8 left at 5, less at 10, where both are above the knee (4:1)
    const float range5 = levelAfter(-6.0f, {5.0f, 5.0f, 0.0f, 100.0f}) - levelAfter(-30.0f, {5.0f, 5.0f, 0.0f, 100.0f});
    const float range10 = levelAfter(-6.0f, {10.0f, 5.0f, 0.0f, 100.0f}) - levelAfter(-30.0f, {10.0f, 5.0f, 0.0f, 100.0f});
    MESSAGE("24 dB of playing: " << range5 << " dB at 5, " << range10 << " dB at 10");
    CHECK(range5 < 15.0f);
    CHECK(range10 < 8.0f);
    CHECK(levelAfter(-20.0f, {5.0f, 5.0f, 6.0f, 100.0f}) - levelAfter(-20.0f, {5.0f, 5.0f, 0.0f, 100.0f}) == doctest::Approx(6.0f).epsilon(0.01));
}

TEST_CASE("a compressor at intensity zero or with its mix at zero is transparent") {
    const auto in = note(110.0, 1.0);
    for (const dsp::StageParams& p : {dsp::StageParams{0.0f, 5.0f, 0.0f, 100.0f}, dsp::StageParams{10.0f, 5.0f, 0.0f, 0.0f}}) {
        const auto out = compress(in, p);
        float worst = 0.0f;
        for (size_t i = 0; i < in.size(); ++i) worst = std::max(worst, std::fabs(out[i] - in[i]));
        CHECK(worst < 1e-5f);
    }
}

TEST_CASE("the compressor's attack lets the pick through or flattens it") {
    const auto in = sine(440.0, 1.0, 0.25);
    auto pick = [&](float attack) {
        const auto out = compress(in, {7.0f, attack, 0.0f, 100.0f});
        return peakDb(out, 0.002, 0.012) - peakDb(out, 0.8, 1.0);
    };
    MESSAGE("pick over sustain: " << pick(0.0f) << " dB at 0, " << pick(10.0f) << " dB at 10");
    CHECK(pick(0.0f) < 2.0f);
    CHECK(pick(10.0f) > 6.0f);
}

TEST_CASE("a compressor sustains a note, adds little distortion and no jump") {
    // A decaying string falls by less once compressed
    const auto string = note(196.0, 3.0, 1.2);
    const auto held = compress(string, {8.0f, 5.0f, 0.0f, 100.0f});
    const float before = peakDb(string, 0.3, 0.4) - peakDb(string, 2.8, 2.9);
    const float after = peakDb(held, 0.3, 0.4) - peakDb(held, 2.8, 2.9);
    MESSAGE("decay over 2.5 s: " << before << " dB before, " << after << " dB after");
    CHECK(after < 0.6f * before);

    // The low E at full intensity: what is left once its best-fitting sine is taken away
    const auto low = compress(sine(82.41, 2.0, 0.25), {10.0f, 0.0f, 0.0f, 100.0f});
    double s = 0, c = 0, total = 0;
    const size_t from = low.size() / 2, n = static_cast<size_t>(std::lround(kRate * 40 / 82.41));
    for (size_t i = from; i < from + n; ++i) {
        const double w = 2.0 * kPi * 82.41 * static_cast<double>(i) / kRate;
        s += low[i] * std::sin(w);
        c += low[i] * std::cos(w);
        total += static_cast<double>(low[i]) * low[i];
    }
    const double tone = 2.0 * (s * s + c * c) / static_cast<double>(n);
    const double residueDb = 10.0 * std::log10((total - tone) / total);
    MESSAGE("distortion on a low E: " << residueDb << " dB");
    CHECK(residueDb < -35.0);
}

TEST_CASE("a compressor never pushes a pick past full scale, whatever the block size, without allocating") {
    std::vector<float> in(kRate, 0.0f);
    const auto hit = sine(220.0, 0.5, 0.7);
    std::copy(hit.begin(), hit.end(), in.begin() + kRate / 2);
    const dsp::StageParams params{10.0f, 10.0f, 0.0f, 100.0f};
    const auto out = compress(in, params);
    CHECK(peakDb(out, 0.0, 1.0) < 0.01f);
    const auto odd = compress(in, params, 13);
    for (size_t i = 0; i < out.size(); ++i) REQUIRE(odd[i] == doctest::Approx(out[i]).epsilon(1e-4));

    dsp::CompressorEffect fx;
    fx.prepare(kRate, kBlock);
    std::vector<float> buffer(kBlock, 0.1f);
    float* chans[1] = {buffer.data()};
    AudioBlock block{chans, 1, kBlock, 0};
    testkit::AllocGuard guard;
    for (int i = 0; i < 100; ++i) fx.process(block, block, params);
    CHECK(guard.allocations() == 0);
}

namespace {

// Power of one frequency over the second half of a one-second signal (a whole number of periods for a multiple of 2 Hz)
double tonePower(const std::vector<float>& x, double hz) {
    double s = 0, c = 0;
    const size_t from = x.size() / 2, n = x.size() - from;
    for (size_t i = from; i < x.size(); ++i) {
        const double w = 2.0 * kPi * hz * static_cast<double>(i) / kRate;
        s += x[i] * std::sin(w);
        c += x[i] * std::cos(w);
    }
    return 2.0 * (s * s + c * c) / (static_cast<double>(n) * static_cast<double>(n));
}

}  // namespace

namespace {

// Runs a signal through a Phaser 90 in blocks of `blockSize`
std::vector<float> phase90(const std::vector<float>& in, const dsp::StageParams& params, uint32_t blockSize = kBlock) {
    dsp::PhaserEffect fx;
    fx.prepare(kRate, blockSize);
    std::vector<float> out = in;
    for (size_t offset = 0; offset < out.size(); offset += blockSize) {
        float* chans[1] = {out.data() + offset};
        AudioBlock block{chans, 1, static_cast<uint32_t>(std::min<size_t>(blockSize, out.size() - offset)), offset};
        fx.process(block, block, params);
    }
    return out;
}

// Lowest and highest level of a tone (dB, over windows of two periods) while the phaser sweeps
std::pair<float, float> sweepRange(double hz, const dsp::StageParams& params) {
    const auto out = phase90(sine(hz, 4.0, 1.0), params);
    const size_t window = static_cast<size_t>(2.0 * kRate / hz);
    float low = 1e9f, high = 0.0f;
    for (size_t from = kRate / 2; from + window <= out.size(); from += window) {
        float peak = 0.0f;
        for (size_t i = from; i < from + window; ++i) peak = std::max(peak, std::fabs(out[i]));
        low = std::min(low, peak);
        high = std::max(high, peak);
    }
    return {20.0f * std::log10(low), 20.0f * std::log10(high)};
}

}  // namespace

TEST_CASE("the Phaser 90 follows a simulation of its circuit") {
    struct Run { const char* name; float version, bias, rate; double limit; };
    for (const Run& run : {Run{"script_t0_r4_a0.3", 0, 7, 4, -40}, Run{"block_t0_r4_a0.3", 1, 7, 4, -40}, Run{"block_t0_r4_a1.0", 1, 7, 4, -40},
                           Run{"script_t-0.5_r2_a0.3", 0, 7.0f - 0.5f / 0.14f, 2, -40}}) {
        std::ifstream file(std::string(JAMZERO_PHASER_90_FIXTURE_DIR) + "/" + run.name + ".f32", std::ios::binary);
        std::vector<float> in, wanted;
        for (float pair[2]; file.read(reinterpret_cast<char*>(pair), sizeof(pair));) {
            in.push_back(pair[0] / dsp::PhaserEffect::kVoltsFullScale);
            wanted.push_back(pair[1]);
        }
        REQUIRE(in.size() > 4000);
        const float speed = 10.0f * std::log(run.rate / 0.1f) / std::log(80.0f);
        const auto out = phase90(in, {speed, run.version, run.bias});
        double error = 0, power = 0;
        for (size_t i = 0; i < in.size(); ++i) {
            const double y = out[i] * dsp::PhaserEffect::kVoltsFullScale - wanted[i];
            error += y * y;
            power += static_cast<double>(wanted[i]) * wanted[i];
        }
        MESSAGE(run.name << ": error " << 10 * std::log10(error / power) << " dB");
        CHECK(10 * std::log10(error / power) < run.limit);
    }
}

TEST_CASE("the Phaser 90 sweeps deep notches through the mids, and its block version stands out more") {
    for (double hz : {500.0, 1000.0}) {
        const auto script = sweepRange(hz, {4.0f, 0.0f, 7.0f}), block = sweepRange(hz, {4.0f, 1.0f, 7.0f});
        MESSAGE(hz << " Hz: script " << script.first << " to " << script.second << " dB, block " << block.first << " to " << block.second << " dB");
        CHECK(script.first < -18.0f);
        CHECK(std::fabs(script.second) < 0.5f);  // the input's high-pass and a JFET that bends a loud tone
        CHECK(block.second > 1.0f);
        CHECK(block.second < 3.0f);
    }
}

TEST_CASE("the Phaser 90 repeats its sweep at the rate of its Speed knob") {
    CHECK(dsp::PhaserEffect::rateHz(0.0f) == doctest::Approx(0.1f));
    CHECK(dsp::PhaserEffect::rateHz(10.0f) == doctest::Approx(8.0f));
    // 8 Hz: one sweep is 6000 samples, 50 periods of a 400 Hz tone
    const auto out = phase90(sine(400.0, 2.0, 0.5), {10.0f, 1.0f, 7.0f});
    float same = 0.0f, half = 0.0f;
    for (size_t i = kRate; i + 6000 < out.size(); ++i) {
        same = std::max(same, std::fabs(out[i + 6000] - out[i]));
        half = std::max(half, std::fabs(out[i + 2400] - out[i]));
    }
    CHECK(same < 0.01f);
    CHECK(half > 0.2f);
}

TEST_CASE("the Phaser 90 plays the same at any block size, switches version without a click and does not allocate") {
    const auto in = note(196.0, 1.0);
    const auto out = phase90(in, {6.0f, 1.0f, 7.0f}), odd = phase90(in, {6.0f, 1.0f, 7.0f}, 13);
    for (size_t i = 0; i < out.size(); ++i) REQUIRE(odd[i] == out[i]);

    dsp::PhaserEffect fx;
    fx.prepare(kRate, kBlock);
    const auto tone = sine(196.0, 2.0, 0.5);
    float last = 0.0f, worst = 0.0f;
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= tone.size(); offset += kBlock) {
        float buffer[kBlock];
        std::copy(tone.begin() + static_cast<long>(offset), tone.begin() + static_cast<long>(offset + kBlock), buffer);
        float* chans[1] = {buffer};
        AudioBlock block{chans, 1, kBlock, offset};
        const bool one = (offset / 4800) % 2 == 0;
        fx.process(block, block, {one ? 10.0f : 2.0f, one ? 1.0f : 0.0f, one ? 7.0f : 4.0f});
        for (float y : buffer) {
            worst = std::max(worst, std::fabs(y - last));
            last = y;
        }
    }
    CHECK(guard.allocations() == 0);
    // The tone itself steps by 0.013 a sample, 0.017 at the top of the block version
    CHECK(worst < 0.022f);
}

namespace {

using Stereo = std::pair<std::vector<float>, std::vector<float>>;

// Runs a mono signal through an effect on two channels in blocks of `blockSize`
Stereo runStereo(dsp::StageEffect& fx, const std::vector<float>& in, const dsp::StageParams& params, uint32_t blockSize = kBlock) {
    fx.prepare(kRate, blockSize);
    Stereo out{in, in};
    for (size_t offset = 0; offset < in.size(); offset += blockSize) {
        float* chans[2] = {out.first.data() + offset, out.second.data() + offset};
        AudioBlock block{chans, 2, static_cast<uint32_t>(std::min<size_t>(blockSize, in.size() - offset)), offset};
        fx.process(block, block, params);
    }
    return out;
}

Stereo chorus(const std::vector<float>& in, const dsp::StageParams& params, uint32_t blockSize = kBlock) {
    dsp::ChorusEffect fx;
    return runStereo(fx, in, params, blockSize);
}

// Lowest and highest pitch of a tone against its own (cents), from the time between upward zero crossings 10 periods apart
std::pair<double, double> detune(const std::vector<float>& x, double hz) {
    std::vector<double> crossings;
    for (size_t i = kRate / 4; i + 1 < x.size(); ++i) {
        if (x[i] < 0.0f && x[i + 1] >= 0.0f) crossings.push_back(static_cast<double>(i) + x[i] / (x[i] - x[i + 1]));
    }
    double low = 1e9, high = -1e9;
    for (size_t i = 0; i + 10 < crossings.size(); ++i) {
        const double cents = 1200.0 * std::log2(10.0 * kRate / (crossings[i + 10] - crossings[i]) / hz);
        low = std::min(low, cents);
        high = std::max(high, cents);
    }
    return {low, high};
}

}  // namespace

TEST_CASE("the chorus detunes its copy as far as Depth asks, at any speed") {
    const auto in = sine(1000.0, 4.0, 0.5);
    for (float speed : {6.0f, 10.0f}) {
        const auto full = detune(chorus(in, {speed, 10.0f, 100.0f}).first, 1000.0), half = detune(chorus(in, {speed, 5.0f, 100.0f}).first, 1000.0);
        MESSAGE("speed " << speed << " (" << dsp::ChorusEffect::rateHz(speed) << " Hz): " << full.first << " to " << full.second << " cents at depth 10, "
                         << half.first << " to " << half.second << " at 5");
        CHECK(full.second == doctest::Approx(40.0).epsilon(0.1));
        CHECK(full.first == doctest::Approx(-40.0).epsilon(0.1));
        CHECK(half.second == doctest::Approx(20.0).epsilon(0.1));
    }
}

TEST_CASE("the chorus keeps the level, spreads its two sides and is transparent with its mix at zero") {
    // Noise: no frequency is favoured by the comb
    std::vector<float> noise(kRate * 4);
    uint32_t seed = 1;
    for (float& x : noise) {
        seed = seed * 1664525u + 1013904223u;
        x = 0.2f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
    }
    const auto out = chorus(noise, {4.0f, 5.0f, 50.0f});
    double in2 = 0, l2 = 0, r2 = 0, lr = 0;
    for (size_t i = kRate; i < noise.size(); ++i) {
        in2 += static_cast<double>(noise[i]) * noise[i];
        l2 += static_cast<double>(out.first[i]) * out.first[i];
        r2 += static_cast<double>(out.second[i]) * out.second[i];
        lr += static_cast<double>(out.first[i]) * out.second[i];
    }
    MESSAGE("noise: left " << 10 * std::log10(l2 / in2) << " dB, right " << 10 * std::log10(r2 / in2) << " dB, correlation " << lr / std::sqrt(l2 * r2));
    // White noise is mostly treble, which the copy's high cut takes part of
    CHECK(std::fabs(10 * std::log10(l2 / in2)) < 2.0);
    CHECK(std::fabs(10 * std::log10(r2 / in2)) < 2.0);
    CHECK(lr / std::sqrt(l2 * r2) < 0.8);

    const auto dry = chorus(noise, {4.0f, 5.0f, 0.0f});
    for (size_t i = 0; i < noise.size(); ++i) REQUIRE(dry.first[i] == noise[i]);
}

TEST_CASE("the tremolo moves the level between Depth and full, at its speed") {
    // A constant shows the gain itself; 12 Hz is 4000 samples
    const std::vector<float> ones(kRate * 2, 1.0f);
    for (float wave : {0.0f, 1.0f}) {
        dsp::TremoloEffect fx;
        const auto out = runStereo(fx, ones, {10.0f, 6.0f, wave}).first;
        const auto [low, high] = std::minmax_element(out.begin() + kRate, out.end());
        CAPTURE(wave);
        CHECK(*low == doctest::Approx(0.4f).epsilon(0.03));
        CHECK(*high == doctest::Approx(1.0f).epsilon(0.02));
        float same = 0.0f, worst = 0.0f;
        for (size_t i = kRate; i + 4000 < out.size(); ++i) {
            same = std::max(same, std::fabs(out[i + 4000] - out[i]));
            worst = std::max(worst, std::fabs(out[i + 1] - out[i]));
        }
        CHECK(same < 0.02f);
        CHECK(worst < 0.006f);  // even chopped, no jump
    }
    dsp::TremoloEffect still;
    const auto flat = runStereo(still, ones, {5.0f, 0.0f, 1.0f}).first;
    for (float y : flat) REQUIRE(y == 1.0f);
}

TEST_CASE("chorus and tremolo play the same at any block size, take knob changes without a click and do not allocate") {
    const auto in = note(196.0, 1.0);
    const auto a = chorus(in, {7.0f, 8.0f, 50.0f}), b = chorus(in, {7.0f, 8.0f, 50.0f}, 13);
    dsp::TremoloEffect t1, t2;
    const auto c = runStereo(t1, in, {7.0f, 8.0f, 1.0f}), d = runStereo(t2, in, {7.0f, 8.0f, 1.0f}, 13);
    for (size_t i = 0; i < in.size(); ++i) {
        REQUIRE(a.first[i] == doctest::Approx(b.first[i]).epsilon(1e-4));
        REQUIRE(c.first[i] == d.first[i]);
    }

    for (dsp::StageType type : {dsp::StageType::Chorus, dsp::StageType::Tremolo}) {
        auto fx = dsp::makeStageEffect(type);
        fx->prepare(kRate, kBlock);
        const auto tone = sine(196.0, 2.0, 0.5);
        float last = 0.0f, worst = 0.0f;
        testkit::AllocGuard guard;
        for (size_t offset = 0; offset + kBlock <= tone.size(); offset += kBlock) {
            float left[kBlock], right[kBlock];
            for (uint32_t i = 0; i < kBlock; ++i) left[i] = right[i] = tone[offset + i];
            float* chans[2] = {left, right};
            AudioBlock block{chans, 2, kBlock, offset};
            const bool one = (offset / 4800) % 2 == 0;
            fx->process(block, block, {one ? 10.0f : 2.0f, one ? 10.0f : 0.0f, type == dsp::StageType::Tremolo ? (one ? 1.0f : 0.0f) : (one ? 100.0f : 20.0f)});
            for (float y : left) {
                worst = std::max(worst, std::fabs(y - last));
                last = y;
            }
        }
        CAPTURE(static_cast<int>(type));
        CHECK(guard.allocations() == 0);
        CHECK(worst < 0.025f);  // the tone itself steps by 0.013 a sample, 0.018 with both at their loudest
    }
}

namespace {

// A complex measure of each side at one frequency, the first half second left out
std::pair<std::complex<double>, std::complex<double>> sidesAt(const dsp::StageParams& params, double hz) {
    dsp::SpreadEffect fx;
    const auto out = runStereo(fx, sine(hz, 1.0, 0.5), params);
    std::complex<double> l = 0, r = 0;
    for (size_t i = kRate / 2; i < out.first.size(); ++i) {
        const auto turn = std::polar(8.0 / kRate, -2.0 * M_PI * hz * static_cast<double>(i) / kRate);
        l += static_cast<double>(out.first[i]) * turn;
        r += static_cast<double>(out.second[i]) * turn;
    }
    return {l, r};
}

// Likeness (-1 to 1) of the two sides over a band, and the level of the left one against the right one (dB)
std::pair<double, double> likeness(const dsp::StageParams& params, double low, double high) {
    double l2 = 0, r2 = 0, lr = 0;
    for (double k = std::ceil(low / 20.0); k * 20.0 < high; k *= 1.02) {
        const auto [l, r] = sidesAt(params, std::round(k) * 20.0);
        l2 += std::norm(l);
        r2 += std::norm(r);
        lr += (l * std::conj(r)).real();
    }
    return {lr / std::sqrt(l2 * r2), 10.0 * std::log10(l2 / r2)};
}

}  // namespace

TEST_CASE("the stereo spread keeps the sum of its sides, the lows in the middle, and is transparent at zero") {
    const auto in = note(110.0, 1.0);
    for (dsp::StageParams params : {dsp::StageParams{60.0f, 50.0f, 1200.0f}, dsp::StageParams{100.0f, -100.0f, 50.0f}, dsp::StageParams{0.0f, 0.0f, 1200.0f}}) {
        dsp::SpreadEffect fx;
        const auto out = runStereo(fx, in, params);
        float worst = 0.0f;
        for (size_t i = 0; i < in.size(); ++i) {
            worst = std::max(worst, std::fabs(0.5f * (out.first[i] + out.second[i]) - in[i]));
            if (params[0] == 0.0f) REQUIRE((out.first[i] == in[i] && out.second[i] == in[i]));
        }
        CHECK(worst < 1.0e-6f);
        CHECK((out.first == out.second) == (params[0] == 0.0f));
    }

    // At the settings of the recording it is set on: as alike as its two sides in each band, the right one brighter
    const dsp::StageParams live{60.0f, 75.0f, 1200.0f};
    const double wanted[] = {0.78, 0.75, 0.47, 0.47, 0.17};
    for (int b = 0; b < 5; ++b) {
        const auto [alike, tilt] = likeness(live, 200.0 * (1 << b), 400.0 * (1 << b));
        MESSAGE(200 * (1 << b) << " to " << 400 * (1 << b) << " Hz: likeness " << alike << " (recording " << wanted[b] << "), left against right " << tilt << " dB");
        CHECK(std::fabs(alike - wanted[b]) < 0.25);
        CHECK((b < 1 ? tilt > 0.5 : b > 1 ? tilt < -2.0 : true));
    }
    const auto [left, right] = likeness({60.0f, -75.0f, 1200.0f}, 1600.0, 3200.0);
    CHECK(right > 0.0);  // the tilt the other way round
    CHECK(left < 0.8);
    CHECK(likeness({60.0f, 0.0f, 1200.0f}, 80.0, 160.0).first > 0.95);
}

TEST_CASE("the stereo spread plays the same at any block size, takes knob changes without a click and does not allocate") {
    const auto in = note(196.0, 1.0);
    dsp::SpreadEffect a, b;
    CHECK(runStereo(a, in, {60.0f, 50.0f, 1200.0f}) == runStereo(b, in, {60.0f, 50.0f, 1200.0f}, 13));

    auto fx = dsp::makeStageEffect(dsp::StageType::Spread);
    fx->prepare(kRate, kBlock);
    const auto tone = sine(196.0, 2.0, 0.5);
    float last[2] = {}, worst = 0.0f, peak = 0.0f;
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= tone.size(); offset += kBlock) {
        float left[kBlock], right[kBlock];
        for (uint32_t i = 0; i < kBlock; ++i) left[i] = right[i] = tone[offset + i];
        float* chans[2] = {left, right};
        AudioBlock block{chans, 2, kBlock, offset};
        const bool one = (offset / 4800) % 2 == 0;
        fx->process(block, block, {one ? 100.0f : 0.0f, one ? 100.0f : -100.0f, one ? 50.0f : 2000.0f});
        for (int c = 0; c < 2; ++c) {
            for (uint32_t i = 0; i < kBlock; ++i) {
                worst = std::max(worst, std::fabs(chans[c][i] - last[c]));
                peak = std::max(peak, std::fabs(chans[c][i]));
                last[c] = chans[c][i];
            }
        }
    }
    CHECK(guard.allocations() == 0);
    MESSAGE("largest step " << worst << ", peak " << peak);
    CHECK(worst < 0.040f);  // the tone itself steps by 0.013 a sample, 0.036 at the 2.8 times a side can reach
    CHECK(peak < 1.41f);
}

namespace {

std::vector<float> centaur(const std::vector<float>& in, const dsp::StageParams& params, uint32_t blockSize = kBlock) {
    dsp::CentaurEffect fx;
    return runStereo(fx, in, params, blockSize).first;
}

// The gain knob that puts the Centaur's pot at `track` (0..1)
float centaurKnob(float track) {
    float a = 0.0f, b = 10.0f;
    for (int i = 0; i < 30; ++i) (dsp::CentaurEffect::gainTrack(0.5f * (a + b)) < track ? a : b) = 0.5f * (a + b);
    return track <= 0.0f ? 0.0f : b;
}

// Error of an effect against an ngspice run (input and output in volts, from reference.py in the same folder), in dB of the wanted output.
// `render` takes the input and gives the output, `scale` brings it to volts
template <typename Render>
double circuitErrorDb(const std::string& path, float voltsFullScale, double scale, Render render) {
    std::ifstream file(path, std::ios::binary);
    std::vector<float> in, wanted;
    for (float pair[2]; file.read(reinterpret_cast<char*>(pair), sizeof(pair));) {
        in.push_back(pair[0] / voltsFullScale);
        wanted.push_back(pair[1]);
    }
    REQUIRE(in.size() > 4000);
    const std::vector<float> out = render(in);
    // The half-bands delay by about 1.7 samples in the middle of the band: compared there, between two samples
    double best = 1e9, power = 0;
    for (double delay = 1.0; delay < 2.5; delay += 0.05) {
        const auto whole = static_cast<size_t>(delay);
        const double t = delay - static_cast<double>(whole);
        double error = 0;
        power = 0;
        for (size_t i = 8; i + 8 < in.size(); ++i) {
            const double a = out[i + whole - 1], b = out[i + whole], c = out[i + whole + 1], d = out[i + whole + 2];
            const double c1 = 0.5 * (c - a), c3 = 1.5 * (b - c) + 0.5 * (d - a), c2 = a - b + c1 - c3;
            const double y = (((c3 * t + c2) * t + c1) * t + b) * scale;
            error += (y - wanted[i]) * (y - wanted[i]);
            power += static_cast<double>(wanted[i]) * wanted[i];
        }
        best = std::min(best, error);
    }
    return 10 * std::log10(best / power);
}

// Strongest folded partial of a distorted tone, in dB of the tone
double aliasDb(const std::vector<float>& out, double hz) {
    double worst = 0;
    for (int k = 3; k < 60; k += 2) {
        double folded = std::fmod(hz * k, 48000.0);
        if (folded > 24000.0) folded = 48000.0 - folded;
        if (hz * k > 24000.0 && folded < 20000.0) worst = std::max(worst, tonePower(out, folded));
    }
    return 10 * std::log10(worst / tonePower(out, hz));
}

using DriveKind = dsp::ScreamerEffect::Kind;

std::vector<float> screamer(const std::vector<float>& in, const dsp::StageParams& params, uint32_t blockSize = kBlock, DriveKind kind = DriveKind::Screamer) {
    dsp::ScreamerEffect fx(kind);
    return runStereo(fx, in, params, blockSize).first;
}

}  // namespace

TEST_CASE("the Centaur follows a simulation of its whole circuit") {
    struct Run { const char* name; float gain, treble; };
    for (const Run& run : {Run{"pluck_g0.0_t0.5_a0.3", 0, 5}, Run{"pluck_g0.4_t0.5_a0.3", 4, 5}, Run{"pluck_g0.5_t1.0_a0.1", 5, 10}, Run{"pluck_g1.0_t0.5_a1.0", 10, 5}}) {
        const double error = circuitErrorDb(std::string(JAMZERO_CENTAUR_FIXTURE_DIR) + "/" + run.name + ".f32", dsp::CentaurEffect::kVoltsFullScale,
                                            dsp::CentaurEffect::kVoltsFullScale * 1.056,  // the output pot's divider undone
                                            [&](const std::vector<float>& in) { return centaur(in, {centaurKnob(run.gain * 0.1f), run.treble, 10.0f}); });
        MESSAGE(std::string(run.name) << ": error " << error << " dB");
        CHECK(error < -38.0);
    }
}

TEST_CASE("the Centaur's gain knob turns as the pedals measured") {
    using C = dsp::CentaurEffect;
    CHECK(C::gainTrack(0.0f) == 0.0f);
    CHECK(C::gainTrack(10.0f) == 1.0f);
    // Knob, then the track found on the KTR (mean of its six treble settings) or on the clone
    const float measured[][2] = {{2, 0.11f}, {4, 0.45f}, {6, 0.74f}, {8, 0.98f}, {3, 0.175f}, {5, 0.50f}, {6, 0.75f}, {9, 0.95f}};
    for (const auto& m : measured) CHECK(std::fabs(C::gainTrack(m[0]) - m[1]) < 0.08f);
    for (float knob = 0.1f; knob <= 10.0f; knob += 0.1f) REQUIRE(C::gainTrack(knob) >= C::gainTrack(knob - 0.1f));
}

TEST_CASE("the Centaur's op amp reaches one supply first: loud notes get a second harmonic, quiet ones do not") {
    const auto secondDb = [](double level) {
        const auto out = centaur(sine(800.0, 1.0, level), {10.0f, 4.0f, 2.0f});
        return 10 * std::log10(tonePower(out, 1600.0) / tonePower(out, 800.0));
    };
    const double loud = secondDb(0.058), quiet = secondDb(0.0145);  // the loudest and the quietest sweep the KTR was measured with
    MESSAGE("second harmonic: " << loud << " dB loud, " << quiet << " dB quiet");
    CHECK(loud == doctest::Approx(-26.0).epsilon(0.1));  // the KTR: -25
    CHECK(quiet < -45.0);
}

TEST_CASE("the Centaur keeps its aliases low at full gain") {
    // Partials sit at the multiples of the tone, everything else is folded. 0.05 is already loud for a guitar up there, 0.3 is the worst case
    const double hz = 2500.0 + 1.0 / 3.0;
    for (const auto& [level, limit] : {std::pair{0.05, -45.0}, std::pair{0.3, -35.0}}) {
        const auto out = centaur(sine(hz, 2.0, level), {10.0f, 5.0f, 2.0f});
        const double alias = aliasDb(out, hz);
        MESSAGE("level " << level << ": strongest alias " << alias << " dB");
        CHECK(alias < limit);
    }
}

TEST_CASE("the Centaur plays the same at any block size, glides its knobs, rests in silence and does not allocate") {
    const auto in = note(196.0, 0.5);
    const auto a = centaur(in, {7.0f, 6.0f, 3.0f}), b = centaur(in, {7.0f, 6.0f, 3.0f}, 13);
    for (size_t i = 0; i < in.size(); ++i) REQUIRE(a[i] == b[i]);
    for (float y : centaur(std::vector<float>(kRate / 10, 0.0f), {10.0f, 10.0f, 10.0f})) REQUIRE(y == 0.0f);

    dsp::CentaurEffect fx;
    fx.prepare(kRate, kBlock);
    const auto tone = sine(110.0, 2.0, 0.3);
    float last = 0.0f, worst = 0.0f, steady = 0.0f;
    for (float y : centaur(tone, {10.0f, 10.0f, 2.0f})) {
        steady = std::max(steady, std::fabs(y - last));
        last = y;
    }
    last = 0.0f;
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= tone.size(); offset += kBlock) {
        float block[kBlock];
        for (uint32_t i = 0; i < kBlock; ++i) block[i] = tone[offset + i];
        float* chans[1] = {block};
        AudioBlock io{chans, 1, kBlock, offset};
        const float knob = (offset / 4800) % 2 == 0 ? 10.0f : 0.0f;
        fx.process(io, io, {knob, knob, 2.0f});
        for (float y : block) {
            REQUIRE(std::isfinite(y));
            worst = std::max(worst, std::fabs(y - last));
            last = y;
        }
    }
    const auto allocations = guard.allocations();  // before the message, which allocates
    CHECK(allocations == 0);
    MESSAGE("largest step: " << steady << " steady, " << worst << " while the knobs jump");
    CHECK(worst < 1.5f * steady);
}

namespace {

// low, mid, high, volume (dB), mid frequency, low cut, high cut (Hz)
const dsp::StageParams kFlatEq = {0.0f, 0.0f, 0.0f, 0.0f, 800.0f, 20.0f, 20000.0f};

// Gain of the equalizer on a steady tone
double eqGainDb(double hz, const dsp::StageParams& params) {
    dsp::EqualizerEffect fx;
    const auto in = sine(hz, 1.0, 0.1);
    const auto out = runStereo(fx, in, params).first;
    return 20.0 * std::log10(rms(out, 0.5, 1.0) / rms(in, 0.5, 1.0));
}

}  // namespace

TEST_CASE("the equalizer's bands reach their gain where they stand and leave the rest alone") {
    dsp::StageParams low = kFlatEq, mid = kFlatEq, high = kFlatEq, cuts = kFlatEq;
    low[dsp::EqualizerEffect::kLow] = 12.0f;
    mid[dsp::EqualizerEffect::kMid] = -10.0f;
    mid[dsp::EqualizerEffect::kMidFreq] = 1000.0f;
    high[dsp::EqualizerEffect::kHigh] = 9.0f;
    cuts[dsp::EqualizerEffect::kLowCut] = 200.0f;
    cuts[dsp::EqualizerEffect::kHighCut] = 4000.0f;
    CHECK(eqGainDb(30.0, low) == doctest::Approx(12.0).epsilon(0.03));
    CHECK(eqGainDb(150.0, low) == doctest::Approx(6.0).epsilon(0.03));
    CHECK(std::fabs(eqGainDb(2000.0, low)) < 0.1);
    CHECK(eqGainDb(1000.0, mid) == doctest::Approx(-10.0).epsilon(0.01));
    CHECK(std::fabs(eqGainDb(60.0, mid)) < 0.2);
    CHECK(std::fabs(eqGainDb(12000.0, mid)) < 0.2);
    CHECK(eqGainDb(15000.0, high) == doctest::Approx(9.0).epsilon(0.03));
    CHECK(eqGainDb(3000.0, high) == doctest::Approx(4.5).epsilon(0.03));
    CHECK(std::fabs(eqGainDb(200.0, high)) < 0.1);
    CHECK(eqGainDb(200.0, cuts) == doctest::Approx(-3.0).epsilon(0.03));
    CHECK(eqGainDb(4000.0, cuts) == doctest::Approx(-3.0).epsilon(0.03));
    CHECK(eqGainDb(50.0, cuts) < -23.0);
    CHECK(std::fabs(eqGainDb(900.0, cuts)) < 0.1);
    dsp::StageParams loud = kFlatEq;
    loud[dsp::EqualizerEffect::kVolume] = 6.0f;
    CHECK(eqGainDb(440.0, loud) == doctest::Approx(6.0).epsilon(0.01));
}

TEST_CASE("a flat equalizer changes no sample, and it plays the same at any block size") {
    const auto in = note(196.0, 1.0);
    dsp::EqualizerEffect flat, a, b;
    const auto out = runStereo(flat, in, kFlatEq);
    const dsp::StageParams params = {6.0f, -8.0f, 5.0f, 3.0f, 700.0f, 80.0f, 6000.0f};
    const auto x = runStereo(a, in, params), y = runStereo(b, in, params, 13);
    for (size_t i = 0; i < in.size(); ++i) {
        REQUIRE(out.first[i] == in[i]);
        REQUIRE(out.second[i] == in[i]);
        REQUIRE(x.first[i] == y.first[i]);
    }
}

TEST_CASE("the equalizer takes knob changes without a click and does not allocate") {
    dsp::EqualizerEffect fx;
    fx.prepare(kRate, kBlock);
    const auto tone = sine(196.0, 3.0, 0.2);
    // A click is treble: what stays of the output above 6 kHz
    dsp::BiquadState s1, s2;
    const auto hp = dsp::designBiquad(dsp::FilterType::HighPass, kRate, 6000.0, 0.707, 0.0);
    float worst = 0.0f;
    const dsp::StageParams sets[] = {kFlatEq,
                                     {15.0f, -15.0f, 15.0f, 6.0f, 200.0f, 500.0f, 1000.0f},
                                     {-15.0f, 15.0f, -15.0f, 0.0f, 5000.0f, 20.0f, 20000.0f},
                                     {0.0f, 15.0f, 0.0f, -12.0f, 200.0f, 300.0f, 20000.0f}};
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= tone.size(); offset += kBlock) {
        float x[kBlock];
        std::copy(tone.begin() + static_cast<long>(offset), tone.begin() + static_cast<long>(offset + kBlock), x);
        float* chans[1] = {x};
        AudioBlock block{chans, 1, kBlock, offset};
        fx.process(block, block, sets[(offset / 9600) % 4]);
        for (float y : x) {
            const float h = dsp::processBiquad(hp, s2, dsp::processBiquad(hp, s1, y));
            if (offset > 4800) worst = std::max(worst, std::fabs(h));
        }
    }
    const size_t allocations = guard.allocations();
    MESSAGE("loudest treble while the knobs jump: " << 20.0 * std::log10(worst) << " dBFS");
    CHECK(allocations == 0);
    CHECK(worst < 0.001f);
}

TEST_CASE("an equalizer after a stereo effect keeps its two sides, and continues when the sound goes from mono to stereo") {
    dsp::StageSlot slot;
    slot.prepare(kRate, kBlock);
    auto fx = dsp::makeStageEffect(dsp::StageType::Equalizer);
    fx->prepare(kRate, kBlock);
    slot.install(std::move(fx));
    slot.setParams(dsp::StageType::Equalizer, {12.0f, 0.0f, 0.0f, 0.0f, 800.0f, 20.0f, 20000.0f});
    slot.setEnabled(true);
    const auto left = sine(40.0, 1.0, 0.1), right = sine(5000.0, 1.0, 0.1);
    std::vector<float> l(left.size()), r(left.size());
    float worst = 0.0f;
    for (size_t offset = 0; offset + kBlock <= left.size(); offset += kBlock) {
        const bool stereo = offset >= left.size() / 2;
        std::copy_n(left.begin() + static_cast<long>(offset), kBlock, l.begin() + static_cast<long>(offset));
        std::copy_n((stereo ? right : left).begin() + static_cast<long>(offset), kBlock, r.begin() + static_cast<long>(offset));
        float* chans[2] = {l.data() + offset, r.data() + offset};
        AudioBlock block{chans, 2, kBlock, 0};
        slot.setStereoInput(stereo);
        slot.process(ConstAudioBlock(block), block);
        CHECK(slot.stereoOutput() == stereo);
        if (!stereo) {
            for (size_t i = offset; i < offset + kBlock; ++i) REQUIRE(l[i] == r[i]);
        }
    }
    for (size_t i = left.size() / 4; i + 100 < left.size(); ++i) worst = std::max(worst, std::fabs(l[i + 1] - l[i]));
    CHECK(worst < 0.0025f);  // the left tone goes on: 0.1 at 40 Hz, 11.9 dB louder, steps by 0.0021
    CHECK(rms(l, 0.7, 0.95) / rms(left, 0.7, 0.95) == doctest::Approx(3.9).epsilon(0.05));
    CHECK(rms(r, 0.7, 0.95) / rms(right, 0.7, 0.95) == doctest::Approx(1.0).epsilon(0.02));
}

TEST_CASE("the Screamer and the Super Drive follow a simulation of their circuits") {
    struct Run { const char* name; float drive, tone; };
    for (const Run& run : {Run{"pluck_d0_t5_a0.3", 0, 5}, Run{"pluck_d4_t5_a0.1", 4, 5}, Run{"pluck_d6_t10_a0.3", 6, 10}, Run{"pluck_d10_t2_a1.0", 10, 2}}) {
        for (DriveKind kind : {DriveKind::Screamer, DriveKind::SuperDrive}) {
            const std::string name = (kind == DriveKind::Screamer ? "" : "super_") + std::string(run.name);
            // The reference turns the tone pot itself: the knob for it on the Screamer's S track (0.2 of the track)
            const float tone = kind == DriveKind::Screamer && run.tone == 2.0f ? 5.0f * std::pow(0.4f, 0.4f) : run.tone;
            const double error = circuitErrorDb(std::string(JAMZERO_SCREAMER_FIXTURE_DIR) + "/" + name + ".f32", dsp::ScreamerEffect::kVoltsFullScale,
                                                dsp::ScreamerEffect::kVoltsFullScale * (kind == DriveKind::Screamer ? 1.01 : 1.47),  // the level pot's divider undone
                                                [&](const std::vector<float>& in) { return screamer(in, {run.drive, tone, 10.0f}, kBlock, kind); });
            MESSAGE(name << ": error " << error << " dB");
            CHECK(error < -38.0);
        }
    }
}

TEST_CASE("the Screamer and the Super Drive have their mid hump and keep their aliases low at full drive") {
    for (DriveKind kind : {DriveKind::Screamer, DriveKind::SuperDrive}) {
        CAPTURE(static_cast<int>(kind));
        const auto gain = [kind](double hz, float tone) {
            const auto in = sine(hz, 0.5, 0.002);  // too soft to clip
            return 20 * std::log10(rms(screamer(in, {4.0f, tone, 10.0f}, kBlock, kind), 0.25, 0.5) / rms(in, 0.25, 0.5));
        };
        MESSAGE("soft gain at drive 4, tone 5: " << gain(80, 5) << " dB at 80 Hz, " << gain(720, 5) << " at 720, " << gain(5000, 5) << " at 5000; tone 0 and 10 at 5000: "
                                                 << gain(5000, 0) << ", " << gain(5000, 10));
        CHECK(gain(720, 5) > gain(80, 5) + 10);
        CHECK(gain(720, 5) > gain(5000, 5) + 5);
        CHECK(gain(5000, 10) > gain(5000, 0) + 15);

        const double hz = 2500.0 + 1.0 / 3.0;
        for (const auto& [level, limit] : {std::pair{0.05, -45.0}, std::pair{0.3, -35.0}}) {
            const double alias = aliasDb(screamer(sine(hz, 2.0, level), {10.0f, 5.0f, 5.0f}, kBlock, kind), hz);
            MESSAGE("level " << level << ": strongest alias " << alias << " dB");
            CHECK(alias < limit);
        }
        for (double level : {0.05, 0.1, 0.25}) {
            const auto in = note(196.0, 1.0);
            auto quiet = in;
            for (float& x : quiet) x *= static_cast<float>(level / 0.25);
            MESSAGE("default settings, a note at " << level << ": " << 20 * std::log10(rms(screamer(quiet, {4.0f, 5.0f, kind == DriveKind::Screamer ? 6.0f : 4.0f}, kBlock, kind), 0, 1) / rms(quiet, 0, 1)) << " dB");
        }
    }
}

TEST_CASE("the two overdrives play the same at any block size, glide their knobs, rest in silence and do not allocate") {
    for (DriveKind kind : {DriveKind::Screamer, DriveKind::SuperDrive}) {
        CAPTURE(static_cast<int>(kind));
        const auto in = note(196.0, 0.5);
        const auto a = screamer(in, {7.0f, 6.0f, 5.0f}, kBlock, kind), b = screamer(in, {7.0f, 6.0f, 5.0f}, 13, kind);
        for (size_t i = 0; i < in.size(); ++i) REQUIRE(a[i] == b[i]);
        for (float y : screamer(std::vector<float>(kRate / 10, 0.0f), {10.0f, 10.0f, 10.0f}, kBlock, kind)) REQUIRE(y == 0.0f);

        dsp::ScreamerEffect fx(kind);
        fx.prepare(kRate, kBlock);
        const auto tone = sine(110.0, 2.0, 0.3);
        float last = 0.0f, worst = 0.0f, steady = 0.0f;
        for (float y : screamer(tone, {10.0f, 10.0f, 5.0f}, kBlock, kind)) {
            steady = std::max(steady, std::fabs(y - last));
            last = y;
        }
        last = 0.0f;
        testkit::AllocGuard guard;
        for (size_t offset = 0; offset + kBlock <= tone.size(); offset += kBlock) {
            float block[kBlock];
            for (uint32_t i = 0; i < kBlock; ++i) block[i] = tone[offset + i];
            float* chans[1] = {block};
            AudioBlock io{chans, 1, kBlock, offset};
            const float knob = (offset / 4800) % 2 == 0 ? 10.0f : 0.0f;
            fx.process(io, io, {knob, knob, 5.0f});
            for (float y : block) {
                REQUIRE(std::isfinite(y));
                worst = std::max(worst, std::fabs(y - last));
                last = y;
            }
        }
        const auto allocations = guard.allocations();  // before the message, which allocates
        CHECK(allocations == 0);
        MESSAGE("largest step: " << steady << " steady, " << worst << " while the knobs jump");
        CHECK(worst < 1.5f * steady);

        // Full-scale noise and square waves stay bounded (the diodes' equation is solved in two steps)
        auto harsh = noiseOf(1.0, 1.0f);
        for (size_t i = harsh.size() / 2; i < harsh.size(); ++i) harsh[i] = (i / 7) % 2 == 0 ? 1.0f : -1.0f;
        for (float drive : {0.0f, 3.0f, 10.0f}) {
            for (float y : screamer(harsh, {drive, 10.0f, 10.0f}, kBlock, kind)) REQUIRE(std::fabs(y) < 8.0f);
        }
    }
}

TEST_CASE("the Super Drive adds the even harmonics its three diodes make, the Screamer does not") {
    const auto second = [](DriveKind kind) {
        const auto out = screamer(sine(440.0, 1.0, 0.1), {6.0f, 5.0f, 5.0f}, kBlock, kind);
        return 10 * std::log10(tonePower(out, 880.0) / tonePower(out, 440.0));
    };
    const double yellow = second(DriveKind::SuperDrive), green = second(DriveKind::Screamer);
    MESSAGE("second harmonic: " << yellow << " dB, against " << green);
    CHECK(yellow > -30.0);
    CHECK(green < -70.0);
}

namespace {

std::vector<float> bigFuzz(const std::vector<float>& in, const dsp::StageParams& params, uint32_t blockSize = kBlock) {
    dsp::BigFuzzEffect fx;
    return runStereo(fx, in, params, blockSize).first;
}

}  // namespace

TEST_CASE("the Big Fuzz follows a simulation of its whole circuit") {
    struct Run { const char* name; float sustain, tone; double limit; };
    // The last run has only treble left, which the half-bands delay by more than the rest: its levels are right, its shape is not compared as closely
    for (const Run& run : {Run{"pluck_s0.0_t0.5_a0.3", 0, 5, -45}, Run{"pluck_s0.5_t0.5_a0.1", 5, 5, -45}, Run{"pluck_s0.7_t0.2_a0.3", 7, 2, -45}, Run{"pluck_s1.0_t1.0_a0.3", 10, 10, -19}}) {
        const double error = circuitErrorDb(std::string(JAMZERO_BIG_FUZZ_FIXTURE_DIR) + "/" + run.name + ".f32", dsp::BigFuzzEffect::kVoltsFullScale,
                                            dsp::BigFuzzEffect::kVoltsFullScale, [&](const std::vector<float>& in) { return bigFuzz(in, {run.sustain, run.tone, 10.0f}); });
        MESSAGE(std::string(run.name) << ": error " << error << " dB");
        CHECK(error < run.limit);
    }
}

TEST_CASE("the Big Fuzz sustains a note, goes from dark to bright with Tone and keeps its aliases low") {
    // A note that decays by 26 dB comes out with a level that hardly moves
    const auto string = note(196.0, 3.0, 1.7);
    const auto out = bigFuzz(string, {8.0f, 5.0f, 4.0f});
    const double fallIn = 20 * std::log10(rms(string, 0.2, 0.4) / rms(string, 2.0, 2.2)), fallOut = 20 * std::log10(rms(out, 0.2, 0.4) / rms(out, 2.0, 2.2));
    MESSAGE("a note that falls by " << fallIn << " dB comes out falling by " << fallOut << " dB");
    CHECK(fallOut < 0.25 * fallIn);

    const auto gain = [](double hz, float tone) {
        const auto in = sine(hz, 0.5, 2.0e-5);  // too soft to clip
        return 20 * std::log10(rms(bigFuzz(in, {0.0f, tone, 10.0f}), 0.25, 0.5) / rms(in, 0.25, 0.5));
    };
    MESSAGE("soft gain at sustain 0, at 100, 800 and 3000 Hz: tone 0 " << gain(100, 0) << ", " << gain(800, 0) << ", " << gain(3000, 0) << " dB; tone 5 " << gain(100, 5) << ", "
                                                                       << gain(800, 5) << ", " << gain(3000, 5) << "; tone 10 " << gain(100, 10) << ", " << gain(800, 10) << ", " << gain(3000, 10));
    CHECK(gain(100, 0) > gain(100, 10) + 10);
    CHECK(gain(3000, 10) > gain(3000, 0) + 8);
    CHECK(gain(800, 5) < std::min(gain(800, 0), gain(800, 10)) - 3);  // the mids go down in the middle

    const double hz = 2500.0 + 1.0 / 3.0;
    for (double level : {0.05, 0.3}) {
        const double alias = aliasDb(bigFuzz(sine(hz, 2.0, level), {10.0f, 5.0f, 4.0f}), hz);
        MESSAGE("level " << level << ": strongest alias " << alias << " dB");
        CHECK(alias < -30.0);
    }
    for (double level : {0.05, 0.1, 0.25}) {
        auto quiet = note(196.0, 1.0);
        for (float& x : quiet) x *= static_cast<float>(level / 0.25);
        MESSAGE("default settings, a note at " << level << ": " << 20 * std::log10(rms(bigFuzz(quiet, {6.0f, 5.0f, 3.0f}), 0, 1) / rms(quiet, 0, 1)) << " dB");
    }
}

TEST_CASE("the Big Fuzz plays the same at any block size, glides its knobs, rests in silence and does not allocate") {
    const auto in = note(196.0, 0.5);
    const auto a = bigFuzz(in, {7.0f, 6.0f, 5.0f}), b = bigFuzz(in, {7.0f, 6.0f, 5.0f}, 13);
    for (size_t i = 0; i < in.size(); ++i) REQUIRE(a[i] == b[i]);
    for (float y : bigFuzz(std::vector<float>(kRate / 10, 0.0f), {10.0f, 10.0f, 10.0f})) REQUIRE(y == 0.0f);

    dsp::BigFuzzEffect fx;
    fx.prepare(kRate, kBlock);
    const auto tone = sine(110.0, 2.0, 0.3);
    float last = 0.0f, worst = 0.0f, steady = 0.0f;
    for (float y : bigFuzz(tone, {10.0f, 10.0f, 5.0f})) {
        steady = std::max(steady, std::fabs(y - last));
        last = y;
    }
    last = 0.0f;
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= tone.size(); offset += kBlock) {
        float block[kBlock];
        for (uint32_t i = 0; i < kBlock; ++i) block[i] = tone[offset + i];
        float* chans[1] = {block};
        AudioBlock io{chans, 1, kBlock, offset};
        const float knob = (offset / 4800) % 2 == 0 ? 10.0f : 0.0f;
        fx.process(io, io, {knob, knob, 5.0f});
        for (float y : block) {
            REQUIRE(std::isfinite(y));
            worst = std::max(worst, std::fabs(y - last));
            last = y;
        }
    }
    const auto allocations = guard.allocations();  // before the message, which allocates
    CHECK(allocations == 0);
    MESSAGE("largest step: " << steady << " steady, " << worst << " while the knobs jump");
    CHECK(worst < 1.5f * steady);

    // Full-scale noise and square waves, then silence: bounded, and back to rest
    auto harsh = noiseOf(2.0, 1.0f);
    for (size_t i = harsh.size() / 4; i < harsh.size() / 2; ++i) harsh[i] = (i / 7) % 2 == 0 ? 1.0f : -1.0f;
    std::fill(harsh.begin() + static_cast<long>(harsh.size() / 2), harsh.end(), 0.0f);
    for (float sustain : {0.0f, 5.0f, 10.0f}) {
        for (float t : {0.0f, 10.0f}) {
            const auto out = bigFuzz(harsh, {sustain, t, 10.0f});
            for (float y : out) REQUIRE(std::fabs(y) < 5.0f);
            CHECK(std::fabs(out.back()) < 0.01f);
        }
    }
}

namespace {

std::vector<float> roundFuzz(const std::vector<float>& in, dsp::StageParams params, uint32_t blockSize = kBlock, float bias = 5.0f) {
    dsp::RoundFuzzEffect fx;
    params[dsp::RoundFuzzEffect::kBias] = bias;
    return runStereo(fx, in, params, blockSize).first;
}

}  // namespace

TEST_CASE("the Round Fuzz follows a simulation of its whole circuit and the pickup") {
    struct Run { const char* name; float fuzz; double limit; };
    // At full fuzz the output is a square wave: the error is the place of its edges, a part of a sample
    for (const Run& run : {Run{"f0.0_a0.1", 0, -33}, Run{"f0.6_a0.05", 6, -33}, Run{"f1.0_a0.3", 10, -24}}) {
        for (float kind : {0.0f, 1.0f}) {
            const std::string name = std::string(kind > 0 ? "si_" : "ge_") + run.name;
            const double error = circuitErrorDb(std::string(JAMZERO_ROUND_FUZZ_FIXTURE_DIR) + "/" + name + ".f32", dsp::RoundFuzzEffect::kVoltsFullScale,
                                                dsp::RoundFuzzEffect::kVoltsFullScale, [&](const std::vector<float>& in) { return roundFuzz(in, {run.fuzz, 10.0f, kind}); });
            MESSAGE(name << ": error " << error << " dB");
            CHECK(error < run.limit);
        }
    }
}

TEST_CASE("the Round Fuzz's bias follows the circuit, and moves without a click or an allocation") {
    for (float kind : {0.0f, 1.0f}) {
        for (float bias : {0.0f, 10.0f}) {
            const std::string name = std::string(kind > 0 ? "si_b" : "ge_b") + (bias > 0 ? "10" : "0");
            // The bias takes 0.29 s from the middle to an end: it does during the silence
            const double error = circuitErrorDb(std::string(JAMZERO_ROUND_FUZZ_FIXTURE_DIR) + "/" + name + ".f32", dsp::RoundFuzzEffect::kVoltsFullScale,
                                                dsp::RoundFuzzEffect::kVoltsFullScale, [&](const std::vector<float>& in) {
                                                    std::vector<float> late(kRate / 2, 0.0f);
                                                    late.insert(late.end(), in.begin(), in.end());
                                                    const auto out = roundFuzz(late, {6.0f, 10.0f, kind}, kBlock, bias);
                                                    for (size_t i = 0; i < kRate / 2; ++i) REQUIRE(out[i] == 0.0f);
                                                    return std::vector<float>(out.begin() + kRate / 2, out.end());
                                                });
            MESSAGE(name << ": error " << error << " dB");
            CHECK(error < -33.0);
        }

        const auto tone = sine(110.0, 2.0, 0.05);
        const auto largest = [](const std::vector<float>& y) {
            float worst = 0.0f;
            for (size_t i = 1; i < y.size(); ++i) worst = std::max(worst, std::fabs(y[i] - y[i - 1]));
            return worst;
        };
        const float steady = std::max({largest(roundFuzz(tone, {6.0f, 10.0f, kind}, kBlock, 0.0f)), largest(roundFuzz(tone, {6.0f, 10.0f, kind})),
                                       largest(roundFuzz(tone, {6.0f, 10.0f, kind}, kBlock, 10.0f))});
        dsp::RoundFuzzEffect fx;
        fx.prepare(kRate, kBlock);
        std::vector<float> moved(tone);
        testkit::AllocGuard guard;
        for (size_t offset = 0; offset + kBlock <= moved.size(); offset += kBlock) {
            float* chans[1] = {moved.data() + offset};
            AudioBlock io{chans, 1, kBlock, offset};
            fx.process(io, io, {6.0f, 10.0f, kind, (offset / 25600) % 2 == 0 ? 10.0f : 0.0f});
        }
        const auto allocations = guard.allocations();
        CHECK(allocations == 0);
        MESSAGE("largest step: " << steady << " steady, " << largest(moved) << " while the bias jumps from one end to the other");
        CHECK(largest(moved) < 1.5f * steady);
    }
}

TEST_CASE("the Round Fuzz leaves a soft signal cleaner at a low fuzz, and keeps its aliases low") {
    for (float kind : {0.0f, 1.0f}) {
        const auto gain = [&](double level, float fuzz) {
            const auto in = sine(220.0, 0.5, level);
            return 20 * std::log10(rms(roundFuzz(in, {fuzz, 10.0f, kind}), 0.25, 0.5) / rms(in, 0.25, 0.5));
        };
        MESSAGE("transistors " << kind << ": gain of 220 Hz at 0.0001, 0.01 and 0.3: fuzz 0 " << gain(1e-4, 0) << ", " << gain(0.01, 0) << ", " << gain(0.3, 0) << " dB; fuzz 10 "
                               << gain(1e-4, 10) << ", " << gain(0.01, 10) << ", " << gain(0.3, 10));
        CHECK(gain(1e-4, 10) > gain(1e-4, 0) + 10);
        const double hz = 2500.0 + 1.0 / 3.0;
        for (double level : {0.05, 0.3}) {
            const double alias = aliasDb(roundFuzz(sine(hz, 2.0, level), {10.0f, 8.0f, kind}), hz);
            MESSAGE("level " << level << ": strongest alias " << alias << " dB");
            CHECK(alias < -25.0);
        }
        for (double level : {0.05, 0.1, 0.25}) {
            auto quiet = note(196.0, 1.0);
            for (float& x : quiet) x *= static_cast<float>(level / 0.25);
            MESSAGE("default settings, a note at " << level << ": " << 20 * std::log10(rms(roundFuzz(quiet, {8.0f, 5.0f, kind}), 0, 1) / rms(quiet, 0, 1)) << " dB");
        }
    }
}

TEST_CASE("the Round Fuzz plays the same at any block size, glides its knobs, rests in silence and does not allocate") {
    const auto in = note(196.0, 0.5);
    for (float kind : {0.0f, 1.0f}) {
        const auto a = roundFuzz(in, {7.0f, 6.0f, kind}), b = roundFuzz(in, {7.0f, 6.0f, kind}, 13);
        for (size_t i = 0; i < in.size(); ++i) REQUIRE(a[i] == b[i]);
        for (float y : roundFuzz(std::vector<float>(kRate / 10, 0.0f), {10.0f, 10.0f, kind})) REQUIRE(y == 0.0f);
    }

    dsp::RoundFuzzEffect fx;
    fx.prepare(kRate, kBlock);
    const auto tone = sine(110.0, 2.0, 0.3);
    float last = 0.0f, worst = 0.0f, steady = 0.0f;
    for (float kind : {0.0f, 1.0f}) {
        last = 0.0f;
        for (float y : roundFuzz(tone, {10.0f, 10.0f, kind})) {
            steady = std::max(steady, std::fabs(y - last));
            last = y;
        }
    }
    last = 0.0f;
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= tone.size(); offset += kBlock) {
        float block[kBlock];
        for (uint32_t i = 0; i < kBlock; ++i) block[i] = tone[offset + i];
        float* chans[1] = {block};
        AudioBlock io{chans, 1, kBlock, offset};
        fx.process(io, io, {(offset / 4800) % 2 == 0 ? 10.0f : 0.0f, 10.0f, (offset / 19200) % 2 == 0 ? 0.0f : 1.0f, 5.0f});
        for (float y : block) {
            REQUIRE(std::isfinite(y));
            worst = std::max(worst, std::fabs(y - last));
            last = y;
        }
    }
    const auto allocations = guard.allocations();  // before the message, which allocates
    CHECK(allocations == 0);
    MESSAGE("largest step: " << steady << " steady, " << worst << " while the fuzz and the transistors change");
    CHECK(worst < 1.5f * steady);

    // Full-scale noise and square waves, then silence: bounded, and back to rest
    auto harsh = noiseOf(3.0, 1.0f);
    for (size_t i = harsh.size() / 4; i < harsh.size() / 2; ++i) harsh[i] = (i / 7) % 2 == 0 ? 1.0f : -1.0f;
    std::fill(harsh.begin() + static_cast<long>(harsh.size() / 2), harsh.end(), 0.0f);
    for (float fuzz : {0.0f, 5.0f, 10.0f}) {
        for (float kind : {0.0f, 1.0f}) {
            const auto out = roundFuzz(harsh, {fuzz, 10.0f, kind});
            for (float y : out) REQUIRE(std::fabs(y) < 1.0f);
            CHECK(std::fabs(out.back()) < 0.01f);
        }
    }
}

namespace {

std::vector<float> boostTreble(const std::vector<float>& in, const dsp::StageParams& params, uint32_t blockSize = kBlock) {
    dsp::TrebleBoosterEffect fx;
    return runStereo(fx, in, params, blockSize).first;
}

}  // namespace

TEST_CASE("the treble booster follows a simulation of its whole circuit and the pickup") {
    struct Run { const char* name; float tone, bias; double limit; };
    // The silicon transistor pushed far is a square wave: the error is the place of its edges
    for (const Run& run : {Run{"soft", 5, 5, -50}, Run{"loud", 5, 5, -37}, Run{"full", 0, 5, -32}, Run{"b0", 5, 0, -40}, Run{"b10", 8, 10, -44}}) {
        for (float kind : {0.0f, 1.0f}) {
            const std::string name = std::string(kind > 0 ? "si_" : "ge_") + run.name;
            const double error = circuitErrorDb(std::string(JAMZERO_TREBLE_BOOSTER_FIXTURE_DIR) + "/" + name + ".f32", dsp::TrebleBoosterEffect::kVoltsFullScale,
                                                dsp::TrebleBoosterEffect::kVoltsFullScale * 0.99,  // the output's load on the pot, left out
                                                [&](const std::vector<float>& in) { return boostTreble(in, {10.0f, run.tone, 0.0f, kind, run.bias}); });
            MESSAGE(name << ": error " << error << " dB");
            CHECK(error < run.limit);
        }
    }
}

TEST_CASE("the treble booster boosts the treble, Tone lets the lows in, and its aliases stay low") {
    for (float kind : {0.0f, 1.0f}) {
        const auto gain = [&](double hz, float boost, float tone) {
            const auto in = sine(hz, 1.0, 0.001);
            return 10 * std::log10(tonePower(boostTreble(in, {boost, tone, 0.0f, kind, 5.0f}), hz) / tonePower(in, hz));
        };
        MESSAGE("transistor " << kind << ": gain at boost 10 of 100 Hz, 1 and 4 kHz: tone 0 " << gain(100, 10, 0) << ", " << gain(1000, 10, 0) << ", " << gain(4000, 10, 0) << " dB; tone 5 "
                              << gain(100, 10, 5) << ", " << gain(1000, 10, 5) << ", " << gain(4000, 10, 5) << "; tone 10 " << gain(100, 10, 10) << ", " << gain(1000, 10, 10)
                              << ", " << gain(4000, 10, 10) << "; default boost, 1 kHz " << gain(1000, 6, 5));
        CHECK(gain(1000, 10, 5) > gain(100, 10, 5) + 12);
        CHECK(gain(100, 10, 0) > gain(100, 10, 5) + 8);
        CHECK(gain(1000, 10, 5) - gain(1000, 5, 5) == doctest::Approx(15.9).epsilon(0.01));  // the pot's track
        const double hz = 2500.0 + 1.0 / 3.0;
        for (double level : {0.05, 0.3, 1.0}) {
            const auto out = boostTreble(sine(hz, 2.0, level), {10.0f, 5.0f, 0.0f, kind, 5.0f});
            const double alias = aliasDb(out, hz);
            MESSAGE("level " << level << ": strongest alias " << alias << " dB");
            CHECK(alias < -35.0);
        }
        for (double level : {0.05, 0.1, 0.25}) {
            auto quiet = note(196.0, 1.0);
            for (float& x : quiet) x *= static_cast<float>(level / 0.25);
            const auto out = boostTreble(quiet, {6.0f, 5.0f, 0.0f, kind, 5.0f});
            float peak = 0;
            for (float y : out) peak = std::max(peak, std::fabs(y));
            MESSAGE("default settings, a note at " << level << ": " << 20 * std::log10(rms(out, 0, 1) / rms(quiet, 0, 1)) << " dB, peak " << peak);
        }
    }
}

TEST_CASE("the treble booster plays the same at any block size, glides its knobs, rests in silence and does not allocate") {
    const auto in = note(196.0, 0.5);
    for (float kind : {0.0f, 1.0f}) {
        const auto a = boostTreble(in, {7.0f, 4.0f, 0.0f, kind, 6.0f}), b = boostTreble(in, {7.0f, 4.0f, 0.0f, kind, 6.0f}, 13);
        for (size_t i = 0; i < in.size(); ++i) REQUIRE(a[i] == b[i]);
        for (float y : boostTreble(std::vector<float>(kRate / 10, 0.0f), {10.0f, 0.0f, 0.0f, kind, 7.0f})) REQUIRE(y == 0.0f);
    }

    dsp::TrebleBoosterEffect fx;
    fx.prepare(kRate, kBlock);
    const auto tone = sine(196.0, 2.0, 0.05);
    const auto largest = [](const std::vector<float>& y) {
        float worst = 0.0f;
        for (size_t i = 1; i < y.size(); ++i) worst = std::max(worst, std::fabs(y[i] - y[i - 1]));
        return worst;
    };
    float steady = 0.0f;
    for (float kind : {0.0f, 1.0f}) {
        for (float bias : {0.0f, 5.0f, 10.0f}) steady = std::max(steady, largest(boostTreble(tone, {10.0f, 0.0f, 0.0f, kind, bias})));
    }
    std::vector<float> moved(tone);
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= moved.size(); offset += kBlock) {
        float* chans[1] = {moved.data() + offset};
        AudioBlock io{chans, 1, kBlock, offset};
        const auto phase = [&](size_t samples) { return (offset / samples) % 2 == 0; };
        fx.process(io, io, {phase(4800) ? 10.0f : 0.0f, phase(6400) ? 0.0f : 10.0f, 0.0f, phase(19200) ? 0.0f : 1.0f, phase(8000) ? 10.0f : 0.0f});
    }
    const auto allocations = guard.allocations();  // before the message, which allocates
    CHECK(allocations == 0);
    MESSAGE("largest step: " << steady << " steady, " << largest(moved) << " while every knob jumps");
    CHECK(largest(moved) < 1.5f * steady);

    // Full-scale noise and square waves, then silence: bounded, and back to rest
    auto harsh = noiseOf(3.0, 1.0f);
    for (size_t i = harsh.size() / 4; i < harsh.size() / 2; ++i) harsh[i] = (i / 7) % 2 == 0 ? 1.0f : -1.0f;
    std::fill(harsh.begin() + static_cast<long>(harsh.size() / 2), harsh.end(), 0.0f);
    for (float bias : {0.0f, 5.0f, 10.0f}) {
        for (float kind : {0.0f, 1.0f}) {
            const auto out = boostTreble(harsh, {10.0f, 0.0f, 0.0f, kind, bias});
            for (float y : out) REQUIRE(std::fabs(y) < 10.0f);
            CHECK(std::fabs(out.back()) < 0.01f);
        }
    }
}

// Largest sample around a time in milliseconds after an impulse()
static float peakAt(const std::vector<float>& x, double ms) {
    float most = 0.0f;
    const auto at = 64 + static_cast<size_t>(ms * 0.001 * kRate);
    for (size_t i = at > 24 ? at - 24 : 0; i < std::min(x.size(), at + 24); ++i) most = std::max(most, std::fabs(x[i]));
    return most;
}

TEST_CASE("a delay follows a note at a tempo, halved when the line cannot hold it") {
    CHECK(dsp::DelayEffect::noteMs(3, 120.0f) == doctest::Approx(500.0f));
    CHECK(dsp::DelayEffect::noteMs(5, 100.0f) == doctest::Approx(450.0f));
    CHECK(dsp::DelayEffect::noteMs(7, 120.0f) == doctest::Approx(166.667f));
    CHECK(dsp::DelayEffect::noteMs(1, 60.0f) == doctest::Approx(2000.0f));
    CHECK(dsp::DelayEffect::noteMs(1, 40.0f) == doctest::Approx(1500.0f));  // 3 s
    // The time knob (100 ms) does not count then
    const auto out = delayRun(Kind::Single, delayParams(Kind::Single, {100.0f, 0.0f, 100.0f}, {}, {5, 100}), impulse(kRate));
    CHECK(peakAt(out, 450) > 0.4f);
    CHECK(peakAt(out, 100) < 0.01f);
    const auto longest = delayRun(Kind::Single, delayParams(Kind::Single, {100.0f, 0.0f, 100.0f}, {}, {1, 60}), impulse(3 * kRate));
    CHECK(peakAt(longest, 2000) > 0.4f);
    const auto dual = delayRun(Kind::Dual, delayParams(Kind::Dual, {100.0f, 150.0f, 0.0f, 0.0f, 0.0f, 50.0f, 100.0f}, {}, {3, 120, 0, 5}), impulse(kRate));
    CHECK(peakAt(dual, 500) > 0.4f);
    CHECK(peakAt(dual, 375) > 0.4f);
}

TEST_CASE("the width of a delay puts its echoes on the sides in turn") {
    const auto play = [](Kind kind, std::initializer_list<float> specific, float width) {
        dsp::DelayEffect fx(kind);
        return runStereo(fx, impulse(kRate), delayParams(kind, specific, {}, {0, 120, width}));
    };
    // Single: left, right, left, each weaker than the last as in the middle
    const auto [left, right] = play(Kind::Single, {100.0f, 50.0f, 100.0f}, 100.0f);
    CHECK(peakAt(left, 100) > 0.5f);
    CHECK(peakAt(right, 100) < 1e-4f);
    CHECK(peakAt(right, 200) > 0.2f);
    CHECK(peakAt(left, 200) < 1e-4f);
    CHECK(peakAt(left, 300) > 0.1f);
    CHECK(peakAt(right, 300) < 1e-4f);
    const auto half = play(Kind::Single, {100.0f, 50.0f, 100.0f}, 50.0f);
    CHECK(peakAt(half.first, 100) > 2.5f * peakAt(half.second, 100));
    CHECK(peakAt(half.second, 100) > 0.1f);
    const auto dual = play(Kind::Dual, {100.0f, 150.0f, 0.0f, 0.0f, 0.0f, 50.0f, 100.0f}, 100.0f);
    CHECK(peakAt(dual.first, 100) > 0.5f);
    CHECK(peakAt(dual.second, 100) < 1e-4f);
    CHECK(peakAt(dual.second, 150) > 0.5f);
    const auto four = play(Kind::Rhythm, {400.0f, 75.0f, 50.0f, 25.0f, 100.0f, 100.0f, 100.0f, 100.0f, 0.0f, 100.0f}, 100.0f);
    for (int k = 0; k < 4; ++k) {
        CHECK(peakAt(k % 2 == 0 ? four.first : four.second, 100.0 * (k + 1)) > 0.5f);
        CHECK(peakAt(k % 2 == 0 ? four.second : four.first, 100.0 * (k + 1)) < 1e-4f);
    }
    // In the middle: the two sides are the same, and the same as on one channel
    for (Kind kind : {Kind::Single, Kind::TwoTap}) {
        const auto p = kind == Kind::Single ? delayParams(kind, {100.0f, 50.0f, 100.0f}) : delayParams(kind, {100.0f, 50.0f, 50.0f, 100.0f});
        dsp::DelayEffect fx(kind);
        const auto both = runStereo(fx, impulse(kRate), p);
        const auto one = delayRun(kind, p, impulse(kRate));
        for (size_t i = 0; i < one.size(); ++i) REQUIRE((both.first[i] == one[i] && both.second[i] == one[i]));
    }
}

TEST_CASE("a delay keeps the two sides of what comes in, and its width moves without a click") {
    dsp::DelayEffect fx(Kind::Single);
    fx.prepare(kRate, kBlock);
    const auto tone = sine(110.0, 4.0, 0.3);
    const double quietest = 2.0 * kPi * 110.0 / kRate * 0.3;
    float last[2] = {0, 0}, worst = 0.0f;
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= tone.size(); offset += kBlock) {
        float l[kBlock], r[kBlock];
        for (uint32_t i = 0; i < kBlock; ++i) {
            l[i] = tone[offset + i];
            r[i] = 0.5f * tone[offset + i];
        }
        float* chans[2] = {l, r};
        AudioBlock io{chans, 2, kBlock, offset};
        // Dry only at first, then echoes in the middle, on the sides, and back
        const bool dry = offset < kRate / 2;
        const float width = offset >= kRate && offset < 2 * kRate ? 100.0f : offset >= 2 * kRate && offset < 5 * kRate / 2 ? 50.0f : 0.0f;
        dsp::StageParams p{};
        p[dsp::DelayEffect::kSingleTempo] = 120.0f;
        p[dsp::DelayEffect::kSingleTime] = 100.0f;
        p[dsp::DelayEffect::kSingleFeedback] = 40.0f;
        p[dsp::DelayEffect::kSingleMix] = dry ? 0.0f : 50.0f;
        p[dsp::DelayEffect::kSingleWidth] = width;
        p[dsp::DelayEffect::kSingleCount + dsp::DelayEffect::kLowCut] = 20.0f;
        p[dsp::DelayEffect::kSingleCount + dsp::DelayEffect::kHighCut] = 20000.0f;
        fx.process(io, io, p);
        for (uint32_t i = 0; i < kBlock; ++i) {
            if (dry && (l[i] != tone[offset + i] || r[i] != 0.5f * tone[offset + i])) FAIL("the dry signal changed");
            worst = std::max({worst, std::fabs(l[i] - last[0]), std::fabs(r[i] - last[1])});
            last[0] = l[i];
            last[1] = r[i];
        }
    }
    const auto allocations = guard.allocations();
    CHECK(allocations == 0);
    MESSAGE("largest step while the width moves: " << worst << ", the tone's own " << quietest);
    CHECK(worst < 2.5 * quietest);
}

TEST_CASE("the Crystal delay plays the echo backwards and moves it by its interval at each repeat") {
    const auto crystal = [](float pitch, float feedback, const Common& character = {}) {
        Common c = character;
        c.reverse = 100.0f;
        return delayParams(Kind::Crystal, {300.0f, 100.0f, pitch, pitch, feedback, 100.0f}, c);
    };
    // A short note at 400 Hz: its first echoes an octave up, the next ones two, the next ones three
    const auto in = toneBurst(400.0, 0.1, 0.3, 4.0);
    const auto power = [](const std::vector<float>& x, double hz, double from, double to) {
        double re = 0, im = 0;
        for (auto i = static_cast<size_t>(from * kRate); i < static_cast<size_t>(to * kRate); ++i) {
            re += x[i] * std::cos(2 * kPi * hz * static_cast<double>(i) / kRate);
            im += x[i] * std::sin(2 * kPi * hz * static_cast<double>(i) / kRate);
        }
        return std::sqrt(re * re + im * im);
    };
    const auto once = wetOf(delayRun(Kind::Crystal, crystal(12.0f, 0.0f), in), in);
    // Over the whole echo, whose slices change phase: the energy near each octave
    const auto band = [&](const std::vector<float>& x, double hz) {
        double sum = 0;
        for (double f = hz * 0.97; f <= hz * 1.03; f += 1.0) sum += std::pow(power(x, f, 0.0, 2.5), 2);
        return 10 * std::log10(sum + 1e-12);
    };
    MESSAGE("one repeat: " << band(once, 400) << ", " << band(once, 800) << ", " << band(once, 1600) << " dB at one, two and four times the note");
    CHECK(band(once, 800) > band(once, 400) + 20);
    CHECK(band(once, 800) > band(once, 1600) + 20);
    const auto many = wetOf(delayRun(Kind::Crystal, crystal(12.0f, 70.0f), in), in);
    MESSAGE("feedback 70%: " << band(many, 400) << ", " << band(many, 800) << ", " << band(many, 1600) << ", " << band(many, 3200));
    CHECK(band(many, 1600) > band(once, 1600) + 15);
    CHECK(band(many, 3200) > band(once, 3200) + 15);
    const auto down = wetOf(delayRun(Kind::Crystal, crystal(-12.0f, 0.0f), in), in);
    CHECK(band(down, 200) > band(down, 400) + 20);

    // Backwards: a note that dies away comes back swelling, quiet before its loudest moment and cut after it (the same at any interval)
    std::vector<float> dying(2 * kRate, 0.0f);
    for (size_t i = 0; i < kRate / 5; ++i) {
        const double t = static_cast<double>(i) / kRate;
        dying[i] = static_cast<float>(0.5 * std::exp(-t / 0.04) * std::sin(2.0 * kPi * 500.0 * t));
    }
    for (float pitch : {0.0f, 7.0f}) {
        const auto back = wetOf(delayRun(Kind::Crystal, delayParams(Kind::Crystal, {200.0f, 100.0f, pitch, pitch, 0.0f, 100.0f}, [] { Common c; c.reverse = 100.0f; return c; }()), dying), dying);
        double loudest = 0.0, at = 0.0;
        for (double t = 0.05; t < 0.9; t += 0.001) {
            if (const double level = rms(back, t, t + 0.002); level > loudest) loudest = level, at = t;
        }
        MESSAGE("interval " << pitch << ": " << rms(back, at - 0.02, at - 0.005) << " before the loudest moment, " << rms(back, at + 0.007, at + 0.022) << " after");
        CHECK(rms(back, at - 0.02, at - 0.005) > 4.0 * rms(back, at + 0.007, at + 0.022));
    }

    // Without its crystal it is the TwoTap
    auto p = delayParams(Kind::Crystal, {200.0f, 50.0f, 12.0f, 7.0f, 40.0f, 60.0f});
    const auto plain = delayRun(Kind::Crystal, p, in), twoTap = delayRun(Kind::TwoTap, delayParams(Kind::TwoTap, {200.0f, 50.0f, 40.0f, 60.0f}), in);
    CHECK(plain == twoTap);

    // Loud noise, the most feedback, the longest note, held or not: bounded
    Common held;
    held.infinity = 1.0f;
    const auto noise = noiseOf(3.0, 0.5f);
    for (const Common& character : {Common{}, held}) {
        for (float pitch : {-24.0f, 0.0f, 7.0f, 24.0f}) {
            auto wild = crystal(pitch, 95.0f, character);
            wild[dsp::DelayEffect::kCrystalNote] = 1.0f;
            wild[dsp::DelayEffect::kCrystalTempo] = 60.0f;
            for (float y : delayRun(Kind::Crystal, wild, noise)) REQUIRE(std::fabs(y) < 20.0f);
        }
    }
}

namespace {

std::vector<float> remyDrive(const std::vector<float>& in, const dsp::StageParams& params, uint32_t blockSize = kBlock) {
    dsp::RemyDriveEffect fx;
    return runStereo(fx, in, params, blockSize).first;
}

}  // namespace

TEST_CASE("the Remy Drive follows a simulation of its circuit") {
    struct Run { const char* name; float distortion, filter; };
    for (const Run& run : {Run{"pluck_d0_f0_a0.3", 0, 0}, Run{"pluck_d3_f3_a0.05", 3, 3}, Run{"pluck_d6_f5_a0.3", 6, 5}, Run{"pluck_d10_f2_a0.3", 10, 2}, Run{"pluck_d10_f8_a1.0", 10, 8}}) {
        const double error = circuitErrorDb(std::string(JAMZERO_REMY_DRIVE_FIXTURE_DIR) + "/" + run.name + ".f32", dsp::RemyDriveEffect::kVoltsFullScale, dsp::RemyDriveEffect::kVoltsFullScale,
                                            [&](const std::vector<float>& in) { return remyDrive(in, {run.distortion, run.filter, 10.0f}); });
        MESSAGE(std::string(run.name) << ": error " << error << " dB");
        CHECK(error < -38.0);
    }
}

TEST_CASE("the Remy Drive's gain, filter, aliases and default level") {
    const auto gain = [](double hz, float distortion, float filter) {
        const auto in = sine(hz, 0.5, 0.0002);  // too soft to clip
        return 20 * std::log10(rms(remyDrive(in, {distortion, filter, 10.0f}), 0.25, 0.5) / rms(in, 0.25, 0.5));
    };
    MESSAGE("soft gain at distortion 5, filter 0: " << gain(100, 5, 0) << " dB at 100 Hz, " << gain(1000, 5, 0) << " at 1000, " << gain(5000, 5, 0) << " at 5000; filter 10 at 5000: " << gain(5000, 5, 10)
                                                    << "; distortion 10 at 1000 and 5000: " << gain(1000, 10, 0) << ", " << gain(5000, 10, 0));
    CHECK(gain(1000, 5, 0) > gain(100, 5, 0) + 5);
    CHECK(gain(5000, 5, 0) > gain(5000, 5, 10) + 15);
    CHECK(gain(5000, 10, 0) < gain(1000, 10, 0));  // the op amp has no treble left
    const double hz = 2500.0 + 1.0 / 3.0;
    for (double level : {0.05, 0.3}) {
        const double alias = aliasDb(remyDrive(sine(hz, 2.0, level), {10.0f, 0.0f, 5.0f}), hz);
        MESSAGE("level " << level << ": strongest alias " << alias << " dB");
        CHECK(alias < (level < 0.1 ? -38.0 : -33.0));
    }
    for (double level : {0.05, 0.1, 0.25}) {
        auto in = note(196.0, 1.0);
        for (float& x : in) x *= static_cast<float>(level / 0.25);
        MESSAGE("default settings, a note at " << level << ": " << 20 * std::log10(rms(remyDrive(in, {5.0f, 3.0f, 4.5f}), 0, 1) / rms(in, 0, 1)) << " dB");
    }
}

TEST_CASE("the Remy Drive plays the same at any block size, glides its knobs, rests in silence and does not allocate") {
    const auto in = note(196.0, 0.5);
    const auto a = remyDrive(in, {7.0f, 4.0f, 5.0f}), b = remyDrive(in, {7.0f, 4.0f, 5.0f}, 13);
    for (size_t i = 0; i < in.size(); ++i) REQUIRE(a[i] == b[i]);
    for (float y : remyDrive(std::vector<float>(kRate / 10, 0.0f), {10.0f, 0.0f, 10.0f})) REQUIRE(y == 0.0f);

    dsp::RemyDriveEffect fx;
    fx.prepare(kRate, kBlock);
    const auto tone = sine(110.0, 2.0, 0.3);
    float last = 0.0f, worst = 0.0f, steady = 0.0f;
    for (float y : remyDrive(tone, {10.0f, 0.0f, 5.0f})) {
        steady = std::max(steady, std::fabs(y - last));
        last = y;
    }
    last = 0.0f;
    testkit::AllocGuard guard;
    for (size_t offset = 0; offset + kBlock <= tone.size(); offset += kBlock) {
        float block[kBlock];
        std::copy_n(tone.begin() + static_cast<long>(offset), kBlock, block);
        float* chans[1] = {block};
        AudioBlock io{chans, 1, kBlock, offset};
        const float knob = (offset / 4800) % 2 == 0 ? 10.0f : 0.0f;
        fx.process(io, io, {knob, 10.0f - knob, 5.0f});
        for (float y : block) {
            REQUIRE(std::isfinite(y));
            worst = std::max(worst, std::fabs(y - last));
            last = y;
        }
    }
    const auto allocations = guard.allocations();  // before the message, which allocates
    CHECK(allocations == 0);
    MESSAGE("largest step: " << steady << " steady, " << worst << " while the knobs jump");
    CHECK(worst < 1.5f * steady);

    // Full-scale noise and square waves stay bounded
    auto harsh = noiseOf(1.0, 1.0f);
    for (size_t i = harsh.size() / 2; i < harsh.size(); ++i) harsh[i] = (i / 7) % 2 == 0 ? 1.0f : -1.0f;
    for (float distortion : {0.0f, 3.0f, 10.0f}) {
        for (float y : remyDrive(harsh, {distortion, 0.0f, 10.0f})) REQUIRE(std::fabs(y) < 1.5f);
    }
}

namespace {

std::vector<float> metal2(const std::vector<float>& in, const dsp::StageParams& params, uint32_t blockSize = kBlock) {
    dsp::Metal2Effect fx;
    return runStereo(fx, in, params, blockSize).first;
}

}  // namespace

TEST_CASE("the Metal 2 follows a simulation of its circuit") {
    struct Run { const char* name; dsp::StageParams knobs; double most; };
    for (const Run& run : {Run{"pluck_d0_l5_m5_f5_h5_a0.1", {0, 5, 5, 5, 5, 10}, -25}, Run{"pluck_d2_l5_m5_f5_h5_a0.1", {2, 5, 5, 5, 5, 10}, -25}, Run{"pluck_d3_l7_m3_f6_h6_a0.05", {3, 7, 3, 6, 6, 10}, -25},
                           Run{"pluck_d5_l4_m7_f3_h6_a0.3", {5, 4, 7, 3, 6, 10}, -20}, Run{"pluck_d8_l5_m5_f5_h5_a0.3", {8, 5, 5, 5, 5, 10}, -20}}) {
        const double error = circuitErrorDb(std::string(JAMZERO_METAL_2_FIXTURE_DIR) + "/" + run.name + ".f32", dsp::Metal2Effect::kVoltsFullScale, dsp::Metal2Effect::kVoltsFullScale,
                                            [&](const std::vector<float>& in) { return metal2(in, run.knobs); });
        MESSAGE(std::string(run.name) << ": error " << error << " dB");
        CHECK(error < run.most);
    }
}

TEST_CASE("the Metal 2's hump, controls, aliases and default level") {
    const auto gain = [](double hz, const dsp::StageParams& knobs) {
        const auto in = sine(hz, 0.5, 0.0002);  // too soft to clip
        return 20 * std::log10(rms(metal2(in, knobs), 0.25, 0.5) / rms(in, 0.25, 0.5));
    };
    const dsp::StageParams flat{2, 5, 5, 5, 5, 10};
    MESSAGE("soft gain at distortion 2: " << gain(105, flat) << " dB at 105 Hz, " << gain(800, flat) << " at 800, " << gain(2500, flat) << " at 2500, " << gain(4900, flat) << " at 4900");
    CHECK(gain(800, flat) > gain(200, flat) + 8);
    const auto turns = [&](int knob, double hz, float freq) {
        auto up = flat, down = flat;
        up[dsp::Metal2Effect::kMidFreq] = down[dsp::Metal2Effect::kMidFreq] = freq;
        up[static_cast<size_t>(knob)] = 10.0f;
        down[static_cast<size_t>(knob)] = 0.0f;
        MESSAGE("knob " << knob << " at " << hz << " Hz: " << gain(hz, up) - gain(hz, flat) << " and " << gain(hz, down) - gain(hz, flat) << " dB");
        return gain(hz, up) > gain(hz, flat) + 10 && gain(hz, down) < gain(hz, flat) - 10;
    };
    CHECK(turns(dsp::Metal2Effect::kLow, 105, 5));
    CHECK(turns(dsp::Metal2Effect::kHigh, 8000, 5));
    CHECK(turns(dsp::Metal2Effect::kMid, 240, 0));
    CHECK(turns(dsp::Metal2Effect::kMid, 4800, 10));
    const double hz = 2500.0 + 1.0 / 3.0;
    for (double level : {0.05, 0.3}) {
        const double alias = aliasDb(metal2(sine(hz, 2.0, level), {10, 5, 5, 5, 5, 5}), hz);
        MESSAGE("level " << level << ": strongest alias " << alias << " dB");
        CHECK(alias < -30.0);
    }
    for (double level : {0.05, 0.1, 0.25}) {
        auto in = note(196.0, 1.0);
        for (float& x : in) x *= static_cast<float>(level / 0.25);
        MESSAGE("default settings, a note at " << level << ": " << 20 * std::log10(rms(metal2(in, {5, 5, 5, 5, 5, 5}), 0, 1) / rms(in, 0, 1)) << " dB");
    }
}

TEST_CASE("the Metal 2 plays the same at any block size, glides its knobs, rests in silence and does not allocate") {
    const auto in = note(196.0, 0.5);
    const auto a = metal2(in, {7, 6, 3, 4, 7, 5}), b = metal2(in, {7, 6, 3, 4, 7, 5}, 13);
    for (size_t i = 0; i < in.size(); ++i) REQUIRE(a[i] == b[i]);
    for (float y : metal2(std::vector<float>(kRate / 10, 0.0f), {10, 10, 10, 10, 10, 10})) REQUIRE(y == 0.0f);

    // Every knob from one end to the other, then loud noise and square waves with everything up: bounded by the last op amp's supply
    dsp::Metal2Effect fx;
    fx.prepare(kRate, kBlock);
    auto harsh = noiseOf(2.0, 1.0f);
    for (size_t i = harsh.size() / 2; i < harsh.size(); ++i) harsh[i] = (i / 200) % 2 == 0 ? 1.0f : -1.0f;
    testkit::AllocGuard guard;
    float worst = 0.0f;
    for (size_t offset = 0; offset + kBlock <= harsh.size(); offset += kBlock) {
        float block[kBlock];
        std::copy_n(harsh.begin() + static_cast<long>(offset), kBlock, block);
        float* chans[1] = {block};
        AudioBlock io{chans, 1, kBlock, offset};
        const size_t turn = offset / 4800;
        dsp::StageParams knobs{};
        for (size_t k = 0; k < 5; ++k) knobs[k] = ((turn >> k) & 1) != 0 ? 10.0f : 0.0f;
        knobs[dsp::Metal2Effect::kLevel] = 10.0f;
        fx.process(io, io, knobs);
        for (float y : block) {
            REQUIRE(std::isfinite(y));
            worst = std::max(worst, std::fabs(y));
        }
    }
    const auto allocations = guard.allocations();  // before the message, which allocates
    CHECK(allocations == 0);
    MESSAGE("largest sample: " << worst);
    CHECK(worst < 6.0f);
}

namespace {

std::vector<float> morningDrive(const std::vector<float>& in, const dsp::StageParams& params, uint32_t blockSize = kBlock) {
    dsp::MorningDriveEffect fx;
    return runStereo(fx, in, params, blockSize).first;
}

}  // namespace

TEST_CASE("the Morning Drive follows a simulation of its circuit") {
    struct Run { const char* name; dsp::StageParams knobs; };
    for (const Run& run : {Run{"pluck_d2_t5_g0_c0_a0.1", {2, 5, 10, 0, 0}}, Run{"pluck_d5_t8_g0_c0_a0.1", {5, 8, 10, 0, 0}}, Run{"pluck_d5_t5_g0_c1_a0.3", {5, 5, 10, 0, 1}}, Run{"pluck_d8_t2_g0_c0_a0.3", {8, 2, 10, 0, 0}},
                           Run{"pluck_d10_t10_g0_c0_a0.5", {10, 10, 10, 0, 0}}, Run{"pluck_d3_t5_g1_c0_a0.05", {3, 5, 10, 1, 0}}, Run{"pluck_d9_t6_g1_c0_a0.3", {9, 6, 10, 1, 0}}}) {
        const double error = circuitErrorDb(std::string(JAMZERO_MORNING_DRIVE_FIXTURE_DIR) + "/" + run.name + ".f32", dsp::MorningDriveEffect::kVoltsFullScale, dsp::MorningDriveEffect::kVoltsFullScale,
                                            [&](const std::vector<float>& in) { return morningDrive(in, run.knobs); });
        MESSAGE(std::string(run.name) << ": error " << error << " dB");
        CHECK(error < -40.0);
    }
}

TEST_CASE("the Morning Drive's knobs, switches, aliases and default level") {
    const auto gain = [](double hz, const dsp::StageParams& knobs) {
        const auto in = sine(hz, 0.5, 0.0002);  // too soft to clip
        return 20 * std::log10(rms(morningDrive(in, knobs), 0.25, 0.5) / rms(in, 0.25, 0.5));
    };
    const dsp::StageParams plain{5, 5, 5, 0, 0};
    MESSAGE("soft gain at drive 0, 5 and 10, 800 Hz: " << gain(800, {0, 5, 5, 0, 0}) << ", " << gain(800, plain) << " and " << gain(800, {10, 5, 5, 0, 0}) << " dB");
    CHECK(gain(800, {10, 5, 5, 0, 0}) > gain(800, plain) + 10);
    CHECK(gain(800, plain) > gain(800, {0, 5, 5, 0, 0}) + 4);
    CHECK(gain(5000, {5, 10, 5, 0, 0}) - gain(400, {5, 10, 5, 0, 0}) > gain(5000, {5, 0, 5, 0, 0}) - gain(400, {5, 0, 5, 0, 0}) + 10);
    CHECK(gain(2000, {5, 5, 5, 1, 0}) - gain(2000, plain) == doctest::Approx(8.3).epsilon(0.03));  // as measured on the pedals
    CHECK(gain(5000, {5, 5, 5, 0, 1}) < gain(5000, plain) - 8);
    CHECK(std::fabs(gain(200, {5, 5, 5, 0, 1}) - gain(200, plain)) < 0.5);
    CHECK(rms(morningDrive(note(196.0, 0.2), {5, 5, 0, 0, 0}), 0, 0.2) == 0.0);  // the volume closes
    const double hz = 2500.0 + 1.0 / 3.0;
    for (float high : {0.0f, 1.0f}) {
        for (double level : {0.05, 0.3}) {
            const double alias = aliasDb(morningDrive(sine(hz, 2.0, level), {10, 5, 5, high, 0}), hz);
            MESSAGE("high gain " << high << ", level " << level << ": strongest alias " << alias << " dB");
            CHECK(alias < -30.0);
        }
    }
    for (double level : {0.05, 0.1, 0.25}) {
        auto in = note(196.0, 1.0);
        for (float& x : in) x *= static_cast<float>(level / 0.25);
        MESSAGE("default settings, a note at " << level << ": " << 20 * std::log10(rms(morningDrive(in, {4, 5, 3.3f, 0, 0}), 0, 1) / rms(in, 0, 1)) << " dB, high gain "
                                               << 20 * std::log10(rms(morningDrive(in, {4, 5, 3.3f, 1, 0}), 0, 1) / rms(in, 0, 1)));
    }
}

TEST_CASE("the Morning Drive plays the same at any block size, moves its knobs and switches, rests in silence and does not allocate") {
    const auto in = note(196.0, 0.5);
    const auto a = morningDrive(in, {7, 6, 5, 1, 1}), b = morningDrive(in, {7, 6, 5, 1, 1}, 13);
    for (size_t i = 0; i < in.size(); ++i) REQUIRE(a[i] == b[i]);
    for (float y : morningDrive(std::vector<float>(kRate / 10, 0.0f), {10, 10, 10, 1, 0})) REQUIRE(y == 0.0f);

    // A switch that moves under a low note makes no step larger than the note's own
    {
        dsp::MorningDriveEffect fx;
        fx.prepare(kRate, kBlock);
        const auto low = sine(110.0, 1.0, 0.05);
        float last = 0.0f, still = 0.0f, moving = 0.0f;
        for (size_t offset = 0; offset + kBlock <= low.size(); offset += kBlock) {
            float block[kBlock];
            std::copy_n(low.begin() + static_cast<long>(offset), kBlock, block);
            float* chans[1] = {block};
            AudioBlock io{chans, 1, kBlock, offset};
            const bool second = offset >= low.size() / 2;
            fx.process(io, io, {5, 5, 5, second && (offset / 4800) % 2 == 0 ? 1.0f : 0.0f, second && (offset / 9600) % 2 == 0 ? 1.0f : 0.0f});
            for (float y : block) {
                (second ? moving : still) = std::max(second ? moving : still, std::fabs(y - last));
                last = y;
            }
        }
        MESSAGE("largest step: " << still << " at rest, " << moving << " with the switches moving");
        CHECK(moving < 5.0f * still);
    }

    // Every control from one end to the other, then loud noise and square waves with everything up
    dsp::MorningDriveEffect fx;
    fx.prepare(kRate, kBlock);
    auto harsh = noiseOf(2.0, 1.0f);
    for (size_t i = harsh.size() / 2; i < harsh.size(); ++i) harsh[i] = (i / 200) % 2 == 0 ? 1.0f : -1.0f;
    testkit::AllocGuard guard;
    float worst = 0.0f;
    for (size_t offset = 0; offset + kBlock <= harsh.size(); offset += kBlock) {
        float block[kBlock];
        std::copy_n(harsh.begin() + static_cast<long>(offset), kBlock, block);
        float* chans[1] = {block};
        AudioBlock io{chans, 1, kBlock, offset};
        const size_t turn = offset / 4800;
        const auto end = [turn](int k) { return ((turn >> k) & 1) != 0 ? 10.0f : 0.0f; };
        fx.process(io, io, {end(0), end(1), 10.0f, end(2), end(3)});
        for (float y : block) {
            REQUIRE(std::isfinite(y));
            worst = std::max(worst, std::fabs(y));
        }
    }
    const auto allocations = guard.allocations();  // before the message, which allocates
    CHECK(allocations == 0);
    MESSAGE("largest sample: " << worst);
    CHECK(worst < 30.0f);
}

TEST_CASE("a sequencer follows the place in the song: its bars, its tempo, its jumps") {
    // Two bars of four steps at 10 steps a second: bar 1 starts at 0.5 s; the effect's own steps, at 0, come after
    dsp::SongMap song;
    song.stepsPerFrame = 10.0 / kRate;
    song.anchors = {{0.5 * kRate, 0.0}};
    song.steps = {-12, 0, 12, 0, 12, 12, 0, -12, dsp::SongMap::kOwnStep, dsp::SongMap::kOwnStep};
    song.highest = 12.0f;
    const float expected[12] = {-12, 0, 12, 0, 12, 12, 0, -12, 0, 0, 0, 0};

    const auto play = [&](dsp::StageEffect& fx, const dsp::StageParams& p, double firstFrame, double seconds) {
        const auto x = sine(261.63, seconds, 0.2);
        std::vector<float> out(x.size());
        for (size_t i = 0; i + kBlock <= x.size(); i += kBlock) {
            dsp::SongCue cue;
            cue.song = &song;
            cue.step = song.stepAt(firstFrame + static_cast<double>(i), cue.stepsPerFrame);
            fx.setSongCue(&cue);
            const float* in[1] = {x.data() + i};
            float* o[1] = {out.data() + i};
            AudioBlock block{o, 1, kBlock, i};
            fx.process(ConstAudioBlock{in, 1, kBlock, i}, block, p);
        }
        return out;
    };
    const auto check = [&](const std::vector<float>& out, double firstFrame) {
        int seen = 0;
        for (int k = 0; k < 12; ++k) {
            const double start = 0.5 + 0.1 * k - firstFrame / kRate;
            if (start < 0.05 || (start + 0.1) * kRate > static_cast<double>(out.size())) continue;
            std::vector<float> part(out.begin() + static_cast<std::ptrdiff_t>((start + 0.04) * kRate), out.begin() + static_cast<std::ptrdiff_t>((start + 0.1) * kRate));
            const auto level = [&](double hz) {
                double re = 0, im = 0;
                for (size_t i = 0; i < part.size(); ++i) {
                    re += part[i] * std::cos(2 * kPi * hz * static_cast<double>(i) / kRate);
                    im += part[i] * std::sin(2 * kPi * hz * static_cast<double>(i) / kRate);
                }
                return std::hypot(re, im);
            };
            const double low = level(130.81), same = level(261.63), high = level(523.25);
            CAPTURE(k);
            if (expected[k] > 0.0f) CHECK(high > 2.0 * std::max(low, same));
            if (expected[k] == 0.0f) CHECK(same > 2.0 * std::max(low, high));
            if (expected[k] < 0.0f) CHECK(low > 2.0 * std::max(same, high));
            ++seen;
        }
        return seen;
    };
    for (const double from : {0.0, 0.83 * kRate}) {  // from the start, then as after a jump
        CAPTURE(from);
        dsp::SynthSequencerEffect synth;
        synth.prepare(kRate, kBlock);
        CHECK(check(play(synth, synthSequencer(std::vector<float>(16, 0.0f), 0.0f), from, 1.75), from) >= 8);
        dsp::PitchSequencerEffect pitch;
        pitch.prepare(kRate, kBlock);
        dsp::StageParams p{};
        p[dsp::PitchSequencerEffect::kTempo] = 90.0f;
        p[dsp::PitchSequencerEffect::kSteps] = 16.0f;
        p[dsp::PitchSequencerEffect::kGlide] = 1.0f;
        p[dsp::PitchSequencerEffect::kMix] = 100.0f;
        CHECK(check(play(pitch, p, from, 1.75), from) >= 8);
    }
}

TEST_CASE("a song map follows the times of its bars, and its tempo outside them") {
    dsp::SongMap song;
    song.stepsPerFrame = 0.001;
    song.anchors = {{1000.0, 0.0}, {3000.0, 16.0}, {4000.0, 32.0}};
    double speed = 0.0;
    CHECK(song.stepAt(0.0, speed) == doctest::Approx(-1.0));
    CHECK(speed == doctest::Approx(0.001));
    CHECK(song.stepAt(2000.0, speed) == doctest::Approx(8.0));
    CHECK(speed == doctest::Approx(0.008));
    CHECK(song.stepAt(3500.0, speed) == doctest::Approx(24.0));
    CHECK(song.stepAt(5000.0, speed) == doctest::Approx(33.0));
    CHECK(speed == doctest::Approx(0.001));
}
