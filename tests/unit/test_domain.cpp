#include <doctest.h>

#include <cmath>
#include <limits>

#include "audionode/domain/device.hpp"

using namespace audionode::domain;

namespace {

DeviceState makeState() {
    DeviceState s;
    s.name = "Guitar Node A";
    s.mode = DeviceMode::Guitar;
    s.presets = {{"clean", "Clean"}, {"crunch", "Crunch"}};
    s.presetIndex = 0;
    s.rooms = {{"studio", "Studio"}};
    s.streams = {{1, "guitar", 0.0f, false}, {2, "bass", -3.0f, false}};
    return s;
}

}  // namespace

TEST_CASE("mode names round-trip") {
    for (const auto m : {DeviceMode::Guitar, DeviceMode::Audio, DeviceMode::Monitor, DeviceMode::Jam}) {
        DeviceMode parsed;
        REQUIRE(parseDeviceMode(deviceModeName(m), parsed));
        CHECK(parsed == m);
    }
    DeviceMode dummy;
    CHECK_FALSE(parseDeviceMode("keyboard", dummy));
    CHECK_FALSE(parseDeviceMode(nullptr, dummy));
}

TEST_CASE("commands update the state and publish a new revision") {
    Device d(makeState());
    const auto before = d.snapshot();

    CHECK(d.apply(Command::selectPreset(1)) == CommandStatus::Ok);
    CHECK(d.apply(Command::selectRoom(0)) == CommandStatus::Ok);
    CHECK(d.apply(Command::setVolume(-12.0f)) == CommandStatus::Ok);
    CHECK(d.apply(Command::setMute(true)) == CommandStatus::Ok);
    CHECK(d.apply(Command::setGain(6.0f)) == CommandStatus::Ok);
    CHECK(d.apply(Command::changeMode(DeviceMode::Jam)) == CommandStatus::Ok);
    CHECK(d.apply(Command::setStreamGain(2, -9.0f)) == CommandStatus::Ok);
    CHECK(d.apply(Command::setStreamMute(1, true)) == CommandStatus::Ok);

    const auto now = d.snapshot();
    CHECK(now->presetIndex == 1);
    CHECK(now->roomIndex == 0);
    CHECK(now->volumeDb == -12.0f);
    CHECK(now->muted);
    CHECK(now->inputGainDb == 6.0f);
    CHECK(now->mode == DeviceMode::Jam);
    CHECK(now->findStream(2)->gainDb == -9.0f);
    CHECK(now->findStream(1)->muted);
    CHECK(now->revision == before->revision + 8);

    // Snapshots are immutable: the old one never changes
    CHECK(before->presetIndex == 0);
    CHECK(before->volumeDb == 0.0f);
}

TEST_CASE("invalid commands are rejected without changing the state") {
    Device d(makeState());
    const uint64_t rev = d.snapshot()->revision;

    CHECK(d.apply(Command::selectPreset(5)) == CommandStatus::InvalidArgument);
    CHECK(d.apply(Command::selectPreset(-1)) == CommandStatus::InvalidArgument);
    CHECK(d.apply(Command::selectRoom(3)) == CommandStatus::InvalidArgument);
    CHECK(d.apply(Command::setVolume(std::nanf(""))) == CommandStatus::InvalidArgument);
    CHECK(d.apply(Command::setGain(std::numeric_limits<float>::infinity())) == CommandStatus::InvalidArgument);
    CHECK(d.apply(Command::setStreamGain(99, 0.0f)) == CommandStatus::UnknownStream);
    CHECK(d.apply(Command::setStreamMute(99, true)) == CommandStatus::UnknownStream);
    CHECK(d.snapshot()->revision == rev);
}

TEST_CASE("out of range levels are clamped to the device capabilities") {
    Device d(makeState());
    CHECK(d.apply(Command::setVolume(40.0f)) == CommandStatus::Clamped);
    CHECK(d.snapshot()->volumeDb == d.capabilities().maxVolumeDb);
    CHECK(d.apply(Command::setVolume(-200.0f)) == CommandStatus::Clamped);
    CHECK(d.snapshot()->volumeDb == d.capabilities().minVolumeDb);
    CHECK(d.apply(Command::setStreamGain(1, 100.0f)) == CommandStatus::Clamped);
}

TEST_CASE("unsupported modes are refused") {
    DeviceCapabilities caps;
    caps.supportedModes = 1u << static_cast<unsigned>(DeviceMode::Audio);
    Device d(makeState(), caps);
    CHECK(d.apply(Command::changeMode(DeviceMode::Jam)) == CommandStatus::Unsupported);
    CHECK(d.apply(Command::changeMode(DeviceMode::Audio)) == CommandStatus::Ok);
}

TEST_CASE("listeners observe committed commands only") {
    Device d(makeState());
    int calls = 0;
    CommandType last = CommandType::SetMute;
    float volumeSeen = 0.0f;
    d.addListener([&](const Command& c, const DeviceState& s) {
        ++calls;
        last = c.type;
        volumeSeen = s.volumeDb;
    });
    d.apply(Command::selectPreset(9));  // rejected
    CHECK(calls == 0);
    d.apply(Command::setVolume(-6.0f));
    CHECK(calls == 1);
    CHECK(last == CommandType::SetVolume);
    CHECK(volumeSeen == -6.0f);
}

TEST_CASE("connection state changes publish snapshots only when different") {
    Device d(makeState());
    const uint64_t rev = d.snapshot()->revision;
    d.setConnectionState(ConnectionState::Disconnected);
    CHECK(d.snapshot()->revision == rev);
    d.setConnectionState(ConnectionState::Connected);
    CHECK(d.snapshot()->connection == ConnectionState::Connected);
    CHECK(d.snapshot()->revision == rev + 1);
}
