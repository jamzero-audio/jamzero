#pragma once

#include <doctest.h>

#include <chrono>
#include <memory>
#include <string>

#include "jamzero/control/session.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/node/node_controller.hpp"
#include "jamzero/node/node_host.hpp"
#include "jamzero/sim/virtual_audio.hpp"
#include "package_fixtures.hpp"

namespace jamzero::testing {

inline constexpr uint32_t kRate = 48000;
inline constexpr uint32_t kBlock = 64;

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

// A node of the standard package and its control API; sessions are made per test
struct ControlRig {
    TestClock clock;
    DropTransport transport;
    sim::SineInput input{1, 220.0, 0.3, kRate};
    sim::CaptureOutput output{2, kRate * 4};
    node::NodeHost host{output, kBlock};
    node::NodeController controller{host, input, transport, clock, {}};
    control::NodeTarget target{host, controller};
    control::Api api{target};
    control::AuthGuard guard;
    control::SessionConfig config;

    ControlRig() {
        network::initAooRuntime(16u << 20);
        PackageBuilder b;
        makeStandardPackage(b);
        std::string error;
        REQUIRE_MESSAGE(controller.importPackage(std::make_shared<config::MemoryFileSource>(b.source), &error), error);
        config.firmware = "test";
    }
};


// Every field the UI reads must survive the trip through JSON
inline void checkSame(const domain::DeviceState& a, const domain::DeviceState& b) {
    CHECK(a.playerName == b.playerName);
    CHECK(a.roomsEditable == b.roomsEditable);
    CHECK(a.mode == b.mode);
    REQUIRE(a.presets.size() == b.presets.size());
    for (size_t i = 0; i < a.presets.size(); ++i) {
        CHECK(a.presets[i].id == b.presets[i].id);
        CHECK(a.presets[i].name == b.presets[i].name);
        CHECK(a.presets[i].folder == b.presets[i].folder);
    }
    CHECK(a.presetIndex == b.presetIndex);
    REQUIRE(a.rooms.size() == b.rooms.size());
    for (size_t i = 0; i < a.rooms.size(); ++i) {
        CHECK(a.rooms[i].id == b.rooms[i].id);
        CHECK(a.rooms[i].name == b.rooms[i].name);
        CHECK(a.rooms[i].code == b.rooms[i].code);
        CHECK(a.rooms[i].localName == b.rooms[i].localName);
    }
    CHECK(a.roomIndex == b.roomIndex);
    CHECK(a.connection == b.connection);
    CHECK(a.volumeDb == b.volumeDb);
    CHECK(a.muted == b.muted);
    CHECK(a.inputGainDb == b.inputGainDb);
    REQUIRE(a.streams.size() == b.streams.size());
    for (size_t i = 0; i < a.streams.size(); ++i) {
        CHECK(a.streams[i].id == b.streams[i].id);
        CHECK(a.streams[i].name == b.streams[i].name);
        CHECK(a.streams[i].gainDb == b.streams[i].gainDb);
        CHECK(a.streams[i].muted == b.streams[i].muted);
        CHECK(a.streams[i].remote == b.streams[i].remote);
        CHECK(a.streams[i].present == b.streams[i].present);
    }
    REQUIRE(a.effects.size() == b.effects.size());
    for (size_t i = 0; i < a.effects.size(); ++i) {
        const auto& x = a.effects[i];
        const auto& y = b.effects[i];
        CAPTURE(x.id);
        CHECK(x.id == y.id);
        CHECK(x.name == y.name);
        CHECK(x.type == y.type);
        CHECK(x.slot == y.slot);
        CHECK(x.toggleable == y.toggleable);
        CHECK(x.enabled == y.enabled);
        CHECK(x.mainParams == y.mainParams);
        CHECK(x.zone == y.zone);
        CHECK(x.position == y.position);
        CHECK(x.stepCountParam == y.stepCountParam);
        CHECK(x.firstStepParam == y.firstStepParam);
        REQUIRE(x.params.size() == y.params.size());
        for (size_t k = 0; k < x.params.size(); ++k) {
            CHECK(x.params[k].key == y.params[k].key);
            CHECK(x.params[k].name == y.params[k].name);
            CHECK(x.params[k].unit == y.params[k].unit);
            CHECK(x.params[k].min == y.params[k].min);
            CHECK(x.params[k].max == y.params[k].max);
            CHECK(x.params[k].step == y.params[k].step);
            CHECK(x.params[k].value == y.params[k].value);
            CHECK(x.params[k].labels == y.params[k].labels);
        }
    }
    REQUIRE(a.effectTypes.size() == b.effectTypes.size());
    for (size_t i = 0; i < a.effectTypes.size(); ++i) {
        CHECK(a.effectTypes[i].id == b.effectTypes[i].id);
        CHECK(a.effectTypes[i].name == b.effectTypes[i].name);
        CHECK(a.effectTypes[i].category == b.effectTypes[i].category);
        CHECK(a.effectTypes[i].categoryName == b.effectTypes[i].categoryName);
        CHECK(a.effectTypes[i].model == b.effectTypes[i].model);
    }
    CHECK(a.presetModified == b.presetModified);
    CHECK(a.presetsWritable == b.presetsWritable);
    REQUIRE(a.models.size() == b.models.size());
    for (size_t i = 0; i < a.models.size(); ++i) {
        CHECK(a.models[i].path == b.models[i].path);
        CHECK(a.models[i].name == b.models[i].name);
        CHECK(a.models[i].folder == b.models[i].folder);
    }
    CHECK(a.cabinets.size() == b.cabinets.size());
    CHECK(a.modelPath == b.modelPath);
    CHECK(a.cabinetPath == b.cabinetPath);
    REQUIRE(a.tracks.size() == b.tracks.size());
    for (size_t i = 0; i < a.tracks.size(); ++i) {
        CHECK(a.tracks[i].id == b.tracks[i].id);
        CHECK(a.tracks[i].name == b.tracks[i].name);
        CHECK(a.tracks[i].folder == b.tracks[i].folder);
        CHECK(a.tracks[i].recording == b.tracks[i].recording);
    }
    CHECK(a.player == b.player);
    CHECK(a.recorder == b.recorder);
    CHECK(a.tuner == b.tuner);
}


}  // namespace jamzero::testing
