#include <doctest.h>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "jamzero/guitar/neural_model.hpp"
#include "design_cache.hpp"
#include "guitar_fixtures.hpp"

using namespace jamzero::guitar;
using jamzero::testing::loadFixtureText;

namespace {

// The model's output for a fixed decaying tone, in blocks of 64
std::vector<float> render(NeuralModel& model) {
    std::vector<float> in(4096), out(4096);
    for (size_t i = 0; i < in.size(); ++i) in[i] = 0.6f * std::sin(0.0577f * static_cast<float>(i)) * std::exp(-0.0005f * static_cast<float>(i));
    model.reset();
    for (size_t i = 0; i < in.size(); i += 64) model.process(in.data() + i, out.data() + i, 64);
    return out;
}

std::unique_ptr<NeuralModel> load(const std::string& text, ModelLoad how = ModelLoad::Run) {
    std::string err;
    auto m = loadNeuralModel(text, &err, ActivationMode::Fast, NeuralEngine::Native, WaveNetPrecision::BuildDefault, 48000, how);
    REQUIRE_MESSAGE(m, err);
    return m;
}

}  // namespace

TEST_CASE("a NAM network is calibrated once: loading it again plays the same samples") {
    clearDesignCaches();
    const std::string text = loadFixtureText("nam_a2_lite.nam");
    auto first = load(text);
    const ModelCacheStats afterFirst = modelCacheStats();
    CHECK(afterFirst.misses == 1);
    auto second = load(text);
    CHECK(modelCacheStats().misses == 1);
    CHECK(modelCacheStats().hits == afterFirst.hits + 1);
    CHECK(render(*first) == render(*second));

    // Another network (one weight changed) is calibrated on its own
    nlohmann::json doc = nlohmann::json::parse(text);
    auto& w = doc["config"]["submodels"].is_array() ? doc["config"]["submodels"][0]["model"]["weights"] : doc["weights"];
    w[0] = w[0].get<double>() + 0.01;
    load(doc.dump());
    CHECK(modelCacheStats().misses == 2);
}

TEST_CASE("a FIR amp's filters are designed once per profile and cab setting") {
    clearDesignCaches();
    const std::string text = loadFixtureText("fir_amp_crunch.json");
    auto first = load(text);
    CHECK(modelCacheStats().misses == 2);  // input and output filters
    auto second = load(text);
    CHECK(modelCacheStats().misses == 2);
    CHECK(render(*first) == render(*second));

    // A cab knob designs a new output filter once; the same setting again comes from the cache
    auto controls = second->controls();
    REQUIRE(controls);
    int cab = -1;
    for (int i = 0; i < controls->count(); ++i) {
        if (std::string(controls->info(i).key) == "cab_high_shift") cab = i;
    }
    REQUIRE(cab >= 0);
    std::vector<float> values(static_cast<size_t>(controls->count()));
    for (int i = 0; i < controls->count(); ++i) values[static_cast<size_t>(i)] = controls->value(i);
    values[static_cast<size_t>(cab)] += 1.0f;
    controls->set(values.data(), controls->count());
    CHECK(modelCacheStats().misses == 3);
    auto third = load(text);
    third->controls()->set(values.data(), controls->count());
    CHECK(modelCacheStats().misses == 3);
}

TEST_CASE("checking a model costs it like the playable one without calibrating or designing") {
    clearDesignCaches();
    for (const char* name : {"nam_a2_lite.nam", "fir_amp_crunch.json"}) {
        CAPTURE(name);
        const std::string text = loadFixtureText(name);
        auto checked = load(text, ModelLoad::Check);
        CHECK(modelCacheStats().misses == 0);
        auto played = load(text);
        CHECK(checked->info().engineCost.stateBytes == played->info().engineCost.stateBytes);
        CHECK(checked->info().engineCost.modelBytes == played->info().engineCost.modelBytes);
        CHECK(checked->info().receptiveField == played->info().receptiveField);
        CHECK(estimateNeuralModelCost(checked->info()).macsPerSample == estimateNeuralModelCost(played->info()).macsPerSample);
        clearDesignCaches();
    }
}
