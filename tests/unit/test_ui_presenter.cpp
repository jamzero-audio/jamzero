#include <doctest.h>

#include "ui_fixtures.hpp"
#include "audionode/ui/presenter.hpp"

using namespace audionode;
using namespace audionode::ui;
using audionode::testing::DeviceBackend;
using domain::CommandStatus;
using domain::CommandType;
using domain::DeviceMode;

TEST_CASE("the home view reflects the device state") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    const ViewModel& v = p.view();
    CHECK(v.screen == Screen::Home);
    CHECK(v.deviceName == "Guitar Node");
    CHECK(v.modeText == "Guitar");
    CHECK(v.presetNumber == "01");
    CHECK(v.presetName == "Clean");
    CHECK(v.roomName == "Studio");
    CHECK(v.connectionText == "Connected");
    CHECK(v.connectionSeverity == Severity::Ok);
    CHECK(v.volumeText == "-12 dB");
    CHECK(v.volumePercent == 73);  // (-12 + 60) / 66
    CHECK(v.audioHealthText == "Audio OK");
    CHECK(v.networkHealthText == "Network OK: 2 peers, loss 0.0%");
}

TEST_CASE("without a preset or a room the home view says so") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.presetIndex = -1;
    s.roomIndex = -1;
    s.connection = domain::ConnectionState::Disconnected;
    DeviceBackend backend(s);
    UiPresenter p(backend);
    p.refresh(0);
    CHECK(p.view().presetNumber == "--");
    CHECK(p.view().presetName == "No preset");
    CHECK(p.view().roomName == "No room");
    CHECK(p.view().roomStatus == "Not in a room");
    CHECK(p.view().networkHealthText == "Network: no peers");
}

TEST_CASE("the version only changes when the view changes") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    const uint64_t v0 = p.version();
    p.refresh(10);
    p.refresh(20);
    CHECK(p.version() == v0);
    backend.device().apply(domain::Command::setVolume(-6.0f));
    p.refresh(30);
    CHECK(p.version() > v0);
    CHECK(p.view().volumeText == "-6 dB");
}

TEST_CASE("a preset needs a choice and a confirmation") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Presets);
    REQUIRE(p.view().presets.size() == 4);
    CHECK(p.view().presets[0].active);
    CHECK_FALSE(p.view().confirmVisible);

    p.selectPresetRow(2);
    CHECK(backend.submitted == 0);  // nothing applied by a tap alone
    CHECK(p.view().presets[2].selected);
    CHECK(p.view().confirmVisible);
    CHECK(p.view().confirmText == "Activate Lead?");

    p.confirmPreset();
    CHECK(backend.submitted == 1);
    CHECK(backend.last.type == CommandType::SelectPreset);
    CHECK(backend.last.index == 2);
    CHECK(p.view().presets[2].active);
    CHECK_FALSE(p.view().confirmVisible);
    CHECK(p.view().message == "Preset: Lead");
    CHECK(p.view().messageSeverity == Severity::Ok);
}

TEST_CASE("cancelling, leaving the screen or choosing the active preset sends nothing") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Presets);

    p.selectPresetRow(1);
    p.cancelPreset();
    CHECK_FALSE(p.view().confirmVisible);

    p.selectPresetRow(1);
    p.showScreen(Screen::Home);
    p.showScreen(Screen::Presets);
    CHECK_FALSE(p.view().confirmVisible);

    p.selectPresetRow(0);  // already active
    CHECK_FALSE(p.view().confirmVisible);
    p.selectPresetRow(99);
    CHECK_FALSE(p.view().confirmVisible);
    p.confirmPreset();
    CHECK(backend.submitted == 0);
}

TEST_CASE("a refused preset keeps the previous one and says so") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Presets);
    p.selectPresetRow(1);
    backend.forcedStatus = CommandStatus::Failed;
    p.confirmPreset();
    CHECK(p.view().presets[0].active);
    CHECK(p.view().messageSeverity == Severity::Error);
    CHECK(p.view().message == "Could not apply, previous setting kept");
}

TEST_CASE("joining a room is immediate and the active room is ignored") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Rooms);
    CHECK(p.view().rooms[0].active);
    CHECK(p.view().rooms[0].detail == "Connected");

    p.joinRoom(0);
    CHECK(backend.submitted == 0);
    p.joinRoom(1);
    CHECK(backend.submitted == 1);
    CHECK(backend.last.type == CommandType::SelectRoom);
    CHECK(p.view().rooms[1].active);
    CHECK(p.view().roomStatus == "Garage: Connected");
    p.joinRoom(7);
    CHECK(backend.submitted == 1);
}

TEST_CASE("volume is sent in whole dB and the limits come from the device") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    CHECK(p.view().minVolumeDb == doctest::Approx(-60.0f));
    CHECK(p.view().maxVolumeDb == doctest::Approx(6.0f));

    p.setVolumeDb(-20.4f);
    CHECK(backend.last.type == CommandType::SetVolume);
    CHECK(backend.last.value == doctest::Approx(-20.0f));
    CHECK(p.view().volumeText == "-20 dB");

    p.setVolumeDb(-19.8f);  // rounds to -20 again: nothing to send
    CHECK(backend.submitted == 1);

    p.setVolumeDb(40.0f);  // the device clamps and the UI says it was limited
    CHECK(p.view().message == "Volume 6 dB (limited)");
    CHECK(p.view().messageSeverity == Severity::Warning);
    CHECK(p.view().volumeText == "6 dB");
}

TEST_CASE("input gain is sent in whole dB with its own limits") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    CHECK(p.view().inputGainText == "+0 dB");
    CHECK(p.view().minGainDb == doctest::Approx(-24.0f));
    CHECK(p.view().maxGainDb == doctest::Approx(24.0f));

    p.setInputGainDb(5.4f);
    CHECK(backend.last.type == CommandType::SetGain);
    CHECK(backend.last.value == doctest::Approx(5.0f));
    CHECK(p.view().inputGainText == "+5 dB");
    CHECK(p.view().message == "Input gain +5 dB");
    CHECK(p.view().volumeText == "-12 dB");  // the output volume is a separate setting

    p.setInputGainDb(5.0f);  // already there
    CHECK(backend.submitted == 1);

    p.setInputGainDb(-40.0f);
    CHECK(p.view().inputGainText == "-24 dB");
    CHECK(p.view().message == "Input gain -24 dB (limited)");
}

TEST_CASE("mute changes the home volume text") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.setMuted(true);
    CHECK(p.view().muted);
    CHECK(p.view().volumeText == "MUTED");
    p.setMuted(true);
    CHECK(backend.submitted == 1);
    p.setMuted(false);
    CHECK(p.view().volumeText == "-12 dB");
}

TEST_CASE("modes the device does not support are disabled") {
    domain::DeviceCapabilities caps;
    caps.supportedModes = (1u << static_cast<unsigned>(DeviceMode::Guitar)) | (1u << static_cast<unsigned>(DeviceMode::Jam));
    DeviceBackend backend(testing::makeUiDeviceState(), caps);
    UiPresenter p(backend);
    p.refresh(0);
    REQUIRE(p.view().modes.size() == 4);
    CHECK(p.view().modes[0].text == "Guitar");
    CHECK(p.view().modes[0].active);
    CHECK(p.view().modes[1].enabled == false);  // Audio
    CHECK(p.view().modes[3].enabled == true);   // Jam

    p.changeMode(DeviceMode::Jam);
    CHECK(backend.last.type == CommandType::ChangeMode);
    CHECK(p.view().modeText == "Jam");
    p.changeMode(DeviceMode::Jam);
    CHECK(backend.submitted == 1);
}

TEST_CASE("health problems turn the indicators to warnings") {
    DeviceBackend backend;
    UiPresenter p(backend);
    backend.health_.deadlineMisses = 3;
    backend.health_.blocksDropped = 12;
    backend.health_.packetLossPercent = 2.5;
    p.refresh(0);
    CHECK(p.view().audioHealthText == "Audio: 3 late blocks");
    CHECK(p.view().audioHealthSeverity == Severity::Warning);
    CHECK(p.view().networkHealthText == "Network: 12 dropped, loss 2.5%");
    CHECK(p.view().networkHealthSeverity == Severity::Warning);

    backend.health_.available = false;
    p.refresh(1);
    CHECK(p.view().audioHealthText == "Audio: no data");
    CHECK(p.view().audioHealthSeverity == Severity::Neutral);
}

TEST_CASE("connection states map to header severity") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.connection = domain::ConnectionState::Connecting;
    DeviceBackend backend(s);
    UiPresenter p(backend);
    p.refresh(0);
    CHECK(p.view().connectionSeverity == Severity::Warning);
    backend.device().setConnectionState(domain::ConnectionState::Failed);
    p.refresh(1);
    CHECK(p.view().connectionSeverity == Severity::Error);
    CHECK(p.view().networkHealthText == "Network: failed");
}

TEST_CASE("feedback disappears after its duration") {
    DeviceBackend backend;
    UiPresenter p(backend, 1000);
    p.refresh(500);
    p.setMuted(true);
    CHECK(p.view().message == "Muted");
    p.refresh(1499);
    CHECK(p.view().message == "Muted");
    p.refresh(1500);
    CHECK(p.view().message.empty());
}

TEST_CASE("settings list the device information") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    bool firmware = false, audio = false;
    for (const auto& kv : p.view().info) {
        if (kv.first == "Firmware" && kv.second == "0.1.0-test") firmware = true;
        if (kv.first == "Audio" && kv.second == "48000 Hz, 64 frames") audio = true;
    }
    CHECK(firmware);
    CHECK(audio);
}

TEST_CASE("without a guitar chain the second tab is the mix and the home names the mode") {
    DeviceBackend backend(testing::makeUiAudioState());
    UiPresenter p(backend);
    p.refresh(0);
    CHECK_FALSE(p.view().guitarChain);
    CHECK(p.view().secondTabText == "Mix");
    CHECK(p.view().presetNumber.empty());
    CHECK(p.view().presetName == "Audio interface");
    CHECK(p.view().streams.size() == 2);
    CHECK(p.view().streams[0].name == "Drums");
    CHECK(p.view().streams[0].gainText == "-6 dB");
    CHECK(p.view().mixStatus == "2 streams");

    p.showScreen(Screen::Presets);  // the tab exists as Mix in this mode
    CHECK(p.view().screen == Screen::Mix);
}

TEST_CASE("the mix controls send stream commands and report what the device kept") {
    DeviceBackend backend(testing::makeUiAudioState());
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Mix);

    p.setStreamGainDb(1, -12.0f);
    CHECK(backend.last.type == CommandType::SetStreamGain);
    CHECK(backend.last.streamId == 2);
    CHECK(p.view().streams[1].gainDb == -12.0f);
    CHECK(p.view().message == "Bass -12 dB");

    const int submitted = backend.submitted;
    p.setStreamGainDb(1, -12.0f);  // same value: nothing is sent
    CHECK(backend.submitted == submitted);

    p.toggleStreamMute(0);
    CHECK(backend.last.type == CommandType::SetStreamMute);
    CHECK(p.view().streams[0].muted);
    CHECK(p.view().streams[0].gainText == "MUTED");
    p.toggleStreamMute(0);
    CHECK_FALSE(p.view().streams[0].muted);

    p.setStreamGainDb(5, 0.0f);  // no such row
    p.setStreamMuted(-1, true);
    CHECK(backend.submitted == submitted + 2);
}

TEST_CASE("switching the mode moves the screen between presets and mix") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Presets);
    CHECK(p.view().screen == Screen::Presets);
    p.showScreen(Screen::Mix);  // no mix with a guitar chain
    CHECK(p.view().screen == Screen::Presets);

    p.changeMode(DeviceMode::Audio);
    CHECK(p.view().screen == Screen::Mix);
    CHECK(p.view().secondTabText == "Mix");
    p.changeMode(DeviceMode::Jam);
    CHECK(p.view().screen == Screen::Presets);
    CHECK(p.view().guitarChain);
}
