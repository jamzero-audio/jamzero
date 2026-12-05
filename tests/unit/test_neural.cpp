#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <string>

#include "jamzero/guitar/fast_math.hpp"
#include "jamzero/guitar/neural_amp.hpp"
#include "jamzero/guitar/neural_model.hpp"
#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/reference_models.hpp"
#include "jamzero/testkit/signals.hpp"
#include "guitar_fixtures.hpp"
#include "test_helpers.hpp"

using namespace jamzero;
using namespace jamzero::guitar;
using namespace jamzero::testkit;
using jamzero::testing::loadFixtureText;
using jamzero::testing::loadFixtureWav;
using jamzero::testing::runProcessor;

namespace {

constexpr uint32_t kRate = 48000;

std::unique_ptr<NeuralModel> loadFixtureModel(uint32_t hidden, NeuralEngine engine = NeuralEngine::Native,
                                              ActivationMode mode = ActivationMode::Fast) {
    std::string err;
    auto model = loadNeuralModel(loadFixtureText("amp_lstm" + std::to_string(hidden) + ".json"), &err, mode, engine);
    REQUIRE_MESSAGE(model != nullptr, err);
    return model;
}

LstmReferenceWeights fixtureWeights(uint32_t hidden) {
    LstmReferenceWeights w;
    std::string err;
    REQUIRE_MESSAGE(lstmWeightsFromJson(loadFixtureText("amp_lstm" + std::to_string(hidden) + ".json"), w, &err), err);
    return w;
}

Signal runModel(NeuralModel& m, const Signal& in, size_t chunk) {
    Signal out(in.size());
    for (size_t pos = 0; pos < in.size(); pos += chunk) {
        const uint32_t n = static_cast<uint32_t>(std::min(chunk, in.size() - pos));
        m.process(in.data() + pos, out.data() + pos, n);
    }
    return out;
}

bool rejected(const std::string& json, std::string* why = nullptr) {
    std::string err;
    const bool bad = loadNeuralModel(json, &err) == nullptr;
    if (why) *why = err;
    return bad && !err.empty();
}

}  // namespace

TEST_CASE("Supported LSTM shapes are listed explicitly") {
    CHECK(supportedHiddenUnits() == std::vector<uint32_t>{8, 12, 16, 32});
}

TEST_CASE("RTNeural LSTM models match the double-precision reference") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    for (const uint32_t hidden : {8u, 12u, 16u, 32u}) {
        CAPTURE(hidden);
        auto model = loadFixtureModel(hidden);
        CHECK(model->info().hiddenUnits == hidden);
        CHECK(model->info().architecture == "lstm");
        const Signal out = runModel(*model, di, 64);
        CHECK(snrDb(referenceLstm(fixtureWeights(hidden), di), out) > 80.0);
    }
}

TEST_CASE("RTNeural output matches the golden WAV files") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    for (const uint32_t hidden : {8u, 12u, 16u, 32u}) {
        CAPTURE(hidden);
        auto model = loadFixtureModel(hidden);
        const Signal golden = loadFixtureWav("golden_lstm" + std::to_string(hidden) + ".wav");
        const Signal out = runModel(*model, di, 64);
        REQUIRE(out.size() == golden.size());
        CHECK(snrDb(golden, out) > 75.0);
        CHECK(peak(out) <= 1.0);
    }
}

TEST_CASE("Streaming inference is independent of the block size and keeps state between calls") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    auto a = loadFixtureModel(16);
    auto b = loadFixtureModel(16);
    auto c = loadFixtureModel(16);
    const Signal one = runModel(*a, di, 1);
    const Signal blocks = runModel(*b, di, 64);
    const Signal odd = runModel(*c, di, 37);
    CHECK(hashSignal(one) == hashSignal(blocks));
    CHECK(hashSignal(one) == hashSignal(odd));
}

TEST_CASE("Model reset restores the initial state") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    auto m = loadFixtureModel(8);
    const Signal first = runModel(*m, di, 64);
    const Signal second = runModel(*m, di, 64);
    CHECK(hashSignal(first) != hashSignal(second));  // state carries over without a reset
    m->reset();
    CHECK(hashSignal(runModel(*m, di, 64)) == hashSignal(first));
}

TEST_CASE("In-place processing gives the same result") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    auto a = loadFixtureModel(16);
    auto b = loadFixtureModel(16);
    const Signal separate = runModel(*a, di, 64);
    Signal inPlace = di;
    for (size_t pos = 0; pos < inPlace.size(); pos += 64) {
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(64, inPlace.size() - pos));
        b->process(inPlace.data() + pos, inPlace.data() + pos, n);
    }
    CHECK(hashSignal(separate) == hashSignal(inPlace));
}

TEST_CASE("The synthetic amp is non-linear and stays bounded") {
    auto lo = loadFixtureModel(16);
    auto hi = loadFixtureModel(16);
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

TEST_CASE("Neural model loading rejects invalid files") {
    const std::string good = loadFixtureText("amp_lstm8.json");
    std::string why;

    CHECK(rejected(""));
    CHECK(rejected("not json"));
    CHECK(rejected("[]"));
    CHECK(rejected(good.substr(0, good.size() / 2)));
    CHECK(rejected(std::string(kMaxModelJsonBytes + 1, ' ')));

    SUBCASE("unsupported hidden size") {
        LstmReferenceWeights w = fixtureWeights(8);
        const size_t h = 10;
        w.hidden = h;
        w.kernel.assign(4 * h, 0.1);
        w.recurrent.assign(4 * h * h, 0.01);
        w.bias.assign(4 * h, 0.0);
        w.denseKernel.assign(h, 0.1);
        CHECK(rejected(lstmWeightsToJson(w), &why));
        CHECK(why.find("10") != std::string::npos);
    }
    SUBCASE("weight array with the wrong size") {
        // Declared sizes disagree with the stored arrays
        std::string s = good;
        s.replace(s.find("[null,null,8]"), 13, "[null,null,16]");
        CHECK(rejected(s));
        s = good;
        s.replace(s.rfind("[null,null,1]"), 13, "[null,null,2]");
        CHECK(rejected(s));
    }
    SUBCASE("wrong layer type or input shape") {
        std::string s = good;
        s.replace(s.find("\"lstm\""), 6, "\"gru\"");
        CHECK(rejected(s));
        s = good;
        s.replace(s.find("[null,null,1]"), 13, "[null,null,2]");
        CHECK(rejected(s));
    }
    SUBCASE("non-finite weights") {
        LstmReferenceWeights w = fixtureWeights(8);
        w.kernel[0] = std::numeric_limits<double>::infinity();
        CHECK(rejected(lstmWeightsToJson(w)));
    }
}

TEST_CASE("Neural model cost estimate follows the LSTM equations") {
    for (const uint32_t h : {8u, 12u, 16u, 32u}) {
        const NeuralModelInfo info = loadFixtureModel(h)->info();
        CHECK(info.parameterCount == 4 * h + 4 * h * h + 4 * h + h + 1);
        const CostEstimate c = estimateNeuralModelCost(info);
        CHECK(c.modelBytes == info.parameterCount * sizeof(float));
        // 4H gates x (1 input + H recurrent) plus the dense layer
        CHECK(c.macsPerSample == doctest::Approx(4.0 * h * (1 + h) + h + 3.0 * h).epsilon(0.2));
        CHECK(c.fastActivationsPerSample == doctest::Approx(5.0 * h));
        CHECK(c.transcendentalsPerSample == 0.0);
        CHECK(c.stateBytes >= 2 * h * sizeof(float));
        CHECK(c.modelBytes > 0);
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
    REQUIRE_MESSAGE(amp.installModel(loadFixtureModel(16), &err), err);

    const Signal di = loadFixtureWav("di_pluck.wav");
    // The pending model is picked up at the next block; settle with silence, then clear the state
    runProcessor(amp, {Signal(64 * 8, 0.0f)}, 64);
    amp.reset();
    CHECK(amp.hasModel());

    const auto out = runProcessor(amp, {di, di}, 64);
    REQUIRE(out.size() == 2);
    CHECK(out[0] == out[1]);
    CHECK(snrDb(referenceLstm(fixtureWeights(16), di), out[0]) > 80.0);
    CHECK(amp.estimateCost().macsPerSample > 0.0);
}

TEST_CASE("NeuralAmp rejects models trained for another sample rate") {
    NeuralAmp amp;
    amp.prepare(kRate, 64);
    LstmReferenceWeights w = fixtureWeights(8);
    w.sampleRate = 44100;
    std::string err;
    auto model = loadNeuralModel(lstmWeightsToJson(w), &err);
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
    REQUIRE(amp.installModel(loadFixtureModel(8), &err));
    runProcessor(amp, {Signal(block * 16, 0.0f)}, block);  // longer than the install fade
    amp.reset();

    const size_t swapBlock = 300;
    Signal out(di.size());
    for (size_t b = 0; b * block < di.size(); ++b) {
        if (b == swapBlock) REQUIRE(amp.installModel(loadFixtureModel(32), &err));
        Signal in(di.begin() + b * block, di.begin() + (b + 1) * block);
        const Signal o = runProcessor(amp, {in}, block)[0];
        std::copy(o.begin(), o.end(), out.begin() + b * block);
    }
    amp.reclaim();

    // Before the switch: model 8
    const Signal ref8 = referenceLstm(fixtureWeights(8), di);
    CHECK(snrDb(Signal(ref8.begin(), ref8.begin() + swapBlock * block), Signal(out.begin(), out.begin() + swapBlock * block)) > 80.0);

    // The 2 ms fades are 96 samples: the old model fades out over two blocks, then the new one runs from a cleared state,
    // silent for the 10 ms hold (480 samples: 8 blocks), then fades in
    constexpr size_t fadeBlocks = 2, holdBlocks = 8;
    const size_t start = (swapBlock + fadeBlocks) * block;
    const Signal tail(di.begin() + static_cast<std::ptrdiff_t>(start), di.end());
    const Signal ref32 = referenceLstm(fixtureWeights(32), tail);
    const size_t fadeEnd = (holdBlocks + 2) * block;
    CHECK(snrDb(Signal(ref32.begin() + fadeEnd, ref32.end()), Signal(out.begin() + start + fadeEnd, out.end())) > 70.0);

    // The fade-out reaches exact silence, held until the new model fades in
    for (size_t i = (swapBlock + 1) * block + 40; i < start + holdBlocks * block; ++i) REQUIRE(out[i] == 0.0f);

    // No click through the switch: steps stay within what the signals and the 96 sample ramps allow
    float refStep = 0.0f;
    for (size_t i = swapBlock * block; i < start + fadeEnd; ++i) {
        refStep = std::max({refStep, std::fabs(ref8[i] - ref8[i - 1]), std::fabs(di[i] - di[i - 1])});
    }
    float outStep = 0.0f;
    for (size_t i = swapBlock * block; i < start + fadeEnd; ++i) outStep = std::max(outStep, std::fabs(out[i] - out[i - 1]));
    CHECK(outStep <= 1.5f * refStep + static_cast<float>(peak(out)) / 48.0f);

    // No sample leaves the range of the signals being blended
    CHECK(peak(out) <= 1.0);
}

TEST_CASE("Fast tanh and sigmoid stay within 1e-6 of libm and saturate cleanly") {
    double worstTanh = 0.0, worstSigmoid = 0.0;
    for (double x = -20.0; x <= 20.0; x += 0.0005) {
        const float xf = static_cast<float>(x);
        worstTanh = std::max(worstTanh, std::fabs(static_cast<double>(fastTanh(xf)) - std::tanh(static_cast<double>(xf))));
        worstSigmoid = std::max(worstSigmoid, std::fabs(static_cast<double>(fastSigmoid(xf)) - 1.0 / (1.0 + std::exp(-static_cast<double>(xf)))));
    }
    CHECK(worstTanh < 1e-6);
    CHECK(worstSigmoid < 1e-6);
    CHECK(fastTanh(1000.0f) == doctest::Approx(1.0f));
    CHECK(fastTanh(-1000.0f) == doctest::Approx(-1.0f));
    CHECK(fastTanh(0.0f) == 0.0f);
    CHECK(fastSigmoid(0.0f) == doctest::Approx(0.5f));
}

TEST_CASE("Accurate and fast activations both track the reference; fast is declared in the cost model") {
    const Signal di = loadFixtureWav("di_pluck.wav");
    for (const uint32_t hidden : {12u, 32u}) {
        CAPTURE(hidden);
        const std::string json = loadFixtureText("amp_lstm" + std::to_string(hidden) + ".json");
        const Signal ref = referenceLstm(fixtureWeights(hidden), di);
        auto accurate = loadNeuralModel(json, nullptr, ActivationMode::Accurate);
        auto fast = loadNeuralModel(json, nullptr, ActivationMode::Fast);
        REQUIRE(accurate);
        REQUIRE(fast);
        CHECK(snrDb(ref, runModel(*accurate, di, 64)) > 100.0);
        CHECK(snrDb(ref, runModel(*fast, di, 64)) > 80.0);
        CHECK(estimateNeuralModelCost(accurate->info()).transcendentalsPerSample > 0.0);
        CHECK(estimateNeuralModelCost(fast->info()).transcendentalsPerSample == 0.0);
        CycleModel cycles;
        CHECK(cycles.cyclesPerSample(estimateNeuralModelCost(fast->info())) <
              0.75 * cycles.cyclesPerSample(estimateNeuralModelCost(accurate->info())));
    }
}

TEST_CASE("The native engine agrees with RTNeural sample by sample") {
    if (!rtneuralEngineAvailable()) return;
    const Signal di = loadFixtureWav("di_pluck.wav");
    for (const uint32_t hidden : {8u, 12u, 16u, 32u}) {
        CAPTURE(hidden);
        for (const ActivationMode mode : {ActivationMode::Accurate, ActivationMode::Fast}) {
            auto native = loadFixtureModel(hidden, NeuralEngine::Native, mode);
            auto rt = loadFixtureModel(hidden, NeuralEngine::RTNeural, mode);
            CHECK(native->info().engine == NeuralEngine::Native);
            CHECK(rt->info().engine == NeuralEngine::RTNeural);
            // Both implement the same equations; only the summation order differs
            CHECK(snrDb(runModel(*rt, di, 64), runModel(*native, di, 64)) > (mode == ActivationMode::Accurate ? 100.0 : 85.0));
        }
    }
}

TEST_CASE("RTNeural engine tracks the reference and the engine can be requested explicitly") {
    if (!rtneuralEngineAvailable()) {
        std::string err;
        CHECK(loadNeuralModel(loadFixtureText("amp_lstm8.json"), &err, ActivationMode::Fast, NeuralEngine::RTNeural) == nullptr);
        CHECK(err.find("not compiled in") != std::string::npos);
        return;
    }
    const Signal di = loadFixtureWav("di_pluck.wav");
    for (const uint32_t hidden : {8u, 12u, 16u, 32u}) {
        auto rt = loadFixtureModel(hidden, NeuralEngine::RTNeural);
        CHECK(snrDb(referenceLstm(fixtureWeights(hidden), di), runModel(*rt, di, 64)) > 80.0);
        // Streaming behaviour is the same for both engines
        auto a = loadFixtureModel(hidden, NeuralEngine::RTNeural);
        CHECK(hashSignal(runModel(*rt, di, 64)) != 0);
        rt->reset();
        CHECK(hashSignal(runModel(*rt, di, 1)) == hashSignal(runModel(*a, di, 64)));
    }
}

TEST_CASE("Native engine cost estimate is labelled with its engine") {
    CHECK(estimateNeuralModelCost(loadFixtureModel(12)->info()).name == "native_lstm12");
    if (rtneuralEngineAvailable()) {
        CHECK(estimateNeuralModelCost(loadFixtureModel(12, NeuralEngine::RTNeural)->info()).name == "rtneural_lstm12");
    }
}

TEST_CASE("A real trained amp capture loads and matches the double-precision reference") {
    const std::string text = loadFixtureText("third_party/tw40_british_rhythm_deerinkstudios.json");
    LstmReferenceWeights weights;
    std::string err;
    REQUIRE_MESSAGE(lstmWeightsFromJson(text, weights, &err), err);

    // Clean pluck, a hard-driven chord-like sine mix and noise exercise the saturating range
    Signal drive = makeSine(110.0, 0.7, kRate, 24000);
    const Signal fifth = makeSine(165.0, 0.7, kRate, 24000);
    for (size_t i = 0; i < drive.size(); ++i) drive[i] = std::clamp(0.5f * (drive[i] + fifth[i]) * 1.4f, -1.0f, 1.0f);
    const std::vector<Signal> inputs = {loadFixtureWav("di_pluck.wav"), drive, makeNoise(0.3, 24000, 7)};

    // The capture declares 48 kHz, so an amp running at 44.1 kHz must refuse it
    NeuralAmp wrongRate;
    wrongRate.prepare(44100, 64);
    CHECK_FALSE(wrongRate.installModel(loadNeuralModel(text, &err), &err));
    CHECK(err.find("sample rate") != std::string::npos);
    NeuralAmp rightRate;
    rightRate.prepare(kRate, 64);
    CHECK_MESSAGE(rightRate.installModel(loadNeuralModel(text, &err), &err), err);

    for (const ActivationMode mode : {ActivationMode::Accurate, ActivationMode::Fast}) {
        auto model = loadNeuralModel(text, &err, mode, NeuralEngine::Native);
        REQUIRE_MESSAGE(model != nullptr, err);
        CHECK(model->info().hiddenUnits == 12);
        CHECK(model->info().name == "tw40_british_rhythm_deerinkstudios");
        CHECK(model->info().trainedSampleRate == kRate);
        for (const Signal& in : inputs) {
            model->reset();
            const Signal out = runModel(*model, in, 64);
            CHECK(peak(out) > 0.01);
            CHECK(peak(out) < 4.0);
            CHECK(snrDb(referenceLstm(weights, in), out) > (mode == ActivationMode::Accurate ? 110.0 : 90.0));
            if (rtneuralEngineAvailable()) {
                auto rt = loadNeuralModel(text, &err, mode, NeuralEngine::RTNeural);
                REQUIRE_MESSAGE(rt != nullptr, err);
                CHECK(snrDb(runModel(*rt, in, 64), out) > (mode == ActivationMode::Accurate ? 100.0 : 85.0));
            }
        }
    }
}
