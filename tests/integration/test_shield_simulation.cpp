#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

#include "audionode/network/aoo_runtime.hpp"
#include "audionode/sim/scenario.hpp"
#include "audionode/sim/simulator.hpp"

using namespace audionode;
using namespace audionode::sim;

namespace {

constexpr uint32_t kRate = 48000;

ScenarioSpec parseText(const std::string& text, const std::string& baseDir = ".") {
    ScenarioSpec spec;
    std::string err;
    REQUIRE_MESSAGE(parseScenario(text, baseDir, spec, &err), err);
    return spec;
}

std::unique_ptr<Simulator> runSpec(ScenarioSpec spec) {
    network::initAooRuntime(64u << 20);
    auto sim = std::make_unique<Simulator>(std::move(spec));
    std::string err;
    REQUIRE_MESSAGE(sim->build(&err), err);
    sim->run();
    return sim;
}

// Peak of the left output channel over [fromS, toS)
float peakBetween(const Simulator& sim, const char* node, double fromS, double toS) {
    const auto& ch = sim.output(node).channel(0);
    const size_t a = static_cast<size_t>(fromS * kRate);
    const size_t b = std::min(static_cast<size_t>(toS * kRate), sim.output(node).frames());
    float peak = 0.0f;
    for (size_t i = a; i < b; ++i) peak = std::max(peak, std::fabs(ch[i]));
    return peak;
}

// One node with a shield: capture -> jack -> ES8388 -> node -> ES8388 -> load; no network involved
std::string singleNode(const std::string& capture, const std::string& shield, const std::string& events = "[]") {
    return R"({"schema_version":1,"name":"shield","seed":2,"duration_s":2.0,"shield_events":)" + events +
           R"(,"nodes":[{"name":"n","address":"10.0.0.1:9000","mode":"guitar","capture":)" + capture + R"(,"shield":)" + shield +
           R"(,"local":[{"id":1,"name":"in","channels":1,"capture_channel":0,"monitor":true,"pan":0.0}]}]})";
}

}  // namespace

TEST_CASE("shield scenario validation") {
    ScenarioSpec spec;
    std::string err;
    CHECK_FALSE(parseScenario(singleNode(R"({"type":"silence","channels":1})", R"({"input_mode":"phono"})"), ".", spec, &err));
    CHECK(err.find("input_mode") != std::string::npos);
    CHECK_FALSE(parseScenario(singleNode(R"({"type":"silence","channels":1})", R"({"load_ohms":-1})"), ".", spec, &err));
    CHECK_FALSE(parseScenario(singleNode(R"({"type":"silence","channels":1})", "{}", R"([{"at_s":0.5,"node":"n"}])"), ".", spec, &err));
    CHECK(err.find("changes nothing") != std::string::npos);
    // An event for a node without a shield is rejected
    const std::string noShield =
        R"({"schema_version":1,"name":"x","duration_s":1,"shield_events":[{"at_s":0.5,"node":"n","output_muted":true}],)"
        R"("nodes":[{"name":"n","address":"10.0.0.1:9000","capture":{"type":"silence","channels":1}}]})";
    CHECK_FALSE(parseScenario(noShield, ".", spec, &err));
    CHECK(err.find("no shield") != std::string::npos);
}

TEST_CASE("a node behind the shield sees the board's latency and level") {
    const auto sim = runSpec(parseText(singleNode(R"({"type":"impulse","channels":1,"period_frames":0,"amplitude":0.5})",
                                                  R"({"input_mode":"instrument","load_ohms":32,"noise":false,"adc_delay_frames":10,"dac_delay_frames":12})")));
    const auto& left = sim->output("n").channel(0);
    size_t first = 0;
    while (first < sim->output("n").frames() && std::fabs(left[first]) < 1e-3f) ++first;
    // ADC + DAC delay plus one block of DMA in each direction; the node itself adds nothing
    CHECK(first == 10 + 12 + 2 * 64);
    const std::string summary = sim->summaryJson();
    CHECK(summary.find("\"latency_frames\":") != std::string::npos);
    CHECK(summary.find("\"codec_delay_is_assumed\":true") != std::string::npos);
}

TEST_CASE("shield events change the output level and nothing clicks") {
    const auto sim = runSpec(parseText(
        singleNode(R"({"type":"sine","channels":1,"frequency_hz":1000,"amplitude":1.0})",
                   R"({"input_mode":"instrument","source_peak_volts":0.4,"load_ohms":32,"noise":false})",
                   R"([{"at_s":0.8,"node":"n","output_volume_db":-12.0},{"at_s":1.2,"node":"n","input_gain_db":6.0},{"at_s":1.6,"node":"n","output_muted":true}])")));
    const float start = peakBetween(*sim, "n", 0.4, 0.7);
    const float quieter = peakBetween(*sim, "n", 0.9, 1.1);
    const float boosted = peakBetween(*sim, "n", 1.3, 1.5);
    const float muted = peakBetween(*sim, "n", 1.7, 2.0);
    CHECK(20.0 * std::log10(quieter / start) == doctest::Approx(-12.0).epsilon(0.03));
    CHECK(20.0 * std::log10(boosted / quieter) == doctest::Approx(6.0).epsilon(0.03));
    CHECK(muted < 1e-4f);

    const std::string summary = sim->summaryJson();
    CHECK(summary.find("\"sequence_violations\":0") != std::string::npos);
    CHECK(summary.find("\"output_clicks\":0") != std::string::npos);
    CHECK(summary.find("\"input_clicks\":0") != std::string::npos);
    CHECK(summary.find("\"input_unsettled\":0") != std::string::npos);
}

TEST_CASE("the guitar chain behind the shield is deterministic and stays clean at the ADC") {
    ScenarioSpec spec;
    std::string err;
    REQUIRE_MESSAGE(loadScenarioFile("tests/scenarios/shield-guitar.json", spec, &err), err);
    const auto a = runSpec(spec);
    const auto b = runSpec(spec);
    CHECK(a->outputHash("pedal") == b->outputHash("pedal"));
    CHECK(peakBetween(*a, "pedal", 0.0, 0.7) > 0.001f);
    const std::string summary = a->summaryJson();
    CHECK(summary.find("\"adc_clipped_frames\":0") != std::string::npos);
    CHECK(summary.find("\"audible_mode_steps\":0") != std::string::npos);
}
