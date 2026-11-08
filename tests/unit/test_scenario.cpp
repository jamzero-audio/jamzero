#include <doctest.h>

#include <string>

#include "audionode/sim/scenario.hpp"

using namespace audionode::sim;

namespace {

const char* kValid = R"({
  "schema_version": 1, "name": "t", "seed": 7, "duration_s": 1.5,
  "default_link": { "base_delay_ms": 2, "loss": 0.01 },
  "links": [ { "from": "a", "to": "b", "base_delay_ms": 5, "jitter_ms": 1 } ],
  "network_events": [ { "at_s": 0.5, "from": "a", "to": "b", "up": false } ],
  "commands": [ { "at_s": 0.2, "node": "b", "type": "set_stream_gain", "stream": 10, "value": -6 } ],
  "nodes": [
    { "name": "a", "address": "10.0.0.1:9000", "mode": "guitar", "clock_ppm": 25,
      "capture": { "type": "sine", "channels": 1, "frequency_hz": 330, "amplitude": 0.3 },
      "local": [ { "id": 1, "name": "g", "channels": 1, "send": { "stream": 1, "to": [ { "node": "b", "sink": 1 } ] } } ] },
    { "name": "b", "address": "10.0.0.2:9000",
      "receive": [ { "sink": 1, "input_id": 10, "name": "g", "channels": 1, "gain_db": -3 } ] }
  ]
})";

bool parse(const std::string& text, ScenarioSpec& out, std::string& err) {
    return parseScenario(text, ".", out, &err);
}

std::string replace(std::string text, const std::string& from, const std::string& to) {
    const auto pos = text.find(from);
    REQUIRE(pos != std::string::npos);
    return text.replace(pos, from.size(), to);
}

}  // namespace

TEST_CASE("a valid scenario is parsed completely") {
    ScenarioSpec s;
    std::string err;
    REQUIRE_MESSAGE(parse(kValid, s, err), err);
    CHECK(s.name == "t");
    CHECK(s.seed == 7);
    CHECK(s.durationSeconds == 1.5);
    CHECK(s.defaultLink.baseDelayMs == 2.0);
    CHECK(s.defaultLink.lossRate == 0.01);
    REQUIRE(s.links.size() == 2);  // links are bidirectional unless disabled
    CHECK(s.links[0].config.jitterMs == 1.0);
    CHECK(s.links[1].from == "b");
    REQUIRE(s.networkEvents.size() == 1);
    CHECK(s.networkEvents[0].up.has_value());
    CHECK_FALSE(*s.networkEvents[0].up);
    REQUIRE(s.commands.size() == 1);
    CHECK(s.commands[0].command.type == audionode::domain::CommandType::SetStreamGain);
    REQUIRE(s.nodes.size() == 2);
    CHECK(s.nodes[0].clockPpm == 25.0);
    CHECK(s.nodes[0].endpoint.port == 9000);
    CHECK(s.nodes[0].local[0].hasSend);
    CHECK(s.nodes[0].local[0].destinations[0].node == "b");
    CHECK(s.nodes[1].receive[0].gainDb == -3.0f);
    CHECK(s.nodes[1].outputWav == "b.wav");
}

TEST_CASE("unknown keys are rejected with a path-qualified error") {
    ScenarioSpec s;
    std::string err;
    CHECK_FALSE(parse(replace(kValid, "\"seed\": 7", "\"sede\": 7"), s, err));
    CHECK(err.find("sede") != std::string::npos);

    CHECK_FALSE(parse(replace(kValid, "\"amplitude\": 0.3", "\"amplitud\": 0.3"), s, err));
    CHECK(err.find("nodes[0].capture") != std::string::npos);
}

TEST_CASE("type errors and bad values are rejected") {
    ScenarioSpec s;
    std::string err;
    CHECK_FALSE(parse("not json", s, err));
    CHECK_FALSE(parse(replace(kValid, "\"duration_s\": 1.5", "\"duration_s\": \"long\""), s, err));
    CHECK_FALSE(parse(replace(kValid, "10.0.0.1:9000", "10.0.0.300:9000"), s, err));
    CHECK_FALSE(parse(replace(kValid, "10.0.0.1:9000", "garbage"), s, err));
    CHECK_FALSE(parse(replace(kValid, "\"schema_version\": 1", "\"schema_version\": 99"), s, err));
    CHECK_FALSE(parse(replace(kValid, "\"mode\": \"guitar\"", "\"mode\": \"keyboard\""), s, err));
    CHECK_FALSE(parse(replace(kValid, "\"loss\": 0.01", "\"loss\": 1.5"), s, err));
}

TEST_CASE("cross references are validated") {
    ScenarioSpec s;
    std::string err;
    // Destination node does not exist
    CHECK_FALSE(parse(replace(kValid, "\"node\": \"b\", \"sink\": 1", "\"node\": \"zzz\", \"sink\": 1"), s, err));
    // Destination sink is not defined on the receiver
    CHECK_FALSE(parse(replace(kValid, "\"node\": \"b\", \"sink\": 1", "\"node\": \"b\", \"sink\": 5"), s, err));
    // Command targets an unknown node
    CHECK_FALSE(parse(replace(kValid, "\"node\": \"b\", \"type\"", "\"node\": \"q\", \"type\""), s, err));
    // Duplicate node address
    CHECK_FALSE(parse(replace(kValid, "10.0.0.2:9000", "10.0.0.1:9000"), s, err));
    // Channel mismatch between sender and receiver
    CHECK_FALSE(parse(replace(kValid, "\"input_id\": 10, \"name\": \"g\", \"channels\": 1",
                              "\"input_id\": 10, \"name\": \"g\", \"channels\": 2"), s, err));
}

TEST_CASE("missing files are reported") {
    ScenarioSpec s;
    std::string err;
    CHECK_FALSE(loadScenarioFile("does/not/exist.json", s, &err));
    CHECK_FALSE(err.empty());
}
