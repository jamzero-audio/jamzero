#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "audionode/guitar/guitar_chain.hpp"
#include "audionode/guitar/neural_model.hpp"
#include "audionode/guitar/offline.hpp"
#include "audionode/network/aoo_runtime.hpp"
#include "audionode/sim/scenario.hpp"
#include "audionode/sim/simulator.hpp"
#include "audionode/testkit/analysis.hpp"
#include "audionode/testkit/wav.hpp"

using namespace audionode;
namespace tk = audionode::testkit;

namespace {

constexpr uint32_t kRate = 48000;
const char* kFixtures = "tests/fixtures/guitar/";

tk::Signal readMono(const std::string& path) {
    tk::WavData wav;
    std::string err;
    REQUIRE_MESSAGE(tk::readWav(path, wav, &err), err);
    return wav.channels[0];
}

// Output of the same chain rendered offline, block by block
tk::Signal offlineChain(const tk::Signal& di) {
    guitar::GuitarChain chain;
    chain.prepare(kRate, 64);
    guitar::GuitarPreset preset;
    chain.applyPreset(preset);
    std::string err;
    auto model = guitar::loadNeuralModel(
        [&] {
            std::ifstream f(std::string(kFixtures) + "amp_lstm16.json", std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        }(),
        &err);
    REQUIRE_MESSAGE(model != nullptr, err);
    REQUIRE(chain.installModel(std::move(model), &err));
    const tk::Signal ir = readMono(std::string(kFixtures) + "cab_ir_long.wav");
    REQUIRE(chain.installImpulseResponse(ir.data(), ir.size(), kRate, &err));
    return guitar::renderOffline(chain, kRate, di, 64);
}

// Residual after fitting the best scalar gain of `test` onto `reference` over [from, to)
double fittedSnrDb(const tk::Signal& reference, const tk::Signal& test, size_t from, size_t to) {
    double num = 0.0, den = 0.0;
    for (size_t i = from; i < to; ++i) {
        num += static_cast<double>(reference[i]) * test[i];
        den += static_cast<double>(test[i]) * test[i];
    }
    const double g = den > 0.0 ? num / den : 0.0;
    tk::Signal ref(reference.begin() + static_cast<std::ptrdiff_t>(from), reference.begin() + static_cast<std::ptrdiff_t>(to));
    tk::Signal fit(ref.size());
    for (size_t i = 0; i < fit.size(); ++i) fit[i] = static_cast<float>(g * test[from + i]);
    return tk::snrDb(ref, fit);
}

}  // namespace

TEST_CASE("a guitar WAV passes through RTNeural and the cabinet IR inside a simulated node and over AoO") {
    network::initAooRuntime(64u << 20);
    sim::ScenarioSpec spec;
    std::string err;
    REQUIRE_MESSAGE(sim::loadScenarioFile("tests/scenarios/guitar-chain.json", spec, &err), err);
    sim::Simulator simulator(std::move(spec));
    REQUIRE_MESSAGE(simulator.build(&err), err);
    simulator.run();

    const tk::Signal di = readMono(std::string(kFixtures) + "di_pluck.wav");
    const tk::Signal expected = offlineChain(di);
    const tk::Signal local = simulator.output("guitar").toWav(kRate).channels[0];
    const tk::Signal remote = simulator.output("mixer").toWav(kRate).channels[0];
    REQUIRE(local.size() >= di.size());

    // The local monitor carries the chain output (skip the install fade and the cabinet history it affects)
    const size_t from = 8000;
    CHECK(fittedSnrDb(expected, local, from, di.size()) > 60.0);
    CHECK(tk::peak(local, from, di.size()) > 0.005);

    // The remote node receives the processed signal, delayed by the network and the jitter buffer
    const int64_t lag = tk::bestLag(local, remote, 4800);
    CHECK(lag > 0);
    tk::Signal aligned(local.size(), 0.0f);
    for (size_t i = 0; i + static_cast<size_t>(lag) < remote.size() && i < aligned.size(); ++i) {
        aligned[i] = remote[i + static_cast<size_t>(lag)];
    }
    CHECK(fittedSnrDb(local, aligned, from, di.size()) > 60.0);
    CHECK(simulator.node("mixer").session().stats().blocksDropped == 0);
}

TEST_CASE("scenario chain settings are validated") {
    sim::ScenarioSpec spec;
    std::string err;
    const std::string text = R"({"schema_version":1,"name":"x","nodes":[{"name":"a","address":"10.0.0.1:9000",
        "capture":{"type":"silence","channels":2},
        "local":[{"id":1,"channels":2,"chain":{"model":"m.json"}}]}]})";
    CHECK_FALSE([&] {
        if (!sim::parseScenario(text, ".", spec, &err)) return false;
        return sim::validateScenario(spec, &err);
    }());
    CHECK(err.find("mono") != std::string::npos);

    CHECK_FALSE(sim::parseScenario(R"({"schema_version":1,"name":"x","nodes":[{"name":"a","address":"10.0.0.1:9000",
        "local":[{"id":1,"chain":{}}]}]})", ".", spec, &err));
    CHECK_FALSE(sim::parseScenario(R"({"schema_version":1,"name":"x","nodes":[{"name":"a","address":"10.0.0.1:9000",
        "local":[{"id":1,"chain":{"model":"m.json","bogus":1}}]}]})", ".", spec, &err));

    // A missing model file fails the build with the file name in the message
    REQUIRE(sim::parseScenario(R"({"schema_version":1,"name":"x","duration_s":0.1,"nodes":[{"name":"a",
        "address":"10.0.0.1:9000","capture":{"type":"silence","channels":1},
        "local":[{"id":1,"chain":{"model":"does-not-exist.json"}}]}]})", ".", spec, &err));
    sim::Simulator simulator(std::move(spec));
    CHECK_FALSE(simulator.build(&err));
    CHECK(err.find("does-not-exist.json") != std::string::npos);
}
