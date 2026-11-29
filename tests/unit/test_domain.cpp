#include <doctest.h>

#include <cmath>
#include <limits>

#include "jamzero/domain/device.hpp"

using namespace jamzero::domain;

namespace {

DeviceState makeState() {
    DeviceState s;
    s.playerName = "Guitar Node A";
    s.mode = DeviceMode::Guitar;
    s.presets = {{"clean", "Clean", ""}, {"crunch", "Crunch", ""}};
    s.presetIndex = 0;
    s.rooms = {{"studio", "Studio", "", ""}};
    s.streams = {{1, "guitar", 0.0f, false, false}, {2, "bass", -3.0f, false, true}};
    return s;
}

}  // namespace

TEST_CASE("mode names round-trip") {
    for (const auto m : {DeviceMode::Guitar, DeviceMode::Audio, DeviceMode::Monitor}) {
        DeviceMode parsed;
        REQUIRE(parseDeviceMode(deviceModeName(m), parsed));
        CHECK(parsed == m);
    }
    DeviceMode dummy;
    CHECK_FALSE(parseDeviceMode("keyboard", dummy));
    // The former Jam mode reads as Guitar (older packages and saved settings)
    REQUIRE(parseDeviceMode("jam", dummy));
    CHECK(dummy == DeviceMode::Guitar);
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
    CHECK(d.apply(Command::changeMode(DeviceMode::Monitor)) == CommandStatus::Ok);
    CHECK(d.apply(Command::setStreamGain(2, -9.0f)) == CommandStatus::Ok);
    CHECK(d.apply(Command::setStreamMute(1, true)) == CommandStatus::Ok);

    const auto now = d.snapshot();
    CHECK(now->presetIndex == 1);
    CHECK(now->roomIndex == 0);
    CHECK(now->volumeDb == -12.0f);
    CHECK(now->muted);
    CHECK(now->inputGainDb == 6.0f);
    CHECK(now->mode == DeviceMode::Monitor);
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
    CHECK(d.apply(Command::changeMode(DeviceMode::Monitor)) == CommandStatus::Unsupported);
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

namespace {

std::vector<EffectState> makeEffects() {
    EffectState gate{"gate", "Noise gate", "", false, true, false, {{"Threshold", "dB", -100.0f, 0.0f, 1.0f, -50.0f, {}, "threshold"}}};
    EffectState trim{"trim", "Input trim", "", false, false, true, {{"Level", "dB", -24.0f, 24.0f, 1.0f, 0.0f, {}, "level"}}};
    return {gate, trim};
}

}  // namespace

TEST_CASE("effect commands edit the effects and mark the preset modified") {
    Device d(makeState());
    d.setEffects(makeEffects());
    CHECK_FALSE(d.snapshot()->presetModified);

    CHECK(d.apply(Command::setEffectEnabled(0, true)) == CommandStatus::Ok);
    CHECK(d.snapshot()->effects[0].enabled);
    CHECK(d.snapshot()->presetModified);

    d.setEffects(makeEffects());  // loading a preset clears the flag
    CHECK_FALSE(d.snapshot()->presetModified);
    CHECK(d.apply(Command::setEffectParam(0, 0, -62.0f)) == CommandStatus::Ok);
    CHECK(d.snapshot()->effects[0].params[0].value == -62.0f);
    CHECK(d.snapshot()->presetModified);
}

TEST_CASE("effect commands clamp and reject bad arguments") {
    Device d(makeState());
    d.setEffects(makeEffects());
    CHECK(d.apply(Command::setEffectParam(0, 0, 5.0f)) == CommandStatus::Clamped);
    CHECK(d.snapshot()->effects[0].params[0].value == 0.0f);
    CHECK(d.apply(Command::setEffectParam(0, 0, std::numeric_limits<float>::quiet_NaN())) == CommandStatus::InvalidArgument);
    CHECK(d.apply(Command::setEffectParam(0, 3, 0.0f)) == CommandStatus::InvalidArgument);
    CHECK(d.apply(Command::setEffectParam(5, 0, 0.0f)) == CommandStatus::InvalidArgument);
    CHECK(d.apply(Command::setEffectParam(-1, 0, 0.0f)) == CommandStatus::InvalidArgument);
    CHECK(d.apply(Command::setEffectEnabled(7, true)) == CommandStatus::InvalidArgument);
    CHECK(d.apply(Command::setEffectEnabled(1, false)) == CommandStatus::Unsupported);  // trim is always in the chain
    CHECK(d.snapshot()->effects[1].enabled);
}

TEST_CASE("effect commands fail without effects and save commands need the controller") {
    Device d(makeState());
    CHECK(d.apply(Command::setEffectEnabled(0, true)) == CommandStatus::InvalidArgument);
    CHECK(d.apply(Command::savePreset()) == CommandStatus::Unsupported);
    CHECK(d.apply(Command::clonePreset("x")) == CommandStatus::Unsupported);
    CHECK_FALSE(d.snapshot()->presetModified);
}

TEST_CASE("setPresets replaces the preset list") {
    Device d(makeState());
    d.setPresets({{"clean", "Clean", ""}, {"crunch", "Crunch", ""}, {"lead", "Lead", ""}}, 2);
    CHECK(d.snapshot()->presets.size() == 3);
    CHECK(d.snapshot()->presetIndex == 2);
}

TEST_CASE("Track commands belong to the node controller and the player state is published once per change") {
    Device device(makeState());
    CHECK(Command::playTrack(3).type == CommandType::PlayTrack);
    CHECK(Command::playTrack(3).index == 3);
    CHECK(std::string(commandTypeName(CommandType::StopTrack)) == "StopTrack");
    CHECK(device.apply(Command::playTrack(0)) == CommandStatus::Unsupported);
    CHECK(device.apply(Command::stopTrack()) == CommandStatus::Unsupported);
    CHECK(Command::seekTrack(2500).type == CommandType::SeekTrack);
    CHECK(Command::seekTrack(2500).index == 2500);
    CHECK(std::string(commandTypeName(CommandType::SeekTrack)) == "SeekTrack");
    CHECK(device.apply(Command::seekTrack(0)) == CommandStatus::Unsupported);

    device.setTracks({{"tracks/a.mp3", "a", "tracks", false}, {"tracks/b.mp3", "b", "tracks", false}});
    CHECK(device.snapshot()->tracks.size() == 2);
    CHECK(device.snapshot()->player.state == PlaybackState::Stopped);

    PlayerState p;
    p.state = PlaybackState::Playing;
    p.trackIndex = 1;
    p.positionMs = 1200;
    const uint64_t revision = device.snapshot()->revision;
    device.setPlayer(p);
    CHECK(device.snapshot()->revision == revision + 1);
    CHECK(device.snapshot()->player.trackIndex == 1);
    device.setPlayer(p);  // identical: nothing is published
    CHECK(device.snapshot()->revision == revision + 1);
    p.positionMs = 1300;
    device.setPlayer(p);
    CHECK(device.snapshot()->revision == revision + 2);

    device.setTracks({});  // a new package forgets the old player state
    CHECK(device.snapshot()->player.state == PlaybackState::Stopped);
    CHECK(device.snapshot()->player.trackIndex == -1);
}
