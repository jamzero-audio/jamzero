#include <doctest.h>

#include <chrono>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "jamzero/control/codec.hpp"
#include "jamzero/control/session.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/node/node_controller.hpp"
#include "jamzero/node/node_host.hpp"
#include "jamzero/sim/virtual_audio.hpp"
#include "control_fixtures.hpp"

using namespace jamzero;
using jamzero::testing::ControlRig;
using jamzero::testing::checkSame;
using json = jamzero::control::Json;
using control::Session;
using domain::CommandStatus;

namespace {
constexpr uint32_t kLan = 0xC0A80105;     // 192.168.1.5
constexpr uint32_t kPublic = 0x08080808;  // 8.8.8.8
}  // namespace

namespace {

// Sends lines through a session and parses what comes back
std::vector<json> send(Session& s, const std::vector<std::string>& lines, double now = 0.0, bool* open = nullptr) {
    std::vector<std::string> out;
    const bool keep = s.handle(lines, out, now);
    if (open) *open = keep;
    std::vector<json> parsed;
    for (const auto& line : out) parsed.push_back(json::parse(line));
    return parsed;
}

json call(Session& s, const std::string& method, json params = json::object(), int id = 1) {
    const auto r = send(s, {json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}.dump()});
    REQUIRE(r.size() == 1);
    return r[0];
}

std::string errorName(const json& reply) { return reply.contains("error") ? reply["error"]["data"]["name"].get<std::string>() : ""; }

}  // namespace

TEST_CASE("lines are split, partial ones kept, oversized ones close the connection") {
    control::LineReader reader(16);
    std::vector<std::string> lines;
    CHECK(reader.feed("{\"a\":1}\n{\"b\"", 12, lines));
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == "{\"a\":1}");
    CHECK(reader.feed(":2}\r\n\n", 6, lines));
    REQUIRE(lines.size() == 2);
    CHECK(lines[1] == "{\"b\":2}");
    const std::string longLine(17, 'x');
    CHECK_FALSE(reader.feed(longLine.data(), longLine.size(), lines));
}

TEST_CASE("local addresses only without a password") {
    CHECK(control::isLocalAddress(0x7F000001));  // 127.0.0.1
    CHECK(control::isLocalAddress(0x0A000001));
    CHECK(control::isLocalAddress(0xAC100001));  // 172.16.0.1
    CHECK_FALSE(control::isLocalAddress(0xAC200001));  // 172.32.0.1
    CHECK(control::isLocalAddress(kLan));
    CHECK(control::isLocalAddress(0xA9FE0102));  // 169.254.1.2
    CHECK_FALSE(control::isLocalAddress(kPublic));
    ControlRig rig;
    CHECK(Session(rig.api, rig.config, rig.guard, kLan).admitted(0.0));
    CHECK_FALSE(Session(rig.api, rig.config, rig.guard, kPublic).admitted(0.0));
    rig.config.password = "secret";
    CHECK(Session(rig.api, rig.config, rig.guard, kPublic).admitted(0.0));
}

TEST_CASE("hello, describe, state.get and commands by identifier") {
    ControlRig rig;
    Session s(rig.api, rig.config, rig.guard, kLan);
    const json hello = call(s, "hello", {{"protocol", 1}, {"client", "test"}});
    CHECK(hello["result"]["protocol"] == 1);
    CHECK(hello["result"]["password"] == false);
    CHECK(hello["result"]["authorized"] == true);

    const json d = call(s, "describe");
    CHECK(d["result"]["modes"].size() == 3);
    CHECK(d["result"]["fixed"][1]["params"][2]["key"] == "threshold");

    CHECK(call(s, "preset.select", {{"id", "crunch"}})["result"]["status"] == "ok");
    CHECK(call(s, "param.set", {{"param", "gate.threshold"}, {"value", -40}})["result"]["status"] == "ok");
    CHECK(call(s, "volume.set", {{"db", 100}})["result"]["status"] == "clamped");
    CHECK(call(s, "effect.set_type", {{"effect", "pre.1"}, {"type", "pitch_sequencer"}})["result"]["status"] == "ok");

    const json st = call(s, "state.get")["result"];
    CHECK(st["revision"].get<uint64_t>() > 0);
    CHECK(st["state"]["preset"] == "crunch");
    CHECK(st["state"]["modified"] == true);
    bool found = false;
    for (const auto& e : st["state"]["effects"]) {
        if (e["address"] == "gate") CHECK(e["params"][2]["value"].get<double>() == doctest::Approx(-40.0));
        if (e["address"] == "pre.1") {
            found = true;
            CHECK(e["type"] == "pitch_sequencer");
            CHECK(e["steps"]["count"] == "steps");
        }
    }
    CHECK(found);
    CHECK(st["state"]["library"].is_object());
    CHECK(st["state"]["tuner"]["active"] == false);

    CHECK(call(s, "effect.set_type", {{"effect", "pre.1"}, {"type", nullptr}})["result"]["status"] == "ok");
}

TEST_CASE("malformed requests get JSON-RPC errors and never reach the node") {
    ControlRig rig;
    Session s(rig.api, rig.config, rig.guard, kLan);
    const uint64_t revision = rig.api.state()->revision;
    auto r = send(s, {"not json", "[1,2]", R"({"id":3,"method":"hello"})", R"({"jsonrpc":"2.0","id":4,"method":5})"});
    REQUIRE(r.size() == 4);
    CHECK(r[0]["error"]["code"] == -32700);
    CHECK(r[0]["id"].is_null());
    CHECK(r[1]["error"]["code"] == -32600);
    CHECK(r[2]["error"]["code"] == -32600);
    CHECK(r[2]["id"] == 3);
    CHECK(r[3]["error"]["code"] == -32600);

    CHECK(call(s, "volume.mute")["error"]["code"] == -32601);
    CHECK(call(s, "volume.set", {{"db", "loud"}})["error"]["code"] == -32602);
    CHECK(call(s, "volume.set", json::array({1}))["error"]["code"] == -32602);
    CHECK(call(s, "effect.move", {{"effect", "pre.1"}, {"delta", 3}})["error"]["code"] == -32602);
    CHECK(call(s, "subscribe", {{"topics", {"state", "everything"}}})["error"]["code"] == -32602);
    CHECK(errorName(call(s, "preset.select", {{"id", "nope"}})) == "unknown_id");
    CHECK(errorName(call(s, "param.set", {{"param", "amp.nope"}, {"value", 1}})) == "unknown_id");
    CHECK(errorName(call(s, "mode.set", {{"mode", "karaoke"}})) == "unknown_id");
    CHECK(rig.api.state()->revision == revision);

    // A notification (no id) is executed but not answered
    CHECK(send(s, {R"({"jsonrpc":"2.0","method":"mute.set","params":{"muted":true}})"}).empty());
    CHECK(rig.api.state()->muted);
}

TEST_CASE("a password is required first, and wrong ones lock the address") {
    ControlRig rig;
    rig.config.password = "correct horse";
    Session s(rig.api, rig.config, rig.guard, kPublic);
    CHECK(call(s, "hello")["result"]["password"] == true);
    CHECK(errorName(call(s, "state.get")) == "unauthorized");
    CHECK(errorName(call(s, "volume.set", {{"db", -10}})) == "unauthorized");
    CHECK(errorName(call(s, "auth", {{"password", "correct hors"}})) == "unauthorized");
    CHECK(call(s, "auth", {{"password", "correct horse"}})["result"]["authorized"] == true);
    CHECK(call(s, "state.get").contains("result"));

    Session t(rig.api, rig.config, rig.guard, kPublic + 1);
    bool open = true;
    for (int i = 0; i < control::AuthGuard::kMaxFailures; ++i) {
        const auto r = send(t, {R"({"jsonrpc":"2.0","id":1,"method":"auth","params":{"password":"guess"}})"}, 1.0, &open);
        CHECK(errorName(r[0]) == "unauthorized");
    }
    CHECK_FALSE(open);  // the fifth wrong one closes the connection
    CHECK_FALSE(Session(rig.api, rig.config, rig.guard, kPublic + 1).admitted(5.0));
    CHECK(Session(rig.api, rig.config, rig.guard, kPublic + 1).admitted(11.5));
    CHECK(Session(rig.api, rig.config, rig.guard, kPublic).admitted(5.0));  // other addresses are not affected
}

TEST_CASE("values for one parameter in one read are merged, the last one applied") {
    ControlRig rig;
    Session s(rig.api, rig.config, rig.guard, kLan);
    std::vector<std::string> lines;
    for (int i = 0; i < 20; ++i) {
        lines.push_back(json{{"jsonrpc", "2.0"}, {"id", i}, {"method", "param.set"}, {"params", {{"param", "gate.threshold"}, {"value", -80 + i}}}}.dump());
    }
    lines.push_back(R"({"jsonrpc":"2.0","id":99,"method":"param.set","params":{"param":"eq.low","value":3}})");
    const uint64_t before = rig.api.state()->revision;
    const auto r = send(s, lines);
    REQUIRE(r.size() == 21);
    CHECK(r[0]["result"]["merged"] == true);
    CHECK(r[19]["result"].contains("merged") == false);
    CHECK(r[20]["result"]["status"] == "ok");
    const auto st = rig.api.state();
    CHECK(st->revision - before <= 2);  // two commands reached the node, not 21
    int row = 0, param = 0;
    REQUIRE(control::findParam(*st, "gate.threshold", row, param));
    CHECK(st->effects[static_cast<size_t>(row)].params[static_cast<size_t>(param)].value == doctest::Approx(-61.0f));
}

TEST_CASE("subscribers get the state on a change, at most 10 a second, with its revision") {
    ControlRig rig;
    Session s(rig.api, rig.config, rig.guard, kLan);
    std::vector<std::string> out;
    s.poll(out, 0.0);
    CHECK(out.empty());  // nothing subscribed
    CHECK(call(s, "subscribe", {{"topics", {"state", "health"}}})["result"]["topics"].size() == 2);
    s.poll(out, 0.0);
    REQUIRE(out.size() == 2);  // the current state and health at once
    json first = json::parse(out[0]);
    CHECK(first["method"] == "state");
    CHECK(first["params"]["state"].contains("library"));
    CHECK(json::parse(out[1])["method"] == "health");
    out.clear();

    s.poll(out, 0.05);
    CHECK(out.empty());  // no change
    rig.api.setVolume(-12.0f);
    s.poll(out, 0.05);
    CHECK(out.empty());  // too soon after the last
    s.poll(out, 0.11);
    REQUIRE(out.size() == 1);
    const json next = json::parse(out[0]);
    CHECK(next["params"]["state"]["volume_db"].get<double>() == doctest::Approx(-12.0));
    CHECK(next["params"]["revision"].get<uint64_t>() == rig.api.state()->revision);
    CHECK_FALSE(next["params"]["state"].contains("library"));  // unchanged lists are not sent again
    out.clear();
    s.poll(out, 1.2);
    REQUIRE(out.size() == 1);  // health once a second
    CHECK(json::parse(out[0])["method"] == "health");
}

TEST_CASE("screen.turn needs a device with a screen of its own, and the state says whether it has one") {
    ControlRig rig;
    Session s(rig.api, rig.config, rig.guard, kLan);
    std::vector<std::string> out;
    s.handle({R"({"jsonrpc":"2.0","id":1,"method":"state.get"})", R"({"jsonrpc":"2.0","id":2,"method":"screen.turn","params":{"turned":true}})",
              R"({"jsonrpc":"2.0","id":3,"method":"screen.turn","params":{"turned":"yes"}})"},
             out, 0.0);
    REQUIRE(out.size() == 3);
    const json state = json::parse(out[0])["result"]["state"];
    CHECK(state["screen_turnable"] == false);
    CHECK(state["screen_turned"] == false);
    CHECK(json::parse(out[1])["error"]["data"]["name"] == "unsupported");  // the rig has no screen
    CHECK(json::parse(out[2])["error"]["code"] == -32602);                 // turned must be true or false
}

TEST_CASE("any method with parameters of any type is answered, never thrown") {
    ControlRig rig;
    Session s(rig.api, rig.config, rig.guard, kLan);
    const char* methods[] = {"hello", "auth", "describe", "state.get", "subscribe", "mode.set", "preset.select", "room.select",
                             "volume.set", "mute.set", "gain.set", "stream.set", "effect.enable", "param.set", "effect.set_type",
                             "effect.move", "preset.import", "preset.clone", "model.set", "cabinet.set", "track.play", "track.seek", "tuner.set",
                             "track.loop", "record.start", "record.stop", "track.rename", "track.delete", "screen.turn"};
    const json values[] = {nullptr, true, -1, 1e300, 5e9, "x", json::array({1, "a"}), json::object({{"k", 1}})};
    const char* keys[] = {"mode", "id", "db", "muted", "effect", "enabled", "param", "value", "type", "delta", "name", "path", "ms",
                          "active", "preset", "topics", "password", "gain_db", "loop", "turned"};
    for (const char* method : methods) {
        for (const json& v : values) {
            json params = json::object();
            for (const char* k : keys) params[k] = v;
            for (const json& id : {json(1), json("a"), json(nullptr), json::array()}) {
                const json req{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}};
                CAPTURE(req.dump());
                std::vector<std::string> out;
                CHECK_NOTHROW(s.handle({req.dump()}, out, 0.0));
                CHECK(out.size() == 1);
            }
        }
    }
    std::vector<std::string> out;
    const std::string deep = std::string(30000, '[') + std::string(30000, ']');
    CHECK_NOTHROW(s.handle({deep, R"({"jsonrpc":"2.0","id":{"a":[1]},"method":"hello"})", "\xff\xfe", "{}", "null"}, out, 0.0));
    CHECK(out.size() == 5);
}


TEST_CASE("the state survives the trip through JSON, and UI commands become requests by identifier") {
    ControlRig rig;
    CHECK(rig.api.setEffectType("pre.1", "pitch_sequencer").ok());
    CHECK(rig.api.setEffectType("post.1", "reverb").ok());
    CHECK(rig.api.setStreamGain(rig.api.state()->streams.at(0).id, -6.0f).ok());
    const auto original = rig.api.state();

    control::Description described;
    REQUIRE(control::decodeDescription(json::parse(control::describeJson(rig.api.describe()).dump()), described));
    domain::DeviceState decoded;
    decoded.effectTypes = control::effectTypes(described);
    REQUIRE(control::decodeState(json::parse(control::stateJson(*original).dump()), decoded));
    checkSame(*original, decoded);
    CHECK(described.capabilities.supportedModes == rig.target.capabilities().supportedModes);
    CHECK(described.capabilities.maxVolumeDb == rig.target.capabilities().maxVolumeDb);

    // A UI command on the decoded state, sent as a request, acts on the node like the command itself
    Session s(rig.api, rig.config, rig.guard, kLan);
    const auto run = [&](const domain::Command& c) {
        std::string method;
        json params;
        REQUIRE(control::encodeCommand(decoded, c, method, params));
        const json reply = call(s, method, params);
        domain::DeviceState next = decoded;
        REQUIRE(control::decodeState(call(s, "state.get")["result"]["state"], next));
        decoded = next;
        return control::decodeStatus(reply);
    };
    int seq = -1;
    for (size_t i = 0; i < decoded.effects.size(); ++i) {
        if (decoded.effects[i].type == "pitch_sequencer") seq = static_cast<int>(i);
    }
    REQUIRE(seq >= 0);
    const int tempo = 0;
    REQUIRE(decoded.effects[static_cast<size_t>(seq)].params[tempo].key == "tempo");
    CHECK(run(domain::Command::setEffectParam(seq, tempo, 150.0f)) == CommandStatus::Ok);
    CHECK(rig.api.state()->effects[static_cast<size_t>(seq)].params[tempo].value == doctest::Approx(150.0f));
    CHECK(run(domain::Command::moveEffect(seq, 1)) == CommandStatus::Ok);  // to the other side of the amp
    CHECK(run(domain::Command::setVolume(99.0f)) == CommandStatus::Clamped);
    CHECK(run(domain::Command::selectPreset(1)) == CommandStatus::Ok);
    CHECK(rig.api.state()->presetIndex == 1);
    CHECK(run(domain::Command::changeMode(domain::DeviceMode::Monitor)) == CommandStatus::Ok);
    CHECK(decoded.effects.empty());
    decoded.effectTypes.clear();  // a node without a guitar chain lists no types (a client does the same)
    checkSame(*rig.api.state(), decoded);

    // Indices that name nothing are not sent
    std::string method;
    json params;
    CHECK_FALSE(control::encodeCommand(decoded, domain::Command::selectPreset(99), method, params));
    CHECK_FALSE(control::encodeCommand(decoded, domain::Command::setEffectParam(99, 0, 1.0f), method, params));
    CHECK(control::decodeStatus(json::parse(R"({"error":{"data":{"name":"unknown_stream"}}})")) == CommandStatus::UnknownStream);
    CHECK(control::decodeStatus(json::parse(R"({"error":{"data":{"name":"overloaded"}}})")) == CommandStatus::Overloaded);
    CHECK(std::string(control::errorName(control::Result::from(CommandStatus::Overloaded).error)) == "overloaded");
    CHECK(control::decodeStatus(json::parse("42")) == CommandStatus::Failed);

    // Decoding whatever a peer sends never throws
    for (const char* text : {"null", "[]", R"({"mode":5,"effects":[{"params":[{"min":"x"}],"address":"pre.x"}],"presets":7})",
                             R"({"library":{"models":[1,{"path":2}]},"player":{"track":[]},"tuner":"x"})"}) {
        domain::DeviceState d;
        CHECK_NOTHROW(control::decodeState(json::parse(text), d));
        control::Description desc;
        CHECK_NOTHROW(control::decodeDescription(json::parse(text), desc));
    }
}

TEST_CASE("a missing card reaches a remote screen") {
    domain::DeviceState device, remote;
    device.recorder.cardMissing = true;
    REQUIRE(control::decodeState(json::parse(control::stateJson(device).dump()), remote));
    CHECK(remote.recorder.cardMissing);
}

TEST_CASE("recording, loop, rename and delete over JSON-RPC; the player topic carries the recorder") {
    ControlRig rig;
    Session s(rig.api, rig.config, rig.guard, kLan);
    int next = 1;
    auto call = [&](const std::string& method, json params = json::object()) {
        std::vector<std::string> out;
        s.handle({json{{"jsonrpc", "2.0"}, {"id", next++}, {"method", method}, {"params", params}}.dump()}, out, 0.0);
        REQUIRE(out.size() == 1);
        return json::parse(out[0]);
    };
    CHECK(call("subscribe", {{"topics", {"player", "state"}}})["result"].is_object());
    std::vector<std::string> out;
    s.poll(out, 0.0);
    out.clear();

    CHECK(call("track.loop", {{"loop", true}})["result"]["status"] == "ok");
    CHECK(call("record.start")["result"]["status"] == "ok");
    for (int i = 0; i < 40; ++i) {
        rig.host.processAudioBlock();
        rig.controller.service();
    }
    s.poll(out, 1.0);
    bool sawRecording = false;
    for (const auto& line : out) {
        const json n = json::parse(line);
        if (n["method"] == "player") {
            sawRecording = n["params"]["recorder"]["recording"] == true && n["params"]["recorder"]["path"] == "recordings/rec-001.wav";
            CHECK(n["params"]["loop"] == true);
        }
    }
    CHECK(sawRecording);
    CHECK(call("record.stop")["result"]["status"] == "ok");
    const json state = call("state.get")["result"]["state"];
    bool listed = false;
    for (const auto& t : state["library"]["tracks"]) {
        if (t["id"] == "recordings/rec-001.wav") listed = t["recording"] == true && t["folder"] == "recordings";
    }
    CHECK(listed);
    CHECK(call("track.rename", {{"id", "recordings/rec-001.wav"}, {"name", "First take"}})["result"]["status"] == "ok");
    CHECK(call("track.rename", {{"id", "recordings/rec-001.wav"}, {"name", "x"}})["error"]["data"]["name"] == "unknown_id");
    CHECK(call("track.rename", {{"id", "recordings/First take.wav"}, {"name", "../up"}})["error"]["data"]["name"] == "invalid_argument");
    CHECK(call("track.rename", {{"id", "recordings/First take.wav"}})["error"]["code"] == -32602);
    CHECK(call("track.delete", {{"id", "recordings/First take.wav"}})["result"]["status"] == "ok");
    CHECK(call("track.delete", {{"id", "recordings/First take.wav"}})["error"]["data"]["name"] == "unknown_id");
}
