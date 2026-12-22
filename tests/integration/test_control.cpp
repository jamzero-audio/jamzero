#include <doctest.h>

#include <chrono>
#include <memory>
#include <string>

#include "jamzero/control/codec.hpp"
#include "jamzero/control/control.hpp"
#include "jamzero/dsp/stage_effect.hpp"
#include "jamzero/guitar/effect_table.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/node/node_controller.hpp"
#include "jamzero/node/node_host.hpp"
#include "jamzero/sim/virtual_audio.hpp"
#include "package_fixtures.hpp"

using namespace jamzero;
using control::Error;
using domain::CommandStatus;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;

class TestClock final : public IClock {
public:
    uint64_t nowNs() const noexcept override { return 0; }
    uint64_t cycles() const noexcept override {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
};

class DropTransport final : public network::IPacketTransport {
public:
    void sendPacket(const uint8_t*, uint32_t, const network::Endpoint&) noexcept override {}
};

// A node of the standard test package driven through the control API
struct Rig {
    TestClock clock;
    DropTransport transport;
    sim::SineInput input{1, 220.0, 0.3, kRate};
    sim::CaptureOutput output{2, kRate * 4};
    node::NodeHost host{output, kBlock};
    node::NodeController controller{host, input, transport, clock, {}};
    control::NodeTarget target{host, controller};
    control::Api api{target};

    Rig() {
        network::initAooRuntime(16u << 20);
        testing::PackageBuilder b;
        testing::makeStandardPackage(b);
        std::string error;
        REQUIRE_MESSAGE(controller.importPackage(std::make_shared<config::MemoryFileSource>(b.source), &error), error);
    }
    std::shared_ptr<const domain::DeviceState> state() { return api.state(); }
};

}  // namespace

TEST_CASE("describe lists the modes, the fixed stages and every effect type with keyed parameters") {
    Rig rig;
    const control::Description d = rig.api.describe();
    CHECK(d.protocol == 1);
    CHECK(d.modes.size() == 3);
    REQUIRE(d.fixed.size() == 6);
    CHECK(d.fixed[1].id == "gate");
    REQUIRE(d.fixed[1].params.size() == 5);
    CHECK(d.fixed[1].params[0].key == "reduction");
    CHECK(d.fixed[1].params[1].key == "hard_gate");
    CHECK(d.fixed[1].params[2].key == "threshold");
    CHECK(d.fixed[1].params[3].key == "release");
    CHECK(d.fixed[1].params[4].key == "mains");
    bool sequencer = false;
    for (const auto& t : d.types) {
        CHECK(!t.category.empty());
        for (const auto& p : t.params) {
            CAPTURE(t.id);
            CAPTURE(p.key);
            CHECK(!p.key.empty());
            CHECK(p.min <= p.def);
            CHECK(p.def <= p.max);
        }
        sequencer = sequencer || t.id == "pitch_sequencer";
    }
    CHECK(sequencer);
}

TEST_CASE("every effect and every parameter says what it does, and survives the protocol") {
    Rig rig;
    const control::Description d = rig.api.describe();
    control::Description read;
    const std::string text = control::describeJson(d).dump();
    REQUIRE(control::decodeDescription(control::Json::parse(text), read));
    MESSAGE("describe: " << text.size() << " bytes");
    const auto check = [](const std::vector<control::EffectDescription>& ours, const std::vector<control::EffectDescription>& theirs) {
        REQUIRE(ours.size() == theirs.size());
        for (size_t i = 0; i < ours.size(); ++i) {
            const auto& e = ours[i];
            CAPTURE(e.id);
            CHECK_FALSE(e.description.empty());
            CHECK(theirs[i].description == e.description);
            CHECK(theirs[i].inspiredBy == e.inspiredBy);
            REQUIRE(theirs[i].params.size() == e.params.size());
            for (size_t k = 0; k < e.params.size(); ++k) {
                CAPTURE(e.params[k].key);
                CHECK_FALSE(e.params[k].description.empty());
                CHECK(theirs[i].params[k].description == e.params[k].description);
                CHECK(theirs[i].params[k].hasDefault == e.params[k].hasDefault);
            }
        }
    };
    check(d.fixed, read.fixed);
    check(d.types, read.types);
    CHECK(d.fixed[2].id == "amp");
    CHECK_FALSE(d.fixed[2].params.empty());
    for (const auto& t : d.types) {
        if (t.id == "fuzz_maker") CHECK(t.inspiredBy == "Z.Vex Fuzz Factory");
    }
}

TEST_CASE("every parameter of the state has a key, and every row an address that finds it again") {
    Rig rig;
    const auto s = rig.state();
    REQUIRE(!s->effects.empty());
    for (int row = 0; row < static_cast<int>(s->effects.size()); ++row) {
        const std::string address = control::effectAddress(*s, row);
        CAPTURE(address);
        CHECK(control::findEffect(*s, address) == row);
        for (const auto& p : s->effects[static_cast<size_t>(row)].params) CHECK(!p.key.empty());
    }
}

TEST_CASE("stages are addressed by place and by type, and follow a move") {
    Rig rig;
    // The free place after the last stage is the zone's "add" row
    CHECK(rig.api.setEffectType("pre.1", "pitch_sequencer").ok());
    auto s = rig.state();
    const int seq = control::findEffect(*s, "pre.1");
    REQUIRE(seq >= 0);
    CHECK(s->effects[static_cast<size_t>(seq)].type == "pitch_sequencer");
    CHECK(control::findEffect(*s, "stage:pitch_sequencer") == seq);

    CHECK(rig.api.setParam("pre.1.tempo", 140.0f).ok());
    int row = 0, param = 0;
    s = rig.state();
    REQUIRE(control::findParam(*s, "stage:pitch_sequencer.tempo", row, param));
    CHECK(s->effects[static_cast<size_t>(row)].params[static_cast<size_t>(param)].value == doctest::Approx(140.0f));

    CHECK(rig.api.setEffectType("pre.2", "delay_single").ok());
    CHECK(rig.api.moveEffect("pre.2", -1).ok());
    s = rig.state();
    CHECK(s->effects[static_cast<size_t>(control::findEffect(*s, "pre.1"))].type == "delay_single");
    CHECK(s->effects[static_cast<size_t>(control::findEffect(*s, "pre.2"))].type == "pitch_sequencer");
    CHECK(control::effectAddress(*s, control::findEffect(*s, "stage:pitch_sequencer")) == "pre.2");

    CHECK(rig.api.setEffectType("stage:delay_single", "").ok());  // removed
    CHECK(control::findEffect(*rig.state(), "stage:delay_single") < 0);
}

TEST_CASE("presets by id, fixed parameters by key, and the node's statuses pass through") {
    Rig rig;
    CHECK(rig.api.selectPreset("crunch").ok());
    CHECK(rig.state()->presets[static_cast<size_t>(rig.state()->presetIndex)].id == "crunch");
    CHECK(rig.api.setParam("gate.threshold", -50.0f).ok());
    int row = 0, param = 0;
    auto s = rig.state();
    REQUIRE(control::findParam(*s, "gate.threshold", row, param));
    CHECK(s->effects[static_cast<size_t>(row)].params[static_cast<size_t>(param)].value == doctest::Approx(-50.0f));

    const control::Result loud = rig.api.setVolume(100.0f);
    CHECK(loud.ok());
    CHECK(loud.status == CommandStatus::Clamped);
    CHECK(rig.api.setMode("audio").ok());
    CHECK(rig.api.setMode("jam").ok());  // the former Jam mode is Guitar
    CHECK(rig.state()->mode == domain::DeviceMode::Guitar);
}

TEST_CASE("identifiers that name nothing are refused without reaching the node") {
    Rig rig;
    const uint64_t revision = rig.state()->revision;
    CHECK(rig.api.selectPreset("nope").error == Error::UnknownId);
    CHECK(rig.api.selectRoom("").error == Error::UnknownId);
    CHECK(rig.api.setMode("karaoke").error == Error::UnknownId);
    CHECK(rig.api.playTrack("tracks/none.mp3").error == Error::UnknownId);
    for (const char* bad : {"amp.nope", "gate", "gate.", ".threshold", "pre.0.tempo", "pre.x.tempo", "pre.1000.tempo", "stage:.tempo",
                            "stage:pitch_sequencer.tempo", "post.1.tempo"}) {
        CAPTURE(bad);
        CHECK(rig.api.setParam(bad, 1.0f).error == Error::UnknownId);
    }
    CHECK(rig.api.enableEffect("cabinet", true).error == Error::UnknownId);
    CHECK(rig.api.moveEffect("pre.9", 1).error == Error::UnknownId);
    CHECK(rig.state()->revision == revision);
}

TEST_CASE("a type this build leaves out is in no list and no command") {
    Rig rig;
    const control::Description d = rig.api.describe();
    bool fuzz = false;
    for (const auto& t : d.types) fuzz = fuzz || t.id == "fuzz_maker";
    CHECK(fuzz == dsp::stageTypeBuilt(dsp::StageType::FuzzMaker));
    if (!dsp::stageTypeBuilt(dsp::StageType::FuzzMaker)) {
        CHECK(guitar::stageTypeFromId("fuzz_maker") == dsp::StageType::None);
        CHECK_FALSE(rig.api.setEffectType("pre.1", "fuzz_maker").ok());
    }
}
