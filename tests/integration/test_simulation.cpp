#include <doctest.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

#include "jamzero/audiobus/routing.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/sim/scenario.hpp"
#include "jamzero/sim/simulator.hpp"
#include "jamzero/testkit/analysis.hpp"
#include "jamzero/testkit/signals.hpp"

using namespace jamzero;
using namespace jamzero::sim;
namespace tk = jamzero::testkit;

namespace {

constexpr uint32_t kRate = 48000;
const char* kScenarioDir = "tests/scenarios/";

std::unique_ptr<Simulator> runSpec(ScenarioSpec spec) {
    network::initAooRuntime(64u << 20);
    auto sim = std::make_unique<Simulator>(std::move(spec));
    std::string err;
    REQUIRE_MESSAGE(sim->build(&err), err);
    sim->run();
    return sim;
}

ScenarioSpec parseText(const std::string& text) {
    ScenarioSpec spec;
    std::string err;
    REQUIRE_MESSAGE(parseScenario(text, ".", spec, &err), err);
    return spec;
}

ScenarioSpec loadFile(const std::string& name) {
    ScenarioSpec spec;
    std::string err;
    REQUIRE_MESSAGE(loadScenarioFile(std::string(kScenarioDir) + name, spec, &err), err);
    return spec;
}

// tx (1 kHz sine, locally monitored) -> rx; parameters are the interesting knobs of the tests
struct PairOptions {
    std::string link = "{}";
    std::string aoo = "{}";
    double rxPpm = 0.0;
    double duration = 3.0;
    uint64_t seed = 1;
    std::string events = "[]";
    std::string nodeExtra;  // keys added to both nodes, e.g. "sample_clock":true,
    std::string capture = R"({"type":"sine","channels":1,"frequency_hz":1000,"amplitude":0.5})";

    PairOptions& withCapture(const std::string& v) { capture = v; return *this; }
    PairOptions& withLink(const std::string& v) { link = v; return *this; }
    PairOptions& withAoo(const std::string& v) { aoo = v; return *this; }
    PairOptions& withDuration(double v) { duration = v; return *this; }
    PairOptions& withSeed(uint64_t v) { seed = v; return *this; }
};

std::string pairScenario(const PairOptions& o) {
    std::ostringstream s;
    s << R"({"schema_version":1,"name":"pair","seed":)" << o.seed << R"(,"duration_s":)" << o.duration
      << R"(,"default_link":)" << o.link << R"(,"network_events":)" << o.events << R"(,"nodes":[
      {"name":"tx","address":"10.0.0.1:9000","mode":"guitar",)" << o.nodeExtra << R"(
       "capture":)" << o.capture << R"(,
       "local":[{"id":1,"name":"g","channels":1,"monitor":true,"send":{"stream":1,"to":[{"node":"rx","sink":1}]}}],
       "aoo":)" << o.aoo << R"(},
      {"name":"rx","address":"10.0.0.2:9000",)" << o.nodeExtra << R"("clock_ppm":)" << o.rxPpm << R"(,
       "capture":{"type":"silence","channels":1},
       "receive":[{"sink":1,"input_id":10,"name":"g","channels":1}],
       "aoo":)" << o.aoo << R"(}]})";
    return s.str();
}

tk::Signal outputChannel(const Simulator& sim, const std::string& node, size_t channel = 0) {
    return sim.output(node).toWav(kRate).channels[channel];
}

double toneBetween(const tk::Signal& s, double freq, double fromS, double toS) {
    return tk::toneAmplitude(s, freq, kRate, static_cast<size_t>(fromS * kRate), static_cast<size_t>(toS * kRate));
}

}  // namespace

TEST_CASE("two nodes exchange audio over real AoO") {
    const auto sim = runSpec(parseText(pairScenario(PairOptions().withLink(R"({"base_delay_ms":2.0})"))));

    const tk::Signal remote = outputChannel(*sim, "rx");
    CHECK(toneBetween(remote, 1000.0, 1.0, 3.0) == doctest::Approx(0.5).epsilon(0.02));

    const auto stats = sim->node("rx").session().stats();
    CHECK(stats.rxQueueUnderruns == 0);
    CHECK(stats.blocksDropped == 0);
    CHECK(stats.activeStreams == 1);
    CHECK(sim->network().totals().lostTotal() == 0);
}

TEST_CASE("end-to-end latency is bounded by the jitter buffer plus network and block quantization") {
    const std::string impulses = R"({"type":"impulse","channels":1,"period_frames":9600,"amplitude":0.5})";
    const auto sim = runSpec(parseText(pairScenario(
        PairOptions().withLink(R"({"base_delay_ms":2.0})").withCapture(impulses).withDuration(4.0))));

    // Remote vs the zero-latency local monitor of the sender
    const int64_t lag = tk::bestLag(outputChannel(*sim, "tx"), outputChannel(*sim, "rx"), 4800);
    INFO("lag samples " << lag);
    CHECK(lag >= 480);      // at least the 10 ms jitter buffer
    CHECK(lag <= 48 * 25);  // jitter buffer + network + prefill and block quantization stay under 25 ms
}

TEST_CASE("local monitoring is independent of the network and bit-exact") {
    const auto sim = runSpec(parseText(pairScenario(PairOptions().withLink(R"({"base_delay_ms":30.0,"loss":0.2})"))));
    const tk::Signal local = outputChannel(*sim, "tx");
    const tk::Signal reference = tk::makeSine(1000.0, 0.5, kRate, local.size());
    // Same instant as the capture: no latency, no echo of anything received from the network
    CHECK(tk::maxAbsDiff(reference, local) < 1e-5);
}

TEST_CASE("remote audio is never fed back into the node's own network sends") {
    const std::string text = R"({"schema_version":1,"name":"duplex","seed":2,"duration_s":2.0,
      "default_link":{"base_delay_ms":1.0},
      "nodes":[
        {"name":"a","address":"10.0.0.1:9000","capture":{"type":"sine","channels":1,"frequency_hz":1000,"amplitude":0.5},
         "local":[{"id":1,"name":"a","channels":1,"monitor":true,"send":{"stream":1,"to":[{"node":"b","sink":1}]}}],
         "receive":[{"sink":1,"input_id":10,"name":"b","channels":1}]},
        {"name":"b","address":"10.0.0.2:9000","capture":{"type":"sine","channels":1,"frequency_hz":2000,"amplitude":0.25},
         "local":[{"id":1,"name":"b","channels":1,"monitor":true,"send":{"stream":1,"to":[{"node":"a","sink":1}]}}],
         "receive":[{"sink":1,"input_id":10,"name":"a","channels":1}]}]})";
    const auto sim = runSpec(parseText(text));

    // Each node hears itself plus exactly one copy of the other node; a feedback loop would add more tones
    for (const char* name : {"a", "b"}) {
        const tk::Signal out = outputChannel(*sim, name);
        CHECK(toneBetween(out, 1000.0, 1.0, 2.0) == doctest::Approx(0.5).epsilon(0.03));
        CHECK(toneBetween(out, 2000.0, 1.0, 2.0) == doctest::Approx(0.25).epsilon(0.03));
        CHECK(toneBetween(out, 3000.0, 1.0, 2.0) < 0.01);
    }
}

TEST_CASE("the simulation is reproducible for a given seed") {
    const std::string link = R"({"base_delay_ms":8,"jitter_ms":4,"loss":0.05,"reorder_rate":0.05,"duplicate_rate":0.02})";
    const std::string aoo = R"({"latency_ms":30})";
    const auto a = runSpec(parseText(pairScenario(PairOptions().withLink(link).withAoo(aoo).withDuration(2.0).withSeed(5))));
    const auto b = runSpec(parseText(pairScenario(PairOptions().withLink(link).withAoo(aoo).withDuration(2.0).withSeed(5))));
    const auto c = runSpec(parseText(pairScenario(PairOptions().withLink(link).withAoo(aoo).withDuration(2.0).withSeed(6))));
    CHECK(a->outputHash("rx") == b->outputHash("rx"));
    CHECK(a->outputHash("rx") != c->outputHash("rx"));
    CHECK(a->network().totals().delivered == b->network().totals().delivered);
}

TEST_CASE("packet loss is concealed by AoO retransmission") {
    const auto sim = runSpec(parseText(pairScenario(PairOptions()
        .withLink(R"({"base_delay_ms":2,"jitter_ms":1,"loss":0.03})").withAoo(R"({"latency_ms":30})").withDuration(4.0).withSeed(3))));

    const auto tx = sim->node("tx").session().stats();
    const auto rx = sim->node("rx").session().stats();
    CHECK(sim->network().stats(network::Endpoint::make(10, 0, 0, 1, 9000), network::Endpoint::make(10, 0, 0, 2, 9000))
              .lostRandom > 20);
    CHECK(tx.framesResent > 0);
    CHECK(rx.blocksResent > 0);

    // The tone is still present at almost full level in the steady state
    const tk::Signal remote = outputChannel(*sim, "rx");
    CHECK(toneBetween(remote, 1000.0, 1.0, 4.0) > 0.45);
}

TEST_CASE("jitter within the buffer depth does not disturb the audio") {
    const auto sim = runSpec(parseText(pairScenario(PairOptions()
        .withLink(R"({"base_delay_ms":3,"jitter_ms":6})").withAoo(R"({"latency_ms":20})").withDuration(3.0).withSeed(8))));
    const tk::Signal remote = outputChannel(*sim, "rx");
    CHECK(toneBetween(remote, 1000.0, 1.0, 3.0) == doctest::Approx(0.5).epsilon(0.03));
    CHECK(sim->node("rx").session().stats().blocksDropped == 0);
}

TEST_CASE("clock drift between nodes is compensated without underruns") {
    PairOptions o;
    o.link = R"({"base_delay_ms":2})";
    o.rxPpm = 200.0;
    o.duration = 12.0;
    const auto sim = runSpec(parseText(pairScenario(o)));

    const auto rx = sim->node("rx").session().stats();
    CHECK(rx.rxQueueUnderruns == 0);
    CHECK(rx.jitterBufferFill > 0.05);
    CHECK(rx.jitterBufferFill < 0.95);
    const tk::Signal remote = outputChannel(*sim, "rx");
    // Compensated: rx's samples run 200 ppm fast, so the tone sits 200 ppm low in them
    CHECK(toneBetween(remote, 1000.0 / (1.0 + 200e-6), 10.0, 12.0) > 0.45);
}

TEST_CASE("the relayed clock lets AoO follow the drift of sample clocks that are also the node clocks") {
    // As on the boards: each node's clock comes from the quartz of its own audio, so alone it sees no drift. 200 ppm over
    // 40 s is 8 ms, more than the 5 ms jitter buffer
    const auto run = [](bool sync) {
        PairOptions o;
        o.link = R"({"base_delay_ms":2})";
        o.aoo = R"({"latency_ms":5})";
        o.rxPpm = 200.0;
        o.duration = 40.0;
        o.nodeExtra = std::string(R"("sample_clock":true,"clock_sync":)") + (sync ? "true," : "false,");
        return runSpec(parseText(pairScenario(o)));
    };
    const auto without = run(false);
    const auto with = run(true);
    const auto a = without->node("rx").session().stats();
    const auto b = with->node("rx").session().stats();
    INFO("without: underruns " << a.bufferUnderruns << " overruns " << a.bufferOverruns << " fill " << a.jitterBufferFill
                               << " recentering " << a.recenterPpm << " ppm");
    INFO("with: underruns " << b.bufferUnderruns << " overruns " << b.bufferOverruns << " fill " << b.jitterBufferFill
                            << " recentering " << b.recenterPpm << " ppm");
    // Without it the jitter buffer recentering carries the whole drift (up to its limit, a standing error of 200 / 50 = 4 ms
    // of fill); with it the recentering has nothing left to do
    CHECK(std::abs(a.recenterPpm) > 100.0);
    CHECK(std::abs(b.recenterPpm) < 30.0);
    CHECK(b.bufferUnderruns == 0);
    CHECK(b.bufferOverruns == 0);
    CHECK(b.streamStarts == 1);
    const auto st = with->node("rx").clockStatus();
    CHECK_FALSE(st.isReference);  // tx has the smaller instance
    CHECK(st.locked);
    CHECK(st.ppm == doctest::Approx(-200.0).epsilon(0.05));
    const tk::Signal remote = outputChannel(*with, "rx");
    CHECK(toneBetween(remote, 1000.0 / (1.0 + 200e-6), 36.0, 40.0) > 0.45);
}

TEST_CASE("a network interruption silences the stream and the audio recovers afterwards") {
    PairOptions o;
    o.link = R"({"base_delay_ms":2})";
    o.duration = 6.0;
    o.events = R"([{"at_s":2.0,"from":"tx","to":"rx","both_directions":true,"up":false},
                   {"at_s":3.0,"from":"tx","to":"rx","both_directions":true,"up":true}])";
    const auto sim = runSpec(parseText(pairScenario(o)));

    const tk::Signal remote = outputChannel(*sim, "rx");
    CHECK(toneBetween(remote, 1000.0, 1.0, 2.0) > 0.45);
    CHECK(tk::rms(remote, static_cast<size_t>(2.3 * kRate), static_cast<size_t>(2.9 * kRate)) < 0.01);
    CHECK(toneBetween(remote, 1000.0, 4.5, 6.0) > 0.45);
    CHECK(sim->network().totals().lostLinkDown > 0);
}

TEST_CASE("four musicians are mixed into one node with live gain and mute commands") {
    const auto sim = runSpec(loadFile("four-piece-band.json"));
    const tk::Signal mix = outputChannel(*sim, "mixer");

    // Before the commands (t = 1.0 .. 1.4 s) all four sources are present at their own level
    CHECK(toneBetween(mix, 330.0, 1.0, 1.4) == doctest::Approx(0.2).epsilon(0.04));
    CHECK(toneBetween(mix, 110.0, 1.0, 1.4) == doctest::Approx(0.3).epsilon(0.04));
    CHECK(toneBetween(mix, 880.0, 1.0, 1.4) == doctest::Approx(0.2).epsilon(0.04));
    CHECK(toneBetween(mix, 660.0, 1.0, 1.4) == doctest::Approx(0.2).epsilon(0.04));

    // 1.5 s: bass (input 12) -6 dB; 2.0 s: drums (input 13) muted
    CHECK(toneBetween(mix, 110.0, 2.2, 3.0) == doctest::Approx(0.15).epsilon(0.04));
    CHECK(toneBetween(mix, 880.0, 2.2, 3.0) < 0.005);
    CHECK(toneBetween(mix, 330.0, 2.2, 3.0) == doctest::Approx(0.2).epsilon(0.04));

    REQUIRE(sim->commandResults().size() == 2);
    for (const auto& r : sim->commandResults()) CHECK(r.status == "ok");

    // Every source is its own AoO stream: four active streams at the mixer
    CHECK(sim->node("mixer").session().stats().activeStreams == 4);
}

TEST_CASE("a node refuses to send network audio back out through the routing validator") {
    // A scenario cannot express network->network routing; validate that the runtime guard exists as well
    audiobus::RoutingSpec spec;
    audiobus::InputSpec in;
    in.id = 1;
    in.origin = audiobus::InputOrigin::Network;
    in.sendToNetwork = true;
    spec.inputs = {in};
    CHECK_FALSE(audiobus::validateRouting(spec).ok());
}

TEST_CASE("scenario files run to completion and write all reports") {
    for (const char* file : {"two-nodes.json", "remote-studio.json", "stress.json"}) {
        INFO("scenario " << file);
        const auto sim = runSpec(loadFile(file));
        const std::string dir = (std::filesystem::temp_directory_path() / "jamzero-sim-test" / file).string();
        std::string err;
        REQUIRE_MESSAGE(sim->writeOutputs(dir, true, &err), err);
        CHECK(std::filesystem::exists(dir + "/summary.json"));
        CHECK(std::filesystem::exists(dir + "/trace.json"));
        for (const auto& n : loadFile(file).nodes) {
            CHECK(std::filesystem::exists(dir + "/" + n.name + ".wav"));
            CHECK(std::filesystem::exists(dir + "/" + n.name + ".report.json"));
            CHECK(std::filesystem::exists(dir + "/" + n.name + ".report.csv"));
        }
        // Summary is valid JSON with the expected top-level fields
        const std::string summary = sim->summaryJson();
        CHECK(summary.find("\"output_hash\"") != std::string::npos);
        CHECK(summary.find("host_measured") != std::string::npos);
    }
}

TEST_CASE("stress scenario keeps every stream alive under heavy impairment") {
    const auto sim = runSpec(loadFile("stress.json"));
    const auto stats = sim->node("sink").session().stats();
    // Every stream started once and never stopped (one may be briefly inactive, refilling, at the very last block)
    CHECK(stats.streamStarts == 4);
    CHECK(stats.streamStops == 0);
    CHECK(stats.activeStreams >= 3);
    CHECK(stats.rxQueueUnderruns == 0);
    CHECK(sim->network().totals().lostTotal() > 100);
    const tk::Signal out = outputChannel(*sim, "sink");
    // Each tone is still clearly present during the last seconds despite loss, jitter and drift
    for (int i = 1; i <= 4; ++i) CHECK(toneBetween(out, 200.0 * i, 6.0, 10.0) > 0.08);
}
