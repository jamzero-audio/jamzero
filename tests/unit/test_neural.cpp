#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>
#include <string>

#include "jamzero/guitar/neural_amp.hpp"
#include "jamzero/guitar/neural_model.hpp"
#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/signals.hpp"
#include "guitar_fixtures.hpp"
#include "test_helpers.hpp"

using namespace jamzero;
using namespace jamzero::guitar;
using namespace jamzero::testkit;
using jamzero::testing::loadFixtureText;
using jamzero::testing::loadFixtureWav;
using jamzero::testing::runProcessor;
using json = nlohmann::json;

namespace {

constexpr uint32_t kRate = 48000;
constexpr const char* kNam = "nam_a2_lite.nam";
constexpr const char* kFir = "fir_amp_clean.json";

// A fixture model on the engine a preset gets (NAM: the build's default precision)
std::unique_ptr<NeuralModel> loadFixtureModel(const char* file) {
    std::string err;
    auto model = loadNeuralModel(loadFixtureText(file), &err);
    REQUIRE_MESSAGE(model != nullptr, err);
    return model;
}

Signal runModel(NeuralModel& m, const Signal& in, size_t chunk) {
    Signal out(in.size());
    for (size_t pos = 0; pos < in.size(); pos += chunk) {
        const uint32_t n = static_cast<uint32_t>(std::min(chunk, in.size() - pos));
        m.process(in.data() + pos, out.data() + pos, n);
    }
    return out;
}

// A fresh model of `file` run over `in`
Signal reference(const char* file, const Signal& in) { return runModel(*loadFixtureModel(file), in, 64); }

bool rejected(const std::string& text, std::string* why = nullptr) {
    std::string err;
    const bool bad = loadNeuralModel(text, &err) == nullptr;
    if (why) *why = err;
    return bad && !err.empty();
}

}  // namespace

TEST_CASE("Streaming inference is independent of the block size and keeps state between calls") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    for (const char* file : {kNam, kFir}) {
        CAPTURE(file);
        auto a = loadFixtureModel(file);
        auto b = loadFixtureModel(file);
        auto c = loadFixtureModel(file);
        const Signal one = runModel(*a, di, 1);
        const Signal blocks = runModel(*b, di, 64);
        const Signal odd = runModel(*c, di, 37);
        if (file == kNam) {
            CHECK(hashSignal(one) == hashSignal(blocks));
        } else {
            // The FIR amp filters whole blocks of 64 samples another way: the same sound within rounding (test_fir_amp)
            double error = 0.0, power = 0.0;
            for (size_t i = 0; i < one.size(); ++i) {
                error += std::pow(static_cast<double>(one[i]) - blocks[i], 2.0);
                power += std::pow(static_cast<double>(one[i]), 2.0);
            }
            CHECK(error < std::pow(10.0, -7.5) * power);
        }
        CHECK(hashSignal(one) == hashSignal(odd));
    }
}

TEST_CASE("Model reset restores the initial state") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    auto m = loadFixtureModel(kNam);
    const Signal first = runModel(*m, di, 64);
    const Signal second = runModel(*m, di, 64);
    CHECK(hashSignal(first) != hashSignal(second));  // state carries over without a reset
    m->reset();
    CHECK(hashSignal(runModel(*m, di, 64)) == hashSignal(first));
}

TEST_CASE("In-place processing gives the same result") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    auto a = loadFixtureModel(kNam);
    auto b = loadFixtureModel(kNam);
    const Signal separate = runModel(*a, di, 64);
    Signal inPlace = di;
    for (size_t pos = 0; pos < inPlace.size(); pos += 64) {
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(64, inPlace.size() - pos));
        b->process(inPlace.data() + pos, inPlace.data() + pos, n);
    }
    CHECK(hashSignal(separate) == hashSignal(inPlace));
}

TEST_CASE("The amp model is non-linear and stays bounded") {
    auto lo = loadFixtureModel(kNam);
    auto hi = loadFixtureModel(kNam);
    const Signal quiet = runModel(*lo, makeSine(220.0, 0.1, kRate, 9600), 64);
    const Signal loud = runModel(*hi, makeSine(220.0, 0.9, kRate, 9600), 64);
    // A linear system would scale the output by exactly 9
    Signal scaled = quiet;
    for (auto& v : scaled) v *= 9.0f;
    CHECK(snrDb(scaled, loud) < 20.0);
    // Distortion creates harmonics that the input does not contain
    CHECK(toneAmplitude(loud, 660.0, kRate, 2400) > 0.01);
    CHECK(peak(loud) < 5.0);
}

TEST_CASE("Model loading rejects invalid files and the LSTM models, which are no longer supported") {
    const std::string good = loadFixtureText(kNam);
    std::string why;

    CHECK(rejected(""));
    CHECK(rejected("not json"));
    CHECK(rejected("[]"));
    CHECK(rejected("{}"));
    CHECK(rejected(good.substr(0, good.size() / 2)));
    CHECK(rejected(std::string(kMaxModelJsonBytes + 1, ' ')));

    // The RTNeural / Keras layout of an LSTM
    const std::string lstm = R"({"in_shape":[null,null,1],"layers":[{"type":"lstm","activation":"","shape":[null,null,8],"weights":[]},)"
                             R"({"type":"dense","activation":"","shape":[null,null,1],"weights":[]}]})";
    CHECK(rejected(lstm, &why));
    CHECK(why.find("Neural Amp Modeler") != std::string::npos);
}

TEST_CASE("Model cost estimate is the one its engine reports") {
    for (const char* file : {kNam, kFir}) {
        CAPTURE(file);
        const NeuralModelInfo info = loadFixtureModel(file)->info();
        const CostEstimate c = estimateNeuralModelCost(info);
        CHECK(c.name == info.engineCost.name);
        CHECK(c.macsPerSample > 0.0);
        CHECK(c.modelBytes > 0);
        CHECK(c.stateBytes > 0);
    }
}

TEST_CASE("NeuralAmp passes audio through until a model is installed") {
    NeuralAmp amp;
    amp.prepare(kRate, 64);
    CHECK_FALSE(amp.hasModel());
    const Signal in = makeNoise(0.4, 640, 2);
    CHECK(runProcessor(amp, {in}, 64)[0] == in);
}

TEST_CASE("NeuralAmp applies the model, repeats it on every channel and keeps state across blocks") {
    NeuralAmp amp;
    amp.prepare(kRate, 64);
    std::string err;
    REQUIRE_MESSAGE(amp.installModel(loadFixtureModel(kNam), &err), err);

    const Signal di = loadFixtureWav("di_pluck.wav");
    // The pending model is picked up at the next block; settle with silence, then clear the state
    runProcessor(amp, {Signal(64 * 8, 0.0f)}, 64);
    amp.reset();
    CHECK(amp.hasModel());

    const auto out = runProcessor(amp, {di, di}, 64);
    REQUIRE(out.size() == 2);
    CHECK(out[0] == out[1]);
    CHECK(snrDb(reference(kNam, di), out[0]) > 80.0);
    CHECK(amp.estimateCost().macsPerSample > 0.0);
}

TEST_CASE("NeuralAmp rejects models trained for another sample rate") {
    NeuralAmp amp;
    amp.prepare(kRate, 64);
    json doc = json::parse(loadFixtureText(kNam));
    doc["sample_rate"] = 44100;
    std::string err;
    auto model = loadNeuralModel(doc.dump(), &err);
    REQUIRE_MESSAGE(model != nullptr, err);
    CHECK_FALSE(amp.installModel(std::move(model), &err));
    CHECK(err.find("sample rate") != std::string::npos);
    CHECK_FALSE(amp.installModel(nullptr, &err));
}

TEST_CASE("NeuralAmp switches models through a short fade to silence and lands on the new model") {
    constexpr uint32_t block = 64;
    const Signal di = loadFixtureWav("di_pluck.wav");
    NeuralAmp amp;
    amp.prepare(kRate, block);
    std::string err;
    REQUIRE(amp.installModel(loadFixtureModel(kNam), &err));
    runProcessor(amp, {Signal(block * 16, 0.0f)}, block);  // longer than the install fade
    amp.reset();

    const size_t swapBlock = 300;
    Signal out(di.size());
    for (size_t b = 0; b * block < di.size(); ++b) {
        if (b == swapBlock) REQUIRE(amp.installModel(loadFixtureModel(kFir), &err));
        Signal in(di.begin() + b * block, di.begin() + (b + 1) * block);
        const Signal o = runProcessor(amp, {in}, block)[0];
        std::copy(o.begin(), o.end(), out.begin() + b * block);
    }
    amp.reclaim();

    // Before the switch: the NAM model
    const Signal refOld = reference(kNam, di);
    CHECK(snrDb(Signal(refOld.begin(), refOld.begin() + swapBlock * block), Signal(out.begin(), out.begin() + swapBlock * block)) > 80.0);

    // The 2 ms fades are 96 samples: the old model fades out over two blocks, then the new one runs from a cleared state,
    // silent for the 10 ms hold (480 samples: 8 blocks), then fades in
    constexpr size_t fadeBlocks = 2, holdBlocks = 8;
    const size_t start = (swapBlock + fadeBlocks) * block;
    const Signal tail(di.begin() + static_cast<std::ptrdiff_t>(start), di.end());
    const Signal refNew = reference(kFir, tail);
    const size_t fadeEnd = (holdBlocks + 2) * block;
    CHECK(snrDb(Signal(refNew.begin() + fadeEnd, refNew.end()), Signal(out.begin() + start + fadeEnd, out.end())) > 70.0);

    // The fade-out reaches exact silence, held until the new model fades in
    for (size_t i = (swapBlock + 1) * block + 40; i < start + holdBlocks * block; ++i) REQUIRE(out[i] == 0.0f);

    // No click through the switch: steps stay within what the signals and the 96 sample ramps allow
    float refStep = 0.0f;
    for (size_t i = swapBlock * block; i < start + fadeEnd; ++i) {
        refStep = std::max({refStep, std::fabs(refOld[i] - refOld[i - 1]), std::fabs(di[i] - di[i - 1])});
    }
    float outStep = 0.0f;
    for (size_t i = swapBlock * block; i < start + fadeEnd; ++i) outStep = std::max(outStep, std::fabs(out[i] - out[i - 1]));
    CHECK(outStep <= 1.5f * refStep + static_cast<float>(peak(out)) / 48.0f);

    // No sample leaves the range of the signals being blended
    CHECK(peak(out) <= std::max(peak(refOld), peak(refNew)) + 1e-6);
}
