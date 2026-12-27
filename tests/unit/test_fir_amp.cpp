#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "jamzero/guitar/guitar_chain.hpp"
#include "jamzero/guitar/neural_model.hpp"
#include "jamzero/testkit/alloc_guard.hpp"
#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/signals.hpp"
#include "fir_amp.hpp"
#include "fir_amp_design.hpp"
#include "guitar_fixtures.hpp"

using namespace jamzero;
using namespace jamzero::guitar;
using namespace jamzero::testkit;
using jamzero::testing::loadFixtureBytes;
using jamzero::testing::loadFixtureText;
using json = nlohmann::json;

namespace {

constexpr size_t kGoldenSamples = 16384;
constexpr uint32_t kGoldenRate = 44100;
constexpr double kPi = 3.14159265358979323846;
// The four synthetic profiles: between them every block of the engine runs (gate, both oversampling paths, compressor, pick, EQ on either side, cab parameters, no cab)
const char* const kCases[] = {"crunch", "lead", "clean", "direct"};

// Input and output of the reference model for one synthetic profile, at 44.1 kHz
struct Golden {
    Signal in, out;
};

Golden loadGolden(const std::string& name) {
    const auto bytes = loadFixtureBytes("golden_fir_amp_" + name + ".f32");
    REQUIRE(bytes.size() == 2 * kGoldenSamples * sizeof(float));
    Golden g;
    g.in.resize(kGoldenSamples);
    g.out.resize(kGoldenSamples);
    std::memcpy(g.in.data(), bytes.data(), kGoldenSamples * sizeof(float));
    std::memcpy(g.out.data(), bytes.data() + kGoldenSamples * sizeof(float), kGoldenSamples * sizeof(float));
    return g;
}

std::unique_ptr<NeuralModel> loadCase(const std::string& name, uint32_t rate) {
    std::string err;
    auto m = loadNeuralModel(loadFixtureText("fir_amp_" + name + ".json"), &err, WaveNetPrecision::BuildDefault, rate);
    REQUIRE_MESSAGE(m != nullptr, err);
    return m;
}

Signal run(NeuralModel& m, const Signal& in, size_t chunk) {
    Signal out(in.size());
    for (size_t pos = 0; pos < in.size(); pos += chunk) {
        const uint32_t n = static_cast<uint32_t>(std::min(chunk, in.size() - pos));
        m.process(in.data() + pos, out.data() + pos, n);
    }
    return out;
}

// Error-to-signal ratio in dB of `test` delayed by `lag` samples against `ref`
double errorDb(const Signal& ref, const Signal& test, size_t lag) {
    double e = 0.0, r = 0.0;
    for (size_t i = 0; i + lag < test.size(); ++i) {
        const double d = static_cast<double>(test[i + lag]) - ref[i];
        e += d * d;
        r += static_cast<double>(ref[i]) * ref[i];
    }
    return 10.0 * std::log10(std::max(e, 1e-300) / r);
}

json crunchDocument() { return json::parse(loadFixtureText("fir_amp_crunch.json")); }

// Error message when the document is rejected, empty when it loads
std::string rejection(const json& doc, uint32_t rate = 48000) {
    std::string err;
    auto m = loadNeuralModel(doc.dump(), &err, WaveNetPrecision::BuildDefault, rate);
    if (m) return "";
    CHECK_FALSE(err.empty());
    return err;
}

// Gain in dB of a FIR at one frequency
double gainDb(const std::vector<float>& taps, double hz, double rate) {
    std::complex<double> h = 0.0;
    for (size_t i = 0; i < taps.size(); ++i) h += static_cast<double>(taps[i]) * std::polar(1.0, -2.0 * kPi * hz * static_cast<double>(i) / rate);
    return 20.0 * std::log10(std::abs(h));
}

}  // namespace

TEST_CASE("FIR amp loads and describes itself") {
    for (uint32_t rate : {44100u, 48000u}) {
        auto m = loadCase("crunch", rate);
        const NeuralModelInfo info = m->info();
        CHECK(info.architecture == "fir_amp");
        CHECK(info.trainedSampleRate == rate);
        CHECK(info.name == "synthetic crunch");
        CHECK(info.engineCost.latencySamples == FirAmp::kLatencySamples);
        CHECK(info.engineCost.macsPerSample > 0);
        CHECK(estimateNeuralModelCost(info).macsPerSample == info.engineCost.macsPerSample);
    }
}

TEST_CASE("FIR amp output matches the reference model at 44.1 kHz") {
    // Measured: -70.5 to -71.5 dB (float32 against the double precision reference); the bound leaves room for another compiler's rounding
    for (const char* name : kCases) {
        CAPTURE(name);
        const Golden g = loadGolden(name);
        auto m = loadCase(name, kGoldenRate);
        const Signal out = run(*m, g.in, 64);
        CHECK(errorDb(g.out, out, FirAmp::kLatencySamples) < -60.0);
        CHECK(bestLag(g.out, out, 16) == FirAmp::kLatencySamples);
    }
}

TEST_CASE("FIR amp is block-size independent and resets") {
    for (const char* name : kCases) {
        CAPTURE(name);
        const Golden g = loadGolden(name);
        auto m = loadCase(name, 48000);
        const Signal whole = run(*m, g.in, g.in.size());
        m->reset();
        const Signal blocks = run(*m, g.in, 64);
        m->reset();
        const Signal odd = run(*m, g.in, 37);
        m->reset();
        const Signal single = run(*m, g.in, 1);
        CHECK(hashSignal(whole) == hashSignal(blocks));
        CHECK(hashSignal(odd) == hashSignal(single));
        // Whole blocks take the FFT, other sizes the direct filters: the same sound within rounding (measured:
        // -80 to -86 dB, the floor of two float32 runs of this amp, see the knobs below; -75 to -81 dB on
        // x86-64). The bound is the distance of the engine itself to the reference model, above
        CHECK(errorDb(single, blocks, 0) < -70.0);

        // From one to the other while it plays, in and out of step with the groups of four
        m->reset();
        Signal mixed(g.in.size());
        const size_t sizes[] = {64, 64, 4, 64, 64, 128, 37, 27, 64, 64, 64, 1, 63, 32, 64};
        for (size_t pos = 0, i = 0; pos < mixed.size(); ++i) {
            const size_t n = std::min(sizes[i % std::size(sizes)], mixed.size() - pos);
            m->process(g.in.data() + pos, mixed.data() + pos, static_cast<uint32_t>(n));
            pos += n;
        }
        CHECK(errorDb(single, mixed, 0) < -70.0);

        Signal inPlace = g.in;
        m->reset();
        m->process(inPlace.data(), inPlace.data(), static_cast<uint32_t>(inPlace.size()));
        CHECK(hashSignal(whole) == hashSignal(inPlace));
    }
}

TEST_CASE("FIR amp is silent on silence, finite when overdriven and non-linear") {
    for (const char* name : kCases) {
        CAPTURE(name);
        auto m = loadCase(name, 48000);
        const Signal quiet = run(*m, makeSilence(4800), 64);
        CHECK(peak(quiet) == 0.0);

        const Signal loud = run(*m, makeNoise(4.0, 9600, 7), 64);
        bool finite = true;
        for (float v : loud) finite = finite && std::isfinite(v);
        CHECK(finite);
        CHECK(peak(loud) < 100.0);
    }
    // A sine ten times louder must not come out ten times louder through the tube stage
    auto m = loadCase("lead", 48000);
    const Signal soft = run(*m, makeSine(220.0, 0.05, 48000, 24000), 64);
    m->reset();
    const Signal hard = run(*m, makeSine(220.0, 0.5, 48000, 24000), 64);
    CHECK(rms(hard, 12000) < 3.0 * rms(soft, 12000));
    CHECK(toneAmplitude(hard, 660.0, 48000, 12000) > 0.01 * toneAmplitude(hard, 220.0, 48000, 12000));
}

TEST_CASE("FIR amp at 48 kHz plays the same sound as at 44.1 kHz") {
    // A steady note: the level of every harmonic must be the same at both rates.
    // Measured: within 0.08 dB for the harmonics above -50 dB of the strongest (up to 4.4 kHz)
    for (const char* name : kCases) {
        CAPTURE(name);
        auto low = loadCase(name, 44100);
        auto high = loadCase(name, 48000);
        const Signal a = run(*low, makeSine(220.0, 0.1, 44100, 44100), 64);
        const Signal b = run(*high, makeSine(220.0, 0.1, 48000, 48000), 64);
        double strongest = 0.0;
        for (int h = 1; h <= 20; ++h) strongest = std::max(strongest, toneAmplitude(a, 220.0 * h, 44100, 22050));
        REQUIRE(strongest > 0.0);
        for (int h = 1; h <= 20; ++h) {
            const double la = toneAmplitude(a, 220.0 * h, 44100, 22050);  // half a second = 110 whole periods at both rates
            const double lb = toneAmplitude(b, 220.0 * h, 48000, 24000);
            if (la < strongest * std::pow(10.0, -50.0 / 20.0)) continue;
            CAPTURE(h);
            CHECK(std::fabs(20.0 * std::log10(lb / la)) < 0.25);
        }
    }
}

TEST_CASE("FIR design follows its target and keeps its response through the rate conversion") {
    // A smooth target: low cut, a resonance, a falling top
    firamp::Table target{};
    for (int k = 1; k < firamp::kBins; ++k) {
        const double f = k * static_cast<double>(firamp::kTableRate) / (2 * firamp::kBins);
        target[static_cast<size_t>(k)] = static_cast<float>(f / std::hypot(f, 120.0) * (1.0 + 1.0 / (1.0 + std::pow((f - 2000.0) / 600.0, 2.0))) / std::sqrt(1.0 + std::pow(f / 6000.0, 4.0)));
    }
    const std::vector<float> full = firamp::designFir(target, firamp::kPostTaps, firamp::kPostFirstCall);
    REQUIRE(full.size() == static_cast<size_t>(firamp::kPostTaps));
    const std::vector<float> taps = firamp::convertTaps(full, firamp::kPostTaps, 44100);
    const std::vector<float> converted = firamp::convertTaps(full, firamp::kPostTaps, 48000);
    CHECK(taps.size() == static_cast<size_t>(firamp::kPostTaps));
    CHECK(converted.size() > taps.size());

    // Measured from 170 Hz to 12 kHz: the design is within 0.01 dB of this target, the converted taps within 0.003 dB of the designed ones
    for (int k = 2; k < 140; ++k) {
        const double f = k * static_cast<double>(firamp::kTableRate) / (2 * firamp::kBins);
        CAPTURE(f);
        const double designed = gainDb(taps, f, 44100.0);
        CHECK(std::fabs(designed - 20.0 * std::log10(static_cast<double>(target[static_cast<size_t>(k)]))) < 0.1);
        CHECK(std::fabs(gainDb(converted, f, 48000.0) - designed) < 0.03);
    }
    // Nothing above the band of the tables comes out of the converted filter (measured: -76 dB at 23 kHz)
    CHECK(gainDb(converted, 23000.0, 48000.0) < -60.0);
}

TEST_CASE("FIR amp process never allocates") {
    for (const char* name : kCases) {
        auto m = loadCase(name, 48000);
        const Golden g = loadGolden(name);
        Signal out(64);
        AllocGuard guard;
        for (size_t pos = 0; pos + 64 <= g.in.size(); pos += 64) m->process(g.in.data() + pos, out.data(), 64);
        m->reset();
        CHECK(guard.allocations() == 0);
    }
}

// Index of a knob by its key
int knobIndex(const ModelControls& c, const std::string& key) {
    for (int i = 0; i < c.count(); ++i) {
        if (key == c.info(i).key) return i;
    }
    FAIL("no knob " << key);
    return 0;
}

// Sets one knob and leaves the others where they are
void turn(ModelControls& c, const std::string& key, float value) {
    std::vector<float> values(static_cast<size_t>(c.count()));
    for (int i = 0; i < c.count(); ++i) values[static_cast<size_t>(i)] = c.value(i);
    values[static_cast<size_t>(knobIndex(c, key))] = value;
    c.set(values.data(), c.count());
}

// A knob in display units and the same setting as the position a profile file holds
struct KnobCase {
    const char* key;
    float value;
    double position;
    const char* profile = "crunch";
};

// One of each kind: a gain, the EQ, the level in dB, stages that switch on and the three that redesign the output filter
const KnobCase kKnobCases[] = {
    {"gain", 8.0f, 0.8},           {"bass", 3.0f, 0.8},         {"presence", -2.0f, 0.3},      {"volume", -6.0f, 0.5 - 6.0 / 24.08},
    {"definition", 6.0f, 0.6},     {"clarity", 5.0f, 0.5},      {"power_sagging", 4.0f, 0.4},  {"pick", 3.0f, 0.8},
    {"compressor", 5.0f, 0.5},     {"tube_shape", 10.0f, 1.0},  {"tube_bias", 6.0f, 0.6},      {"direct_mix", 4.0f, 0.4},
    {"distorted_sense", -1.0f, 0.4}, {"noise_gate", 10.0f, 1.0}, {"cab_high_shift", 2.0f, 0.7},  {"cab_low_shift", -2.0f, 0.3},
    {"cab_character", 3.0f, 0.8},  {"clean_sense", 2.0f, 0.7, "clean"},  // the clean sensitivity does nothing to a driven sound
};

TEST_CASE("FIR amp has knobs in display units, networks have none") {
    auto m = loadCase("crunch", 48000);
    const std::shared_ptr<ModelControls> c = m->controls();
    REQUIRE(c != nullptr);
    CHECK(c->count() == 20);
    CHECK(std::string(c->info(0).key) == "gain");
    CHECK(c->value(knobIndex(*c, "gain")) == doctest::Approx(4.5));       // position 0.45 of 0..10
    CHECK(c->value(knobIndex(*c, "bass")) == doctest::Approx(0.0));       // noon of -5..5
    CHECK(c->value(knobIndex(*c, "volume")) == doctest::Approx(0.0));     // dB
    CHECK(c->value(knobIndex(*c, "tube_shape")) == doctest::Approx(3.28125));
    for (int i = 0; i < c->count(); ++i) {
        CAPTURE(c->info(i).key);
        CHECK(c->info(i).min < c->info(i).max);
        CHECK(c->info(i).step > 0.0f);
        CHECK(c->value(i) >= c->info(i).min);
        CHECK(c->value(i) <= c->info(i).max);
    }
    // Out-of-range and non-finite values: clamped and ignored
    turn(*c, "gain", 99.0f);
    CHECK(c->value(knobIndex(*c, "gain")) == 10.0f);
    turn(*c, "gain", std::nanf(""));
    CHECK(c->value(knobIndex(*c, "gain")) == 10.0f);

    std::string err;
    auto network = loadNeuralModel(loadFixtureText("nam_a2_lite.nam"), &err);
    REQUIRE_MESSAGE(network != nullptr, err);
    CHECK(network->controls() == nullptr);
}

TEST_CASE("A knob turned while playing ends up as the profile loaded with that setting") {
    // The input is played three times: the knob moves after the first pass and the third pass is compared with a model built
    // from a profile that holds the setting. Measured: identical samples for the EQ, the gate, DirectMix and the cab knobs,
    // -141 dB for Volume, -82 to -99 dB for the others. That floor is not the knob: two models with the same settings and
    // different pasts stay 85 dB apart (float32 one-poles near DC keep a rounding-sized difference, the curve's drive amplifies it)
    for (const KnobCase& k : kKnobCases) {
        CAPTURE(std::string(k.key));
        const Golden g = loadGolden(k.profile);
        auto live = loadCase(k.profile, 48000);
        const std::shared_ptr<ModelControls> c = live->controls();
        run(*live, g.in, 64);
        turn(*c, k.key, k.value);
        run(*live, g.in, 64);
        const Signal turned = run(*live, g.in, 64);

        json doc = json::parse(loadFixtureText(std::string("fir_amp_") + k.profile + ".json"));
        doc["knobs"][k.key] = k.position;
        std::string err;
        auto fresh = loadNeuralModel(doc.dump(), &err, WaveNetPrecision::BuildDefault, 48000);
        REQUIRE_MESSAGE(fresh != nullptr, err);
        run(*fresh, g.in, 64);
        run(*fresh, g.in, 64);
        const Signal loaded = run(*fresh, g.in, 64);
        CHECK(errorDb(loaded, turned, 0) < -75.0);

        // And it is not the sound of before (measured: -1 to -30 dB)
        auto before = loadCase(k.profile, 48000);
        run(*before, g.in, 64);
        run(*before, g.in, 64);
        const Signal untouched = run(*before, g.in, 64);
        CHECK(errorDb(untouched, turned, 0) > -40.0);
        c->reclaim();
    }
}

TEST_CASE("Turning a knob back restores the sound, and setting the same values does nothing") {
    const Golden g = loadGolden("lead");
    auto m = loadCase("lead", 48000);
    const std::shared_ptr<ModelControls> c = m->controls();
    const float gain = c->value(knobIndex(*c, "gain")), character = c->value(knobIndex(*c, "cab_character"));
    run(*m, g.in, 64);
    run(*m, g.in, 64);
    const Signal original = run(*m, g.in, 64);

    turn(*c, "gain", 2.0f);
    turn(*c, "cab_character", -4.0f);
    run(*m, g.in, 64);
    turn(*c, "gain", gain);
    turn(*c, "cab_character", character);
    run(*m, g.in, 64);
    CHECK(errorDb(original, run(*m, g.in, 64), 0) < -75.0);  // measured: identical samples

    // Unchanged values queue nothing: the next block is bit-identical to an undisturbed run
    auto quiet = loadCase("lead", 48000);
    auto disturbed = loadCase("lead", 48000);
    const std::shared_ptr<ModelControls> dc = disturbed->controls();
    turn(*dc, "gain", dc->value(knobIndex(*dc, "gain")));
    CHECK(hashSignal(run(*quiet, g.in, 64)) == hashSignal(run(*disturbed, g.in, 64)));
}

TEST_CASE("Knob changes made while the audio does not run are not lost") {
    const Golden g = loadGolden("crunch");
    auto m = loadCase("crunch", 48000);
    const std::shared_ptr<ModelControls> c = m->controls();
    // More changes than the queue holds, with no audio block in between
    for (int i = 0; i <= 40; ++i) turn(*c, "gain", 1.0f + 0.2f * static_cast<float>(i));
    run(*m, g.in, 64);
    c->reclaim();  // what could not be queued goes now
    run(*m, g.in, 64);
    const Signal late = run(*m, g.in, 64);

    json doc = crunchDocument();
    doc["knobs"]["gain"] = 0.9;
    std::string err;
    auto fresh = loadNeuralModel(doc.dump(), &err, WaveNetPrecision::BuildDefault, 48000);
    REQUIRE_MESSAGE(fresh != nullptr, err);
    run(*fresh, g.in, 64);
    run(*fresh, g.in, 64);
    CHECK(errorDb(run(*fresh, g.in, 64), late, 0) < -75.0);  // measured: -82.8 dB (float32 rounding, as above)
}

TEST_CASE("Knobs set before the first sample are the sound from the first sample") {
    // A preset sets its knobs on a model that has not played yet: no glide from the profile's own values. Measured: -139 dB (-20 dB with a glide)
    const Golden g = loadGolden("crunch");
    auto early = loadCase("crunch", 48000);
    const std::shared_ptr<ModelControls> controls = early->controls();
    turn(*controls, "gain", 8.0f);
    turn(*controls, "volume", -9.0f);
    turn(*controls, "direct_mix", 4.0f);
    json doc = crunchDocument();
    doc["knobs"]["gain"] = 0.8;
    doc["knobs"]["volume"] = 0.5 - 9.0 / 24.08;
    doc["knobs"]["direct_mix"] = 0.4;
    std::string error;
    auto loaded = loadNeuralModel(doc.dump(), &error, WaveNetPrecision::BuildDefault, 48000);
    REQUIRE_MESSAGE(loaded, error);
    const Signal a = run(*early, g.in, 64), b = run(*loaded, g.in, 64);
    CHECK(errorDb(b, a, 0) < -120.0);

    // The same after a reset
    turn(*controls, "volume", 0.0f);
    run(*early, g.in, 64);
    early->reset();
    turn(*controls, "volume", -9.0f);
    loaded->reset();
    CHECK(errorDb(run(*loaded, g.in, 64), run(*early, g.in, 64), 0) < -120.0);
}

TEST_CASE("A turned knob glides: the level does not jump") {
    // A steady note, the Volume knob dropped by 12 dB at a crest of the wave: without the glide the output would jump by
    // three quarters of the crest (3.6 times the largest step of the wave). Measured: the largest sample-to-sample step
    // after the change is 0.80 of the largest one before
    const Signal in = makeSine(220.0, 0.1, 48000, 48000);
    auto probe = loadCase("crunch", 48000);
    const Signal steady = run(*probe, in, 64);
    size_t crest = 24000;
    for (size_t i = 24000; i < 24218; ++i) {
        if (std::fabs(steady[i]) > std::fabs(steady[crest])) crest = i;
    }
    double usual = 0.0;
    for (size_t i = 12001; i < 24000; ++i) usual = std::max(usual, static_cast<double>(std::fabs(steady[i] - steady[i - 1])));
    REQUIRE(0.75 * std::fabs(steady[crest]) > 3.0 * usual);

    auto m = loadCase("crunch", 48000);
    const std::shared_ptr<ModelControls> c = m->controls();
    Signal out(in.size());
    m->process(in.data(), out.data(), static_cast<uint32_t>(crest));
    turn(*c, "volume", -12.0f);
    m->process(in.data() + crest, out.data() + crest, static_cast<uint32_t>(in.size() - crest));
    double after = 0.0;
    for (size_t i = crest; i < crest + 4800; ++i) after = std::max(after, static_cast<double>(std::fabs(out[i] - out[i - 1])));
    CHECK(after < 1.1 * usual);
    // The new level is reached: a quarter of the old one (12 dB), within 10 ms plus the filter memory
    CHECK(rms(out, 36000) == doctest::Approx(rms(steady, 36000) * std::pow(10.0, -12.0 / 20.0)).epsilon(0.01));
}

TEST_CASE("Taking a knob change allocates nothing on the audio thread") {
    const Golden g = loadGolden("crunch");
    for (const char* key : {"gain", "clarity", "noise_gate", "cab_character"}) {
        CAPTURE(key);
        auto m = loadCase("crunch", 48000);
        const std::shared_ptr<ModelControls> c = m->controls();
        Signal out(64);
        m->process(g.in.data(), out.data(), 64);
        turn(*c, key, 7.0f);  // the control thread computes and allocates here
        {
            AllocGuard guard;
            for (size_t pos = 64; pos + 64 <= g.in.size(); pos += 64) m->process(g.in.data() + pos, out.data(), 64);
            CHECK(guard.allocations() == 0);
        }
        c->reclaim();
    }
}

TEST_CASE("FIR amp profiles outside the format are rejected with a reason") {
    CHECK(rejection(crunchDocument()).empty());

    json doc = crunchDocument();
    doc["version"] = 2;
    CHECK(rejection(doc).find("version") != std::string::npos);

    doc = crunchDocument();
    doc["amp_input"].get_ref<json::array_t&>().pop_back();
    CHECK(rejection(doc).find("amp_input") != std::string::npos);

    doc = crunchDocument();
    doc["amp_output"][10] = -0.5;
    CHECK(rejection(doc).find("amp_output") != std::string::npos);

    doc = crunchDocument();
    doc["cab"][3] = "loud";
    CHECK(rejection(doc).find("cab") != std::string::npos);

    doc = crunchDocument();
    doc["knobs"]["gain"] = 1.5;
    CHECK(rejection(doc).find("gain") != std::string::npos);

    doc = crunchDocument();
    doc["knobs"].erase("pick");
    CHECK(rejection(doc).find("pick") != std::string::npos);

    doc = crunchDocument();
    doc["knobs"]["reverb"] = 0.5;
    CHECK(rejection(doc).find("reverb") != std::string::npos);

    doc = crunchDocument();
    doc["extra"] = 1;
    CHECK(rejection(doc).find("extra") != std::string::npos);

    doc = crunchDocument();
    doc["level_db"] = 200.0;
    CHECK(rejection(doc).find("level_db") != std::string::npos);

    doc = crunchDocument();
    doc["eq_before_amp"] = 1;
    CHECK(rejection(doc).find("eq_before_amp") != std::string::npos);

    doc = crunchDocument();
    doc["low_cut_hz"] = 10.0;
    CHECK(rejection(doc).find("low_cut_hz") != std::string::npos);

    doc = crunchDocument();
    doc["low_cut_hz"] = 110.0;
    doc["low_cut_q"] = 9.0;
    CHECK(rejection(doc).find("low_cut_q") != std::string::npos);

    doc = crunchDocument();
    doc["low_cut_q"] = 1.0;
    CHECK(rejection(doc).find("low_cut_hz") != std::string::npos);

    CHECK(rejection(crunchDocument(), 96000).find("44100 or 48000") != std::string::npos);
}

TEST_CASE("The low cut of a profile is a second-order high-pass on what the amp gives") {
    const Signal in = loadGolden("crunch").in;
    for (const uint32_t rate : {44100u, 48000u}) {
        json doc = crunchDocument();
        std::string err;
        auto plain = loadNeuralModel(doc.dump(), &err, WaveNetPrecision::BuildDefault, rate);
        doc["low_cut_hz"] = 119.0;
        doc["low_cut_q"] = 1.2;
        auto cut = loadNeuralModel(doc.dump(), &err, WaveNetPrecision::BuildDefault, rate);
        REQUIRE_MESSAGE((plain && cut), err);
        Signal want = run(*plain, in, 64);
        const Signal got = run(*cut, in, 64);
        // The same high-pass in double precision, after the amp instead of inside it
        const double k = std::tan(kPi * 119.0 / rate), n = 1.0 + k / 1.2 + k * k;
        double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
        for (float& v : want) {
            const double x = v, y = (x - 2.0 * x1 + x2 - 2.0 * (k * k - 1.0) * y1 - (1.0 - k / 1.2 + k * k) * y2) / n;
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
            v = static_cast<float>(y);
        }
        CHECK(errorDb(want, got, 0) < -70.0);
    }
}

TEST_CASE("A FIR amp is installed at the rate it was built for and runs in the guitar chain") {
    GuitarChain chain;
    chain.prepare(48000, 64);
    std::string err;
    REQUIRE_MESSAGE(chain.installModel(loadCase("crunch", 48000), &err), err);

    GuitarChain wrong;
    wrong.prepare(48000, 64);
    CHECK_FALSE(wrong.installModel(loadCase("crunch", 44100), &err));
    CHECK(err.find("sample rate") != std::string::npos);
}
