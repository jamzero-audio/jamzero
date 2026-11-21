#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "audionode/guitar/guitar_chain.hpp"
#include "audionode/guitar/neural_model.hpp"
#include "audionode/testkit/alloc_guard.hpp"
#include "audionode/testkit/analysis.hpp"
#include "audionode/testkit/signals.hpp"
#include "fir_amp.hpp"
#include "fir_amp_design.hpp"
#include "guitar_fixtures.hpp"

using namespace audionode;
using namespace audionode::guitar;
using namespace audionode::testkit;
using audionode::testing::loadFixtureBytes;
using audionode::testing::loadFixtureText;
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
    auto m = loadNeuralModel(loadFixtureText("fir_amp_" + name + ".json"), &err, ActivationMode::Fast, NeuralEngine::Native, WaveNetPrecision::BuildDefault, rate);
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
    auto m = loadNeuralModel(doc.dump(), &err, ActivationMode::Fast, NeuralEngine::Native, WaveNetPrecision::BuildDefault, rate);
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
        CHECK(hashSignal(whole) == hashSignal(odd));
        CHECK(hashSignal(whole) == hashSignal(single));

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

    CHECK(rejection(crunchDocument(), 96000).find("44100 or 48000") != std::string::npos);

    std::string reason;
    CHECK(loadNeuralModel(loadFixtureText("fir_amp_crunch.json"), &reason, ActivationMode::Fast, NeuralEngine::RTNeural) == nullptr);
    CHECK(reason.find("native") != std::string::npos);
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
