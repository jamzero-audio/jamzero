#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

#include "audionode/testkit/alloc_guard.hpp"
#include "audionode/testkit/wav.hpp"
#include "audionode/tuner/pitch_detector.hpp"
#include "audionode/tuner/tuner_engine.hpp"

using namespace audionode;
using namespace audionode::tuner;

namespace {

constexpr uint32_t kRate = 48000;
constexpr double kPi = 3.14159265358979323846;

// Plucked-string stand-in: harmonics with a decaying level, optional white noise; `weights` are the harmonic amplitudes
std::vector<float> pluck(double hz, double seconds, std::vector<double> weights, double decayPerSecond = 2.0, double noise = 0.0,
                         double peak = 0.3) {
    const size_t n = static_cast<size_t>(seconds * kRate);
    std::vector<float> out(n);
    std::mt19937 rng(7);
    std::normal_distribution<double> gauss(0.0, 1.0);
    double norm = 0.0;
    for (double w : weights) norm += w;
    for (size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / kRate;
        double v = 0.0;
        for (size_t h = 0; h < weights.size(); ++h) {
            const double f = hz * static_cast<double>(h + 1);
            if (f < kRate / 2.0) v += weights[h] * std::sin(2.0 * kPi * f * t + 0.3 * static_cast<double>(h));
        }
        out[i] = static_cast<float>(peak * (v / norm * std::exp(-decayPerSecond * t) + noise * gauss(rng)));
    }
    return out;
}

const std::vector<double> kGuitarHarmonics = {1.0, 0.8, 0.6, 0.45, 0.3, 0.2, 0.15, 0.1};
// The fundamental is weaker than the second harmonic, as on a low string through a bridge pickup
const std::vector<double> kWeakFundamental = {0.35, 1.0, 0.6, 0.4, 0.25, 0.15, 0.1, 0.05};

double centsBetween(double measured, double expected) { return 1200.0 * std::log2(measured / expected); }

// Frequencies reported once the buffers are full
std::vector<float> detect(const std::vector<float>& signal, size_t* analyses = nullptr, size_t* voiced = nullptr) {
    PitchDetector detector;
    REQUIRE(detector.prepare(PitchConfig{}));
    std::vector<float> found;
    size_t offset = 0;
    size_t total = 0;
    size_t used = 0;
    while (offset < signal.size()) {
        bool ready = false;
        offset += detector.push(signal.data() + offset, std::min<size_t>(signal.size() - offset, 64), ready);
        if (ready) {
            ++total;
            if (detector.result().voiced) {
                ++used;
                found.push_back(detector.result().frequencyHz);
            }
        }
    }
    if (analyses) *analyses = total;
    if (voiced) *voiced = used;
    return found;
}

float medianOf(std::vector<float> v) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0.0f : v[v.size() / 2];
}

}  // namespace

TEST_CASE("The detector reads every guitar and bass string within a cent") {
    const double strings[] = {41.20, 61.74, 82.41, 110.0, 146.83, 196.0, 246.94, 329.63, 659.26};
    const double detune[] = {-35.0, -6.0, 0.0, 4.0, 28.0};
    for (double base : strings) {
        for (double cents : detune) {
            const double hz = base * std::pow(2.0, cents / 1200.0);
            const auto freqs = detect(pluck(hz, 1.0, kGuitarHarmonics));
            INFO("string " << base << " Hz, detune " << cents << " cents");
            REQUIRE(freqs.size() > 10);
            CHECK(std::fabs(centsBetween(medianOf(freqs), hz)) < 1.0);
            // No analysis of a clean note is far off either
            for (float f : freqs) CHECK(std::fabs(centsBetween(f, hz)) < 3.0);
        }
    }
}

TEST_CASE("A weak fundamental is not mistaken for the octave above") {
    for (double hz : {82.41, 110.0, 146.83, 196.0}) {
        const auto freqs = detect(pluck(hz, 1.0, kWeakFundamental));
        INFO("string " << hz << " Hz");
        REQUIRE(freqs.size() > 10);
        CHECK(std::fabs(centsBetween(medianOf(freqs), hz)) < 2.0);
    }
}

TEST_CASE("Noise on the signal moves the reading by a few cents at most") {
    // Noise at 0.05 of the peak is about 15 dB below the signal, 0.15 about 6 dB
    for (double hz : {82.41, 196.0, 329.63}) {
        INFO("string " << hz << " Hz");
        auto freqs = detect(pluck(hz, 1.0, kGuitarHarmonics, 1.0, 0.05));
        REQUIRE(freqs.size() > 10);
        CHECK(std::fabs(centsBetween(medianOf(freqs), hz)) < 2.0);
        freqs = detect(pluck(hz, 1.0, kGuitarHarmonics, 1.0, 0.15));
        REQUIRE(freqs.size() > 10);
        CHECK(std::fabs(centsBetween(medianOf(freqs), hz)) < 6.0);
    }
}

TEST_CASE("Silence and noise are not a note") {
    size_t analyses = 0;
    size_t voiced = 0;
    detect(std::vector<float>(kRate, 0.0f), &analyses, &voiced);
    CHECK(analyses > 10);
    CHECK(voiced == 0);

    std::mt19937 rng(3);
    std::normal_distribution<float> gauss(0.0f, 0.1f);
    std::vector<float> noise(kRate * 2);
    for (float& v : noise) v = gauss(rng);
    detect(noise, &analyses, &voiced);
    CHECK(analyses > 20);
    CHECK(voiced * 10 < analyses);  // a broadband hiss may fool a few windows, never most of them
}

TEST_CASE("The detector rejects what it cannot analyse") {
    PitchDetector d;
    PitchConfig c;
    c.sampleRate = 4000;
    CHECK_FALSE(d.prepare(c));
    c = {};
    c.minHz = 500.0f;
    c.maxHz = 100.0f;
    CHECK_FALSE(d.prepare(c));
    c = {};
    c.minHz = 10.0f;  // two periods of 10 Hz do not fit the analysis window
    CHECK_FALSE(d.prepare(c));
    CHECK(d.prepare(PitchConfig{}));
}

TEST_CASE("The detector gives the same answer however the samples are chunked") {
    const auto signal = pluck(110.0, 0.8, kGuitarHarmonics);
    PitchDetector a;
    PitchDetector b;
    REQUIRE(a.prepare(PitchConfig{}));
    REQUIRE(b.prepare(PitchConfig{}));
    std::vector<float> fa;
    std::vector<float> fb;
    for (auto& [det, out, chunk] : {std::tuple<PitchDetector*, std::vector<float>*, size_t>{&a, &fa, 1}, {&b, &fb, 1000}}) {
        size_t offset = 0;
        while (offset < signal.size()) {
            bool ready = false;
            offset += det->push(signal.data() + offset, std::min(chunk, signal.size() - offset), ready);
            if (ready) out->push_back(det->result().frequencyHz);
        }
    }
    REQUIRE(fa.size() == fb.size());
    for (size_t i = 0; i < fa.size(); ++i) CHECK(fa[i] == fb[i]);
}

namespace {

// Feeds the engine like the audio thread and the service thread would, and returns the last reading
TunerReading listen(TunerEngine& engine, const std::vector<float>& signal, bool* changedOnce = nullptr) {
    TunerReading last;
    size_t block = 0;
    for (size_t pos = 0; pos + 64 <= signal.size(); pos += 64, ++block) {
        engine.push(signal.data() + pos, 64);
        if (block % 4 == 3) {  // the service thread runs every few blocks
            TunerReading r;
            if (engine.service(r)) {
                last = r;
                if (changedOnce) *changedOnce = true;
            }
        }
    }
    return last;
}

}  // namespace

TEST_CASE("The engine names the note and the detune") {
    TunerEngine engine;
    REQUIRE(engine.prepare(kRate));
    engine.setActive(true);

    // E2 exactly
    auto r = listen(engine, pluck(82.41, 1.0, kGuitarHarmonics));
    REQUIRE(r.voiced);
    CHECK(r.note == 4);
    CHECK(r.octave == 2);
    CHECK(std::fabs(r.cents) < 1.5f);
    CHECK(r.frequencyHz == doctest::Approx(82.41f).epsilon(0.002));

    // A string a quarter tone below, then above
    engine.setActive(true);
    r = listen(engine, pluck(110.0 * std::pow(2.0, -25.0 / 1200.0), 1.0, kGuitarHarmonics));
    REQUIRE(r.voiced);
    CHECK(r.note == 9);
    CHECK(r.octave == 2);
    CHECK(r.cents == doctest::Approx(-25.0f).epsilon(0.05));

    engine.setActive(true);
    r = listen(engine, pluck(329.63 * std::pow(2.0, 18.0 / 1200.0), 1.0, kGuitarHarmonics));
    REQUIRE(r.voiced);
    CHECK(r.note == 4);
    CHECK(r.octave == 4);
    CHECK(r.cents == doctest::Approx(18.0f).epsilon(0.07));
}

TEST_CASE("The reference pitch moves the notes") {
    TunerEngine engine;
    REQUIRE(engine.prepare(kRate, 432.0f));
    engine.setActive(true);
    const auto r = listen(engine, pluck(432.0, 1.0, kGuitarHarmonics));
    REQUIRE(r.voiced);
    CHECK(r.note == 9);
    CHECK(r.octave == 4);
    CHECK(std::fabs(r.cents) < 1.5f);
}

TEST_CASE("The engine does nothing until it is switched on and forgets between sessions") {
    TunerEngine engine;
    REQUIRE(engine.prepare(kRate));
    const auto signal = pluck(110.0, 1.0, kGuitarHarmonics);
    bool changed = false;
    listen(engine, signal, &changed);
    CHECK_FALSE(changed);  // off: nothing is analysed

    engine.setActive(true);
    auto r = listen(engine, signal);
    REQUIRE(r.voiced);

    engine.setActive(false);
    TunerReading out;
    engine.service(out);
    CHECK(engine.active() == false);
    changed = false;
    listen(engine, signal, &changed);
    CHECK_FALSE(changed);

    // A new session starts empty, even though the old reading was a note
    engine.setActive(true);
    engine.service(out);
    CHECK_FALSE(out.voiced);
}

TEST_CASE("A note stays on screen briefly after the string stops, then clears") {
    TunerEngine engine;
    REQUIRE(engine.prepare(kRate));
    engine.setActive(true);
    auto signal = pluck(146.83, 0.6, kGuitarHarmonics, 0.0);
    TunerReading r = listen(engine, signal);
    REQUIRE(r.voiced);

    // 0.2 s of silence keeps the note; 1 s clears it
    r = listen(engine, std::vector<float>(kRate / 5, 0.0f));
    TunerReading now;
    engine.service(now);
    CHECK(now.voiced);
    bool changed = false;
    listen(engine, std::vector<float>(kRate, 0.0f), &changed);
    engine.service(now);
    CHECK(changed);
    CHECK_FALSE(now.voiced);
}

TEST_CASE("The note does not flicker around the middle of two notes") {
    TunerEngine engine;
    REQUIRE(engine.prepare(kRate));
    engine.setActive(true);
    // A string drifting from 40 cents below A to 52 cents above and back: the note changes at most once each way
    std::vector<float> signal;
    const double centsPath[] = {-40, -45, -48, -49, -50, -51, -52, -50, -49, -50, -52};
    int noteChanges = 0;
    int lastNote = -1;
    for (double offset : centsPath) {
        const double hz = 110.0 * std::pow(2.0, offset / 1200.0);
        auto chunk = pluck(hz, 0.4, kGuitarHarmonics, 0.0);
        const auto r = listen(engine, chunk);
        if (r.voiced) {
            if (lastNote >= 0 && r.note != lastNote) ++noteChanges;
            lastNote = r.note;
        }
    }
    CHECK(noteChanges <= 1);
}

TEST_CASE("Pushing and servicing the engine never allocates") {
    TunerEngine engine;
    REQUIRE(engine.prepare(kRate));
    engine.setActive(true);
    const auto signal = pluck(196.0, 1.0, kGuitarHarmonics);
    testkit::AllocGuard guard;
    listen(engine, signal);
    CHECK(guard.allocations() == 0);
}

TEST_CASE("The service thread falling behind drops audio and recovers") {
    TunerEngine engine;
    REQUIRE(engine.prepare(kRate));
    engine.setActive(true);
    const auto signal = pluck(110.0, 1.5, kGuitarHarmonics, 0.0);
    // The audio thread runs 0.6 s ahead of the service thread: more than the ring holds
    for (size_t pos = 0; pos + 64 <= kRate * 6 / 10; pos += 64) engine.push(signal.data() + pos, 64);
    CHECK(engine.overruns() > 0);
    TunerReading r;
    engine.service(r);
    r = listen(engine, std::vector<float>(signal.begin() + kRate * 6 / 10, signal.end()));
    REQUIRE(r.voiced);
    CHECK(r.note == 9);
    CHECK(std::fabs(r.cents) < 2.0f);
}

TEST_CASE("The recorded DI pluck reads as E2") {
    testkit::WavData wav;
    REQUIRE(testkit::readWav(std::string(AUDIONODE_FIXTURE_DIR) + "/di_pluck.wav", wav));
    REQUIRE(wav.sampleRate == kRate);
    TunerEngine engine;
    REQUIRE(engine.prepare(kRate));
    engine.setActive(true);
    // The note fades before the file ends, so the readings are collected on the way
    const std::vector<float>& x = wav.channels[0];
    int voiced = 0;
    for (size_t pos = 0; pos + 64 <= x.size(); pos += 64) {
        engine.push(x.data() + pos, 64);
        TunerReading r;
        if (pos % 256 == 192 && engine.service(r) && r.voiced) {
            ++voiced;
            CHECK(r.note == 4);
            CHECK(r.octave == 2);
            CHECK(std::fabs(r.cents) < 5.0f);  // the fixture is tuned about 3 cents sharp
        }
    }
    CHECK(voiced > 0);
}
