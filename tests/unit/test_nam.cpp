#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <nlohmann/json.hpp>
#include <string>

#include "audionode/guitar/guitar_chain.hpp"
#include "audionode/guitar/neural_model.hpp"
#include "audionode/testkit/alloc_guard.hpp"
#include "audionode/testkit/analysis.hpp"
#include "guitar_fixtures.hpp"

using namespace audionode;
using namespace audionode::guitar;
using namespace audionode::testkit;
using audionode::testing::loadFixtureBytes;
using audionode::testing::loadFixtureText;
using json = nlohmann::json;

namespace {

constexpr size_t kGoldenSamples = 16384;

std::unique_ptr<NeuralModel> loadLite(std::string* err = nullptr) {
    std::string local;
    auto m = loadNeuralModel(loadFixtureText("nam_a2_lite.nam"), &local, ActivationMode::Fast, NeuralEngine::Native, WaveNetPrecision::Float32);
    if (err) *err = local;
    REQUIRE_MESSAGE(m != nullptr, local);
    return m;
}

// Input and output of the same model run through NeuralAmpModelerCore (generic WaveNet path, double precision)
struct Golden {
    Signal in, out;
};

Golden loadGolden() {
    const auto bytes = loadFixtureBytes("golden_nam_a2_lite.f32");
    REQUIRE(bytes.size() == 2 * kGoldenSamples * sizeof(float));
    Golden g;
    g.in.resize(kGoldenSamples);
    g.out.resize(kGoldenSamples);
    std::memcpy(g.in.data(), bytes.data(), kGoldenSamples * sizeof(float));
    std::memcpy(g.out.data(), bytes.data() + kGoldenSamples * sizeof(float), kGoldenSamples * sizeof(float));
    return g;
}

Signal run(NeuralModel& m, const Signal& in, size_t chunk) {
    Signal out(in.size());
    for (size_t pos = 0; pos < in.size(); pos += chunk) {
        const uint32_t n = static_cast<uint32_t>(std::min(chunk, in.size() - pos));
        m.process(in.data() + pos, out.data() + pos, n);
    }
    return out;
}

double maxAbsError(const Signal& a, const Signal& b) {
    double worst = 0.0;
    for (size_t i = 0; i < a.size(); ++i) worst = std::max(worst, std::fabs(static_cast<double>(a[i]) - b[i]));
    return worst;
}

json liteDocument() { return json::parse(loadFixtureText("nam_a2_lite.nam")); }

// Error message when the document is rejected, empty when it loads
std::string rejection(const json& doc) {
    std::string err;
    auto m = loadNeuralModel(doc.dump(), &err, ActivationMode::Fast, NeuralEngine::Native, WaveNetPrecision::Float32);
    return m ? std::string() : (err.empty() ? std::string("<no message>") : err);
}

}  // namespace

// The build-default engine (int16 unless AUDIONODE_WAVENET_INT16 is off) stays close to the reference
TEST_CASE("A2-Lite default engine follows NeuralAmpModelerCore") {
    std::string err;
    auto m = loadNeuralModel(loadFixtureText("nam_a2_lite.nam"), &err);
    REQUIRE_MESSAGE(m != nullptr, err);
    const Golden g = loadGolden();
    std::vector<float> out(g.in.size());
    for (size_t pos = 0; pos < g.in.size(); pos += 64) {
        m->process(g.in.data() + pos, out.data() + pos, static_cast<uint32_t>(std::min<size_t>(64, g.in.size() - pos)));
    }
    INFO("quantized " << m->info().quantized);
    CHECK(snrDb(g.out, out) > (m->info().quantized ? 35.0 : 100.0));
}

TEST_CASE("A2-Lite loads and describes itself") {
    auto m = loadLite();
    const NeuralModelInfo& info = m->info();
    CHECK(info.architecture == "wavenet");
    CHECK(info.hiddenUnits == 3);
    CHECK(info.layers == 23);
    CHECK(info.parameterCount == 1871);
    CHECK(info.trainedSampleRate == 48000);
    CHECK(info.receptiveField == 6347);  // 1 + sum((K-1) * dilation) + (16 - 1)
}

TEST_CASE("A2-Lite output matches NeuralAmpModelerCore") {
    const Golden g = loadGolden();
    for (const size_t chunk : {size_t{64}, size_t{1}, size_t{37}, size_t{200}}) {
        CAPTURE(chunk);
        auto m = loadLite();
        const Signal out = run(*m, g.in, chunk);
        CHECK(maxAbsError(out, g.out) < 1e-5);
        CHECK(snrDb(g.out, out) > 100.0);
    }
}

TEST_CASE("A2-Lite is block-size independent, resets and processes in place") {
    const Golden g = loadGolden();
    auto a = loadLite();
    auto b = loadLite();
    const Signal one = run(*a, g.in, 1);
    const Signal blocks = run(*b, g.in, 64);
    CHECK(maxAbsError(one, blocks) < 1e-6);

    // State carries over until reset
    const Signal second = run(*b, g.in, 64);
    CHECK(maxAbsError(blocks, second) > 1e-4);
    b->reset();
    CHECK(maxAbsError(run(*b, g.in, 64), blocks) == 0.0);

    auto c = loadLite();
    Signal inPlace = g.in;
    for (size_t pos = 0; pos < inPlace.size(); pos += 64) c->process(inPlace.data() + pos, inPlace.data() + pos, 64);
    CHECK(maxAbsError(inPlace, blocks) == 0.0);
}

TEST_CASE("A2-Lite starts in the steady state of silence") {
    auto m = loadLite();
    Signal silence(2000, 0.0f);
    const Signal fresh = run(*m, silence, 64);
    for (const float v : fresh) CHECK(v == fresh.front());

    // After signal, reset returns to exactly the same steady output
    const Golden g = loadGolden();
    run(*m, g.in, 64);
    m->reset();
    const Signal again = run(*m, silence, 64);
    CHECK(again.front() == fresh.front());
    CHECK(again.back() == fresh.back());
}

TEST_CASE("A2-Lite is non-linear and finite") {
    auto lo = loadLite();
    auto hi = loadLite();
    Signal quiet(4800), loud(4800);
    for (size_t i = 0; i < quiet.size(); ++i) {
        const float s = std::sin(2.0f * 3.14159265f * 220.0f * static_cast<float>(i) / 48000.0f);
        quiet[i] = 0.05f * s;
        loud[i] = 0.5f * s;
    }
    Signal q = run(*lo, quiet, 64);
    const Signal l = run(*hi, loud, 64);
    for (auto& v : q) v *= 10.0f;
    CHECK(snrDb(q, l) < 30.0);
    for (const float v : l) CHECK(std::isfinite(v));
}

TEST_CASE("A2-Lite cost estimate counts the multiply-accumulates of the network") {
    auto m = loadLite();
    const CostEstimate c = estimateNeuralModelCost(m->info());
    // rechannel 3 + 21 layers of (6 taps * 9 + 9 + 3) + 2 layers of (15 taps * 9 + 9 + 3) + head 16 * 3
    CHECK(c.macsPerSample == doctest::Approx(3 + 21 * 66 + 2 * 147 + 48));
    CHECK(c.modelBytes == 1871 * sizeof(float));
    CHECK(c.stateBytes > 0);
    CHECK(c.stateBytes < 256 * 1024);
    CHECK(c.name == "native_wavenet3");
}

TEST_CASE("A2-Lite process never allocates") {
    auto m = loadLite();
    const Golden g = loadGolden();
    Signal out(64);
    AllocGuard guard;
    for (size_t pos = 0; pos + 64 <= g.in.size(); pos += 64) m->process(g.in.data() + pos, out.data(), 64);
    m->reset();
    CHECK(guard.allocations() == 0);
}

TEST_CASE("A2-Lite default engine process never allocates") {
    std::string err;
    auto m = loadNeuralModel(loadFixtureText("nam_a2_lite.nam"), &err);
    REQUIRE_MESSAGE(m != nullptr, err);
    const Golden g = loadGolden();
    Signal out(64);
    AllocGuard guard;
    for (size_t pos = 0; pos + 64 <= g.in.size(); pos += 64) m->process(g.in.data() + pos, out.data(), 64);
    m->reset();
    CHECK(guard.allocations() == 0);
}

TEST_CASE("A container selects its smallest submodel") {
    const json lite = liteDocument();
    json big = lite;
    big["weights"].back() = big["weights"].back().get<double>() * 2.0;  // head_scale: a recognisably different output
    json container = {{"version", "0.7.0"},
                      {"architecture", "SlimmableContainer"},
                      {"sample_rate", 48000.0},
                      {"config", {{"submodels", json::array({{{"max_value", 1.0}, {"model", big}}, {{"max_value", 0.5}, {"model", lite}}})}}}};
    std::string err;
    auto m = loadNeuralModel(container.dump(), &err, ActivationMode::Fast, NeuralEngine::Native, WaveNetPrecision::Float32);
    REQUIRE_MESSAGE(m != nullptr, err);
    CHECK(m->info().hiddenUnits == 3);
    const Golden g = loadGolden();
    CHECK(maxAbsError(run(*m, g.in, 64), g.out) < 1e-5);

    CHECK(rejection({{"architecture", "SlimmableContainer"}, {"config", {{"submodels", json::array()}}}}).find("submodels") != std::string::npos);
    json nested = container;
    nested["config"]["submodels"][1]["model"]["architecture"] = "SlimmableContainer";
    CHECK(!rejection(nested).empty());
}

TEST_CASE("NAM models outside the supported shape are rejected with a reason") {
    json doc = liteDocument();
    CHECK(rejection(doc).empty());

    auto mutated = [&](auto edit) {
        json d = liteDocument();
        edit(d);
        return rejection(d);
    };
    auto layer = [](json& d) -> json& { return d["config"]["layers"][0]; };

    CHECK(mutated([](json& d) { d["architecture"] = "LSTM"; }).find("architecture") != std::string::npos);
    CHECK(mutated([](json& d) { d["weights"].erase(d["weights"].size() - 1); }).find("weight count") != std::string::npos);
    CHECK(mutated([](json& d) { d["weights"][5] = "x"; }).find("weight") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["channels"] = 5; layer(d)["bottleneck"] = 5; }).find("channel") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["bottleneck"] = 4; }).find("channel") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["activation"][3]["type"] = "Tanh"; }).find("LeakyReLU") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["activation"][3]["negative_slope"] = 0.02; }).find("slope") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["gating_mode"][0] = "gated"; }).find("gated") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["conv_pre_film"]["active"] = true; }).find("FiLM") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["head1x1"]["active"] = true; }).find("head1x1") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["layer1x1"]["active"] = false; }).find("layer1x1") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["groups_input"] = 3; }).find("grouped") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["dilations"][2] = 0; }).find("dilation") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["dilations"].erase(0); }).find("same length") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["kernel_sizes"][0] = 99; }).find("kernel") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["head"]["kernel_size"] = 0; }).find("head") != std::string::npos);
    CHECK(mutated([&](json& d) { layer(d)["head"]["bias"] = false; }).find("head") != std::string::npos);
    CHECK(mutated([&](json& d) { d["config"]["layers"].push_back(layer(d)); }).find("one layer array") != std::string::npos);
    CHECK(mutated([&](json& d) { d["config"]["head"] = {{"x", 1}}; }).find("head") != std::string::npos);
    CHECK(mutated([&](json& d) { d["config"]["condition_dsp"] = {{"x", 1}}; }).find("condition_dsp") != std::string::npos);
    CHECK(mutated([&](json& d) { d["sample_rate"] = 1.0; }).find("sample_rate") != std::string::npos);
    CHECK(!mutated([&](json& d) { d["config"].erase("head_scale"); }).empty());
}

TEST_CASE("A NAM model is only installed at its trained sample rate and runs in the guitar chain") {
    GuitarChain chain;
    chain.prepare(48000, 64);
    std::string err;
    REQUIRE_MESSAGE(chain.installModel(loadLite(), &err), err);

    GuitarChain wrong;
    wrong.prepare(44100, 64);
    CHECK_FALSE(wrong.installModel(loadLite(), &err));
    CHECK(err.find("sample rate") != std::string::npos);

    std::string reason;
    CHECK(loadNeuralModel(loadFixtureText("nam_a2_lite.nam"), &reason, ActivationMode::Fast, NeuralEngine::RTNeural) == nullptr);
    CHECK(reason.find("native") != std::string::npos);
}
