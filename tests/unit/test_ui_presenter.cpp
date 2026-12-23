#include <doctest.h>

#include <limits>
#include <string>
#include <vector>

#include "ui_fixtures.hpp"
#include "jamzero/notices/notices.hpp"
#include "jamzero/ui/presenter.hpp"

using namespace jamzero;
using namespace jamzero::ui;
using jamzero::testing::DeviceBackend;
using domain::CommandStatus;
using domain::CommandType;
using domain::DeviceMode;

TEST_CASE("the home view reflects the device state") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    const ViewModel& v = p.view();
    CHECK(v.screen == Screen::Home);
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
    CHECK(p.view().networkHealthText == "Network: not in a room");
    CHECK(p.view().connectionText == "No room");  // rooms exist, none is joined: nothing is wrong
    CHECK(p.view().connectionSeverity == Severity::Neutral);
    CHECK(p.view().networked);
}

TEST_CASE("a node without rooms (a plugin, a package for playing alone) shows no network at all") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.rooms.clear();
    s.roomIndex = -1;
    s.connection = domain::ConnectionState::Disconnected;
    DeviceBackend backend(s);
    UiPresenter p(backend);
    p.refresh(0);
    CHECK_FALSE(p.view().networked);
    CHECK(p.view().connectionText.empty());
    p.showScreen(Screen::Rooms);
    CHECK(p.view().screen == Screen::Home);  // no Rooms tab
    bool found = false;
    for (const auto& kv : p.view().info) {
        if (kv.first == "Network") found = kv.second == "No rooms configured";
    }
    CHECK(found);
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
    p.selectPresetRow(0);  // the active one drops the choice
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
    CHECK(p.view().message.empty());  // the value on screen tells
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
    caps.supportedModes = (1u << static_cast<unsigned>(DeviceMode::Guitar)) | (1u << static_cast<unsigned>(DeviceMode::Monitor));
    DeviceBackend backend(testing::makeUiDeviceState(), caps);
    UiPresenter p(backend);
    p.refresh(0);
    REQUIRE(p.view().modes.size() == 3);
    CHECK(p.view().modes[0].text == "Guitar");
    CHECK(p.view().modes[0].active);
    CHECK(p.view().modes[1].enabled == false);  // Audio
    CHECK(p.view().modes[2].enabled == true);   // Monitor

    p.changeMode(DeviceMode::Monitor);
    CHECK(backend.last.type == CommandType::ChangeMode);
    CHECK(p.view().modeText == "Monitor");
    p.changeMode(DeviceMode::Monitor);
    CHECK(backend.submitted == 1);
}

TEST_CASE("health problems turn the indicators to warnings") {
    DeviceBackend backend;
    UiPresenter p(backend);
    backend.health_.deadlineMisses = 3;  // before the screen looked: not shown
    backend.health_.blocksDropped = 12;  // before the screen looked: not shown
    backend.health_.packetLossPercent = 2.5;
    p.refresh(0);
    CHECK(p.view().audioHealthText == "Audio OK");
    backend.health_.deadlineMisses = 6;
    backend.health_.blocksDropped = 24;
    p.refresh(1000);
    CHECK(p.view().audioHealthText == "Audio OK");  // the texts change at the next health tick only
    p.refresh(UiPresenter::kHealthTickMs);
    CHECK(p.view().audioHealthText == "Audio: 3 late blocks (10 s)");
    CHECK(p.view().audioHealthSeverity == Severity::Warning);
    CHECK(p.view().networkHealthText == "Network: 12 dropped (10 s), loss 2.5%");
    CHECK(p.view().networkHealthSeverity == Severity::Warning);

    backend.health_.available = false;
    p.refresh(UiPresenter::kHealthTickMs + UiPresenter::kIdleRebuildMs);  // health is read again at least every kIdleRebuildMs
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
    backend.device().setConnectionState(domain::ConnectionState::NoLink);
    p.refresh(2);
    // A cable unplugged hides the network status rather than saying "connecting"
    CHECK(p.view().connectionText.empty());
    CHECK(p.view().networkHealthText.empty());
    bool told = false;  // Settings says why
    for (const auto& kv : p.view().info) told = told || (kv.first == "Network" && kv.second == "Cable unplugged");
    CHECK(told);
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
    CHECK(p.view().message.empty());  // the value on screen tells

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
    p.changeMode(DeviceMode::Guitar);
    CHECK(p.view().screen == Screen::Presets);
    CHECK(p.view().guitarChain);
}

namespace {

constexpr int kGate = 1;
constexpr int kAddPre = 2;
constexpr int kAmp = 3;
constexpr int kAddPost = 6;
constexpr int kOutput = 7;

}  // namespace

TEST_CASE("the effects screen lists the chain with its values") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.showScreen(Screen::Effects);
    p.refresh(0);
    const ViewModel& v = p.view();
    CHECK(v.screen == Screen::Effects);
    REQUIRE(v.effects.size() == 8);
    CHECK(v.effectsTitle == "Clean");
    CHECK_FALSE(v.presetModified);
    CHECK(v.canSave);
    CHECK(v.effects[kGate].name == "Noise gate");
    CHECK(v.effects[kGate].toggleable);
    CHECK_FALSE(v.effects[kGate].enabled);
    CHECK(v.effects[kGate].params[0].valueText == "-50 dB");
    CHECK(v.effects[kGate].params[1].valueText == "100 ms");
    CHECK(v.effects[0].params[0].valueText == "-2 dB");
    CHECK(v.effects[kAmp].params.empty());
}

TEST_CASE("the effects screen offers stage types on the empty slots") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.showScreen(Screen::Effects);
    p.refresh(0);
    const ViewModel& v = p.view();
    REQUIRE(v.effectTypes.size() == 7);
    CHECK(v.effectTypes[6].name == "Pitch");
    CHECK(v.effects[kAddPre].slot);
    CHECK(v.effects[kAddPre].name == "Add effect");
    CHECK(v.effects[kAddPre].zone == "Before the amp");
    CHECK(v.effects[kAddPost].zone == "After the amp");
    CHECK_FALSE(v.effects[kGate].slot);
    CHECK_FALSE(v.effects[kAmp].slot);
}

TEST_CASE("choosing a stage type adds, replaces and removes a stage") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.setEffectType(kAddPre, 6);
    CHECK(backend.last.type == CommandType::SetEffectType);
    CHECK(backend.last.index == kAddPre);
    CHECK(backend.last.text == "pitch");
    const ViewModel& v = p.view();
    REQUIRE(v.effects.size() == 9);
    CHECK(v.effects[kAddPre].name == "Pitch");
    CHECK(v.effects[kAddPre].type == "pitch");
    CHECK(v.effects[kAddPre].zone == "Before the amp");
    CHECK(v.effects[kAddPre + 1].type.empty());  // the next empty slot
    CHECK(v.presetModified);
    CHECK(v.message == "Pitch added");

    p.setEffectType(kAddPre, 5);
    CHECK(backend.last.text == "delay_rhythm");
    CHECK(p.view().effects[kAddPre].name == "Rhythm delay");
    CHECK(p.view().message == "Rhythm delay selected");

    const int sent = backend.submitted;
    p.setEffectType(kAddPre, 5);  // already this type
    CHECK(backend.submitted == sent);

    p.setEffectType(kAddPre, -1);
    CHECK(backend.last.text.empty());
    CHECK(p.view().effects.size() == 8);
    CHECK(p.view().message == "Rhythm delay removed");

    const int afterRemove = backend.submitted;
    p.setEffectType(kAddPre, -1);  // an empty slot has nothing to remove
    p.setEffectType(kGate, 0);     // a fixed effect is not a slot
    p.setEffectType(42, 0);
    p.setEffectType(kAddPre, 9);   // no such type
    CHECK(backend.submitted == afterRemove);
}

TEST_CASE("the effects screen is not reachable without a guitar chain") {
    DeviceBackend backend(testing::makeUiAudioState());
    UiPresenter p(backend);
    p.showScreen(Screen::Effects);
    p.refresh(0);
    CHECK(p.view().screen != Screen::Effects);
    CHECK(p.view().effects.empty());
}

TEST_CASE("the effects screen needs effects even in guitar mode") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.effects.clear();
    DeviceBackend backend(s);
    UiPresenter p(backend);
    p.showScreen(Screen::Effects);
    p.refresh(0);
    CHECK(p.view().screen == Screen::Home);
    CHECK_FALSE(p.view().effectsTab);

    DeviceBackend withEffects;
    UiPresenter q(withEffects);
    q.refresh(0);
    CHECK(q.view().effectsTab);
}

TEST_CASE("switching an effect sends a command and marks the preset modified") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.toggleEffect(kGate);
    CHECK(backend.last.type == CommandType::SetEffectEnabled);
    CHECK(backend.last.index == kGate);
    CHECK(backend.last.flag);
    CHECK(p.view().effects[kGate].enabled);
    CHECK(p.view().presetModified);
    CHECK(p.view().effectsTitle == "Clean *");
    CHECK(p.view().message == "Noise gate on");

    p.setEffectEnabled(kGate, true);  // already on: nothing is sent
    CHECK(backend.submitted == 1);
    p.setEffectEnabled(0, true);      // the trim has no switch
    CHECK(backend.submitted == 1);
    p.setEffectEnabled(42, true);
    p.toggleEffect(-1);
    CHECK(backend.submitted == 1);
}

TEST_CASE("an effect parameter is snapped to its step and clamped") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.setEffectParam(kGate, 1, 237.0f);  // release: step 10 from 10
    CHECK(backend.last.type == CommandType::SetEffectParam);
    CHECK(backend.last.index == kGate);
    CHECK(backend.last.param == 1);
    CHECK(backend.last.value == 240.0f);
    CHECK(p.view().effects[kGate].params[1].valueText == "240 ms");
    CHECK(p.view().message.empty());  // the value on screen tells

    p.setEffectParam(kOutput, 0, 500.0f);
    CHECK(backend.last.value == 12.0f);
    CHECK(p.view().effects[kOutput].params[0].valueText == "+12 dB");

    const int sent = backend.submitted;
    p.setEffectParam(kOutput, 0, 12.4f);  // snaps to the value it already has
    CHECK(backend.submitted == sent);
    p.setEffectParam(kOutput, 7, 0.0f);
    p.setEffectParam(9, 0, 0.0f);
    p.setEffectParam(kOutput, 0, std::numeric_limits<float>::quiet_NaN());
    CHECK(backend.submitted == sent);
}

TEST_CASE("an amp with knobs shows its main ones and opens the others on request") {
    DeviceBackend backend(testing::makeUiKnobAmpState());
    UiPresenter p(backend);
    p.showScreen(Screen::Effects);
    p.refresh(0);
    REQUIRE(p.view().effects[kAmp].params.size() == 6);
    CHECK(p.view().effects[kAmp].params[0].name == "Gain");
    CHECK(p.view().effects[kAmp].params[0].valueText == "6.5");   // no unit, no trailing space
    CHECK(p.view().effects[kAmp].params[5].name == "Volume");
    CHECK(p.view().effects[kAmp].params[5].valueText == "-3.0 dB");
    CHECK(p.view().effects[kAmp].moreText == "More settings");
    CHECK(p.view().effects[kGate].moreText.empty());  // no split, no button
    CHECK(p.view().describe().find("(More settings)") != std::string::npos);

    // The gain: tenths, sent as an effect parameter of the amp row
    p.setEffectParam(kAmp, 0, 7.26f);
    CHECK(backend.last.type == CommandType::SetEffectParam);
    CHECK(backend.last.index == kAmp);
    CHECK(backend.last.param == 0);
    CHECK(backend.last.value == doctest::Approx(7.3f));
    CHECK(p.view().effects[kAmp].params[0].valueText == "7.3");
    CHECK(p.view().message.empty());  // the value on screen tells
    CHECK(p.view().presetModified);
    p.setEffectParam(kAmp, 5, 4.3f);  // the volume moves by half dB
    CHECK(backend.last.value == 4.5f);

    // Opened: every knob, at the index the device knows it by
    const uint64_t version = p.version();
    const int sent = backend.submitted;
    p.toggleEffectDetails(kAmp);
    CHECK(backend.submitted == sent);  // a view choice, nothing goes to the device
    CHECK(p.version() > version);
    REQUIRE(p.view().effects[kAmp].params.size() == 20);
    CHECK(p.view().effects[kAmp].moreText == "Fewer settings");
    CHECK(p.view().effects[kAmp].params[11].name == "Tube shape");
    p.setEffectParam(kAmp, 11, 5.0f);
    CHECK(backend.last.param == 11);
    CHECK(p.view().effects[kAmp].params[11].valueText == "5.0");

    // A hidden knob can still be set (a remote control does not depend on the card being open)
    p.toggleEffectDetails(kAmp);
    CHECK(p.view().effects[kAmp].params.size() == 6);
    CHECK(p.view().effects[kAmp].moreText == "More settings");
    p.setEffectParam(kAmp, 19, -2.0f);
    CHECK(backend.last.param == 19);
    CHECK(backend.device().snapshot()->effects[kAmp].params[19].value == -2.0f);

    // Rows without a split ignore the request
    p.toggleEffectDetails(kGate);
    p.toggleEffectDetails(-1);
    p.toggleEffectDetails(99);
    CHECK(p.view().effects[kGate].moreText.empty());
    CHECK(p.view().effects[kAmp].params.size() == 6);
}

TEST_CASE("a rejected effect command shows the failure") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    backend.forcedStatus = CommandStatus::Failed;
    p.toggleEffect(kGate);
    CHECK(p.view().messageSeverity == Severity::Error);
    CHECK_FALSE(p.view().effects[kGate].enabled);
}

TEST_CASE("revert reloads the saved preset") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.revertPreset();
    CHECK(backend.submitted == 0);  // nothing to revert
    p.toggleEffect(kGate);
    backend.submitted = 0;
    p.revertPreset();
    CHECK(backend.submitted == 1);
    CHECK(backend.last.type == CommandType::SelectPreset);
    CHECK(backend.last.index == 0);
    CHECK(p.view().message == "Changes dropped");
}

TEST_CASE("a factory preset is never written over: its edit is saved as a copy") {
    DeviceBackend backend;
    auto presets = backend.state()->presets;
    presets[0].factory = true;
    backend.device().setPresets(presets, 0);
    UiPresenter p(backend);
    p.refresh(0);
    p.toggleEffect(kGate);
    CHECK(p.view().factoryPreset);
    REQUIRE(p.view().presetModified);
    p.requestOverwrite();
    CHECK(p.view().saveDialog == SaveDialog::CloneName);
}

TEST_CASE("overwrite asks for confirmation and then saves") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.requestOverwrite();
    CHECK(p.view().saveDialog == SaveDialog::None);  // no edits, nothing to overwrite

    p.toggleEffect(kGate);
    backend.submitted = 0;
    p.requestOverwrite();
    CHECK(p.view().saveDialog == SaveDialog::ConfirmOverwrite);
    CHECK(p.view().saveDialogText == "Overwrite Clean?");
    CHECK(backend.submitted == 0);  // a tap alone writes nothing

    p.cancelSaveDialog();
    CHECK(p.view().saveDialog == SaveDialog::None);
    CHECK(backend.submitted == 0);

    p.requestOverwrite();
    p.confirmSave();
    CHECK(backend.last.type == CommandType::SavePreset);
    CHECK(p.view().saveDialog == SaveDialog::None);
    CHECK_FALSE(p.view().presetModified);
    CHECK(p.view().message == "Saved Clean");
}

TEST_CASE("a clone proposes a name and takes the typed one") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.requestClone();
    CHECK(p.view().saveDialog == SaveDialog::CloneName);
    CHECK(p.view().cloneName == "Clean 2");
    CHECK(p.view().cloneNameValid);

    p.setCloneName("My Clean");
    CHECK(p.view().cloneName == "My Clean");
    p.confirmSave();
    CHECK(backend.last.type == CommandType::ClonePreset);
    CHECK(backend.last.text == "My Clean");
    CHECK(p.view().saveDialog == SaveDialog::None);
    CHECK(p.view().effectsTitle == "My Clean");  // the copy is the selected preset
    CHECK(p.view().message == "Saved as My Clean");
}

TEST_CASE("a clone is available without edits and trims the typed name") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.requestClone();
    p.setCloneName("   Spaced   ");
    p.confirmSave();
    CHECK(backend.last.text == "Spaced");
}

TEST_CASE("the proposed clone name skips names that exist") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.presets = {{"a", "Lead", ""}, {"b", "Lead 2", ""}, {"c", "Lead 3", ""}};
    DeviceBackend backend(s);
    UiPresenter p(backend);
    p.refresh(0);
    p.requestClone();
    CHECK(p.view().cloneName == "Lead 4");
}

TEST_CASE("an invalid clone name cannot be saved") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.requestClone();
    for (const char* bad : {"", "    ", "caf\xc3\xa9"}) {
        p.setCloneName(bad);
        CHECK_FALSE(p.view().cloneNameValid);
        backend.submitted = 0;
        p.confirmSave();
        CHECK(backend.submitted == 0);
        CHECK(p.view().saveDialog == SaveDialog::CloneName);  // the dialog stays open
    }
    p.setCloneName(std::string(65, 'a'));
    CHECK_FALSE(p.view().cloneNameValid);
    p.setCloneName(std::string(64, 'a'));
    CHECK(p.view().cloneNameValid);
}

TEST_CASE("the name text is only taken while the clone dialog is open") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.setCloneName("Ghost");
    CHECK(p.view().cloneName.empty());
}

TEST_CASE("saving is refused on a read-only card") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.presetsWritable = false;
    DeviceBackend backend(s);
    UiPresenter p(backend);
    p.refresh(0);
    CHECK_FALSE(p.view().canSave);
    p.toggleEffect(kGate);
    p.requestOverwrite();
    CHECK(p.view().saveDialog == SaveDialog::None);
    CHECK(p.view().message == "The card is read-only");
    p.requestClone();
    CHECK(p.view().saveDialog == SaveDialog::None);
    CHECK(p.view().messageSeverity == Severity::Error);
}

TEST_CASE("a failed save closes the dialog and keeps the edits") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.toggleEffect(kGate);
    p.requestOverwrite();
    backend.forcedStatus = CommandStatus::Failed;
    p.confirmSave();
    CHECK(p.view().saveDialog == SaveDialog::None);
    CHECK(p.view().presetModified);
    CHECK(p.view().messageSeverity == Severity::Error);
}

TEST_CASE("a save dialog closes when its preset goes away or the screen changes") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.showScreen(Screen::Effects);
    p.toggleEffect(kGate);
    p.requestOverwrite();
    REQUIRE(p.view().saveDialog == SaveDialog::ConfirmOverwrite);
    backend.device().apply(domain::Command::selectPreset(2));  // changed elsewhere
    p.refresh(10);
    CHECK(p.view().saveDialog == SaveDialog::None);

    p.requestClone();
    REQUIRE(p.view().saveDialog == SaveDialog::CloneName);
    p.showScreen(Screen::Home);
    CHECK(p.view().saveDialog == SaveDialog::None);
}

TEST_CASE("leaving the guitar mode drops the effects screen and its dialog") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.showScreen(Screen::Effects);
    p.requestClone();
    REQUIRE(p.view().saveDialog == SaveDialog::CloneName);
    p.changeMode(DeviceMode::Audio);
    p.refresh(10);
    CHECK(p.view().screen == Screen::Mix);
    CHECK(p.view().saveDialog == SaveDialog::None);
}

TEST_CASE("activating another preset warns about unsaved edits") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.showScreen(Screen::Presets);
    p.selectPresetRow(2);
    CHECK(p.view().confirmText == "Activate Lead?");
    p.selectPresetRow(0);  // the active one drops the choice
    p.toggleEffect(kGate);
    p.selectPresetRow(2);
    CHECK(p.view().confirmText == "Activate Lead? Unsaved changes are lost.");
}

TEST_CASE("the player tab exists only when the card has tracks") {
    DeviceBackend none;
    UiPresenter a(none);
    a.refresh(0);
    CHECK_FALSE(a.view().playerTab);
    a.showScreen(Screen::Player);
    CHECK(a.view().screen == Screen::Home);

    DeviceBackend backend(testing::makeUiPlayerState());
    UiPresenter p(backend);
    p.refresh(0);
    CHECK(p.view().playerTab);
    CHECK(p.view().tracks.size() == 3);
    CHECK(p.view().tracks[1].text == "Funk groove");
    CHECK(p.view().playerTitle == "Pick a track");
    CHECK(p.view().playerButtonText == "Play");
    CHECK(p.view().playerStatus == "Stopped");
    p.showScreen(Screen::Player);
    CHECK(p.view().screen == Screen::Player);
}

TEST_CASE("tapping a track plays it, the button stops it and plays the last one again") {
    DeviceBackend backend(testing::makeUiPlayerState());
    UiPresenter p(backend);
    p.showScreen(Screen::Player);

    p.playTrackRow(1);
    CHECK(backend.last.type == CommandType::PlayTrack);
    CHECK(backend.last.index == 1);
    CHECK(p.view().message == "Playing Funk groove");
    CHECK(p.view().playerPlaying);
    CHECK(p.view().playerButtonText == "Stop");
    CHECK(p.view().playerTitle == "Funk groove");
    CHECK(p.view().tracks[1].active);
    CHECK(p.view().tracks[1].detail == "Playing");
    CHECK_FALSE(p.view().tracks[0].active);
    CHECK(p.view().playerStatusSeverity == Severity::Ok);

    p.togglePlayback();  // Stop
    CHECK(backend.last.type == CommandType::StopTrack);
    CHECK_FALSE(p.view().playerPlaying);
    CHECK(p.view().playerButtonText == "Play");
    CHECK(p.view().playerTimeText.empty());
    CHECK(p.view().message == "Stopped");

    p.togglePlayback();  // Play the last track again
    CHECK(backend.last.type == CommandType::PlayTrack);
    CHECK(backend.last.index == 1);

    const int submitted = backend.submitted;
    p.playTrackRow(7);  // no such row
    p.playTrackRow(-1);
    CHECK(backend.submitted == submitted);
}

TEST_CASE("the play button starts the first track when nothing was played yet") {
    DeviceBackend backend(testing::makeUiPlayerState());
    UiPresenter p(backend);
    p.refresh(0);
    p.togglePlayback();
    CHECK(backend.last.type == CommandType::PlayTrack);
    CHECK(backend.last.index == 0);
    const int submitted = backend.submitted;
    p.stopTrack();
    p.stopTrack();  // already stopped: nothing is sent
    CHECK(backend.submitted == submitted + 1);
}

TEST_CASE("the player shows the position, the duration and its estimate mark") {
    DeviceBackend backend(testing::makeUiPlayerState());
    UiPresenter p(backend);
    p.playTrackRow(0);
    domain::PlayerState state = backend.device().snapshot()->player;
    state.positionMs = 62300;
    backend.device().setPlayer(state);
    p.refresh(10);
    CHECK(p.view().playerTimeText == "1:02 / 2:05");
    CHECK(p.view().playerProgressPermille == 498);
    CHECK(p.view().playerSeekable);

    state.durationExact = false;
    backend.device().setPlayer(state);
    p.refresh(20);
    CHECK(p.view().playerTimeText == "1:02 / ~2:05");

    state.durationMs = 0;  // unknown
    backend.device().setPlayer(state);
    p.refresh(30);
    CHECK(p.view().playerTimeText == "1:02");
    CHECK(p.view().playerProgressPermille == 0);
    CHECK_FALSE(p.view().playerSeekable);

    state.state = domain::PlaybackState::Finished;
    state.durationMs = 125000;
    backend.device().setPlayer(state);
    p.refresh(40);
    CHECK(p.view().playerTimeText == "2:05 / ~2:05");
    CHECK(p.view().playerProgressPermille == 1000);
    CHECK(p.view().playerStatus == "Finished");
    CHECK(p.view().tracks[0].detail == "Finished");
    CHECK_FALSE(p.view().tracks[0].active);
    CHECK(p.view().playerButtonText == "Play");
}

TEST_CASE("the seek bar jumps to a fraction of the track") {
    DeviceBackend backend(testing::makeUiPlayerState());
    UiPresenter p(backend);
    p.seekTrackPermille(500);  // nothing loaded
    CHECK(backend.submitted == 0);
    p.playTrackRow(0);
    const int submitted = backend.submitted;
    p.seekTrackPermille(500);
    CHECK(backend.submitted == submitted + 1);
    CHECK(backend.last.type == CommandType::SeekTrack);
    CHECK(backend.last.index == 62500);
    CHECK(p.view().message == "Jumped to 1:02");
    CHECK(p.view().playerTimeText == "1:02 / 2:05");
    CHECK(p.view().playerProgressPermille == 500);
    p.seekTrackPermille(5000);  // beyond the bar
    CHECK(backend.last.index == 125000);
    p.seekTrackPermille(-4);
    CHECK(backend.last.index == 0);

    // A finished track restarts where the bar was tapped
    domain::PlayerState state = backend.device().snapshot()->player;
    state.state = domain::PlaybackState::Finished;
    backend.device().setPlayer(state);
    p.refresh(10);
    CHECK(p.view().playerSeekable);
    p.seekTrackPermille(250);
    CHECK(backend.last.index == 31250);
    CHECK(p.view().playerPlaying);

    backend.forcedStatus = domain::CommandStatus::Failed;
    p.seekTrackPermille(100);
    CHECK(p.view().message == "Cannot jump in this track");
    CHECK(p.view().messageSeverity == Severity::Error);
}

TEST_CASE("a track that cannot be played shows the reason") {
    DeviceBackend backend(testing::makeUiPlayerState());
    backend.playFailsWith = "tracks/Blues in A.mp3: not an MP3 file";
    UiPresenter p(backend);
    p.playTrackRow(0);
    CHECK(p.view().message == "tracks/Blues in A.mp3: not an MP3 file");
    CHECK(p.view().messageSeverity == Severity::Error);
    CHECK(p.view().playerStatus == "tracks/Blues in A.mp3: not an MP3 file");
    CHECK(p.view().playerStatusSeverity == Severity::Error);
    CHECK_FALSE(p.view().playerPlaying);
}

TEST_CASE("a late decoder is a warning") {
    DeviceBackend backend(testing::makeUiPlayerState());
    UiPresenter p(backend);
    p.playTrackRow(0);
    domain::PlayerState state = backend.device().snapshot()->player;
    state.underruns = 3;
    backend.device().setPlayer(state);
    p.refresh(10);
    CHECK(p.view().playerStatus == "Playing, decoder late 3 times");
    CHECK(p.view().playerStatusSeverity == Severity::Warning);
}

TEST_CASE("the track level is its own stream and stays out of the mix") {
    domain::DeviceState s = testing::makeUiAudioState();
    s.tracks = {{"tracks/a.mp3", "a", "", false}};
    s.streams.insert(s.streams.begin() + 1, {domain::kTrackStreamId, "Track", -6.0f, false});  // between Drums and Bass
    DeviceBackend backend(s);
    UiPresenter p(backend);
    p.refresh(0);
    REQUIRE(p.view().streams.size() == 2);
    CHECK(p.view().streams[0].name == "Drums");
    CHECK(p.view().streams[1].name == "Bass");
    CHECK(p.view().mixStatus == "2 streams");
    CHECK(p.view().trackGainDb == -6.0f);
    CHECK(p.view().trackGainText == "-6 dB");

    // Mix rows count without the track: row 1 is Bass
    p.setStreamGainDb(1, -20.0f);
    CHECK(backend.last.streamId == 2);
    p.toggleStreamMute(1);
    CHECK(backend.last.streamId == 2);
    CHECK(backend.last.type == CommandType::SetStreamMute);

    p.setTrackGainDb(-12.0f);
    CHECK(backend.last.type == CommandType::SetStreamGain);
    CHECK(backend.last.streamId == domain::kTrackStreamId);
    CHECK(p.view().trackGainDb == -12.0f);
    CHECK(p.view().message.empty());  // the value on screen tells
    const int submitted = backend.submitted;
    p.setTrackGainDb(-12.0f);
    CHECK(backend.submitted == submitted);
}

TEST_CASE("the player screen is left when the tracks go away") {
    DeviceBackend backend(testing::makeUiPlayerState());
    UiPresenter p(backend);
    p.showScreen(Screen::Player);
    REQUIRE(p.view().screen == Screen::Player);
    backend.device().setTracks({});
    p.refresh(10);
    CHECK(p.view().screen == Screen::Home);
    CHECK_FALSE(p.view().playerTab);
}

namespace {

// What the node's service thread publishes while the tuner hears a string
domain::TunerState heard(int note, int octave, float cents, float hz) {
    domain::TunerState t;
    t.voiced = true;
    t.note = note;
    t.octave = octave;
    t.cents = cents;
    t.frequencyHz = hz;
    return t;
}

}  // namespace

TEST_CASE("the tuner opens from the home screen, starts the device tuner and stops it when left") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    CHECK(p.view().tunerAvailable);
    CHECK(p.view().tunerHint == "Play a string");
    CHECK(p.view().tunerNote == "--");
    CHECK(p.view().tunerReferenceText == "A4 = 440 Hz");

    p.showScreen(Screen::Tuner);
    CHECK(p.view().screen == Screen::Tuner);
    CHECK(backend.last.type == CommandType::SetTuner);
    CHECK(backend.last.flag);
    CHECK(backend.device().snapshot()->tuner.active);

    p.showScreen(Screen::Presets);
    CHECK(p.view().screen == Screen::Presets);
    CHECK(backend.last.type == CommandType::SetTuner);
    CHECK_FALSE(backend.last.flag);
    CHECK_FALSE(backend.device().snapshot()->tuner.active);

    // Opening it twice sends one command
    p.showScreen(Screen::Tuner);
    const int submitted = backend.submitted;
    p.openTuner();
    CHECK(backend.submitted == submitted);
}

TEST_CASE("the tuner view grows the bubble when the string is sharp and shrinks it when flat") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.showScreen(Screen::Tuner);

    backend.device().setTunerReading(heard(4, 2, 0.4f, 82.4f));
    p.refresh(10);
    CHECK(p.view().tunerVoiced);
    CHECK(p.view().tunerNote == "E");
    CHECK(p.view().tunerOctave == "2");
    CHECK(p.view().tunerCentsText == "0");
    CHECK(p.view().tunerFrequencyText == "82.4 Hz");
    CHECK(p.view().tunerInTune);
    CHECK(p.view().tunerHint == "In tune");
    CHECK(p.view().tunerBubblePermille == 1005);
    CHECK(p.view().tunerSeverity == Severity::Ok);

    backend.device().setTunerReading(heard(4, 2, -20.0f, 81.5f));
    p.refresh(20);
    CHECK_FALSE(p.view().tunerInTune);
    CHECK(p.view().tunerCentsText == "-20");
    CHECK(p.view().tunerHint == "Tune up");
    CHECK(p.view().tunerBubblePermille == 760);
    CHECK(p.view().tunerSeverity == Severity::Error);

    backend.device().setTunerReading(heard(9, 2, 10.0f, 110.6f));
    p.refresh(30);
    CHECK(p.view().tunerNote == "A");
    CHECK(p.view().tunerCentsText == "+10");
    CHECK(p.view().tunerHint == "Tune down");
    CHECK(p.view().tunerBubblePermille == 1120);
    CHECK(p.view().tunerSeverity == Severity::Warning);

    backend.device().setTunerReading(heard(6, 3, -50.0f, 175.0f));
    p.refresh(40);
    CHECK(p.view().tunerNote == "F#");
    CHECK(p.view().tunerBubblePermille == 400);

    // Silence: the bubble rests at the ring and the screen asks for a note
    backend.device().setTunerReading(domain::TunerState{});
    p.refresh(50);
    CHECK_FALSE(p.view().tunerVoiced);
    CHECK(p.view().tunerNote == "--");
    CHECK(p.view().tunerHint == "Play a string");
    CHECK(p.view().tunerBubblePermille == 1000);
}

TEST_CASE("a mode without a guitar input has no tuner") {
    DeviceBackend backend(testing::makeUiAudioState());
    UiPresenter p(backend);
    p.refresh(0);
    CHECK_FALSE(p.view().tunerAvailable);
    p.showScreen(Screen::Tuner);
    CHECK(p.view().screen == Screen::Home);
    CHECK(backend.submitted == 0);
}

TEST_CASE("a refused tuner stays on the screen it came from and says so") {
    DeviceBackend backend;
    UiPresenter p(backend);
    backend.forcedStatus = CommandStatus::Failed;
    p.showScreen(Screen::Tuner);
    CHECK(p.view().screen == Screen::Home);
    CHECK(p.view().message == "Tuner not available");
    CHECK(p.view().messageSeverity == Severity::Error);
}

TEST_CASE("the tuner screen is left when the device stops listening or loses its guitar input") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.showScreen(Screen::Tuner);
    REQUIRE(p.view().screen == Screen::Tuner);
    backend.device().apply(domain::Command::setTuner(false));  // e.g. the graph was rebuilt without it
    p.refresh(10);
    CHECK(p.view().screen == Screen::Home);

    p.showScreen(Screen::Tuner);
    REQUIRE(p.view().screen == Screen::Tuner);
    backend.device().setTunerAvailable(false, 440.0f);
    p.refresh(20);
    CHECK(p.view().screen == Screen::Home);
    CHECK_FALSE(p.view().tunerAvailable);
}

namespace {

// Texts of the rows, with a mark for folders and Back
std::vector<std::string> rowTexts(const std::vector<Row>& rows) {
    std::vector<std::string> out;
    for (const Row& r : rows) out.push_back((r.icon == RowIcon::Folder ? "[" : r.icon == RowIcon::Back ? "<" : "") + r.text);
    return out;
}

int rowOf(const std::vector<Row>& rows, const std::string& text) {
    for (size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].text == text) return static_cast<int>(i);
    }
    return -1;
}

}  // namespace

TEST_CASE("presets are shown one folder at a time, starting where the active preset is") {
    DeviceBackend backend(testing::makeUiLibraryState());
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Presets);
    // Encore is active, in Blues/Live
    CHECK(p.view().presetFolderText == "Presets / Blues / Live");
    CHECK(rowTexts(p.view().presets) == std::vector<std::string>{"<Back", "Encore"});
    CHECK(p.view().presets[0].detail == "Blues");
    CHECK(p.view().presets[1].active);

    p.selectPresetRow(0);  // up to Blues
    CHECK(p.view().presetFolderText == "Presets / Blues");
    CHECK(rowTexts(p.view().presets) == std::vector<std::string>{"<Back", "[Live", "Slow blues", "Shuffle"});
    CHECK(p.view().presets[1].active);  // the folder that holds the active preset
    CHECK(p.view().presets[1].detail == "1 preset");
    CHECK(p.view().presets[2].detail == "03");  // presets keep their number in the whole list

    p.selectPresetRow(0);  // up to the root
    CHECK(p.view().presetFolderText == "Presets");
    CHECK(rowTexts(p.view().presets) == std::vector<std::string>{"[Blues", "[Pads", "Clean", "Crunch"});
    CHECK(p.view().presets[0].detail == "3 presets");
    CHECK(backend.submitted == 0);  // moving between folders applies nothing

    // A preset of a folder is chosen and confirmed with its index in the whole list
    p.selectPresetRow(1);
    REQUIRE(rowTexts(p.view().presets) == std::vector<std::string>{"<Back", "Ambient"});
    p.selectPresetRow(1);
    CHECK(p.view().confirmText == "Activate Ambient?");
    p.confirmPreset();
    CHECK(backend.last.type == CommandType::SelectPreset);
    CHECK(backend.last.index == 5);
}

TEST_CASE("a chosen preset follows its line when the list changes under it") {
    DeviceBackend backend(testing::makeUiLibraryState());
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Presets);
    p.selectPresetRow(0);  // Blues
    p.selectPresetRow(rowOf(p.view().presets, "Shuffle"));
    REQUIRE(p.view().confirmVisible);
    // A preset dropped into the card lands before it
    auto presets = backend.state()->presets;
    presets.insert(presets.begin() + 2, domain::PresetInfo{"boogie", "Boogie", "Blues"});
    backend.device().setPresets(presets, 5);
    p.refresh(10);
    CHECK(p.view().confirmText == "Activate Shuffle?");
    p.confirmPreset();
    CHECK(backend.last.index == 4);
}

TEST_CASE("the pedal's screens never ask for a fresh list: reading the card holds the screen") {
    DeviceBackend backend(testing::makeUiLibraryState());
    UiPresenter p(backend);
    p.refresh(0);
    for (const Screen s : {Screen::Presets, Screen::Player}) {
        p.showScreen(s);
        p.refresh(5000);
        p.refresh(10000);
    }
    p.showScreen(Screen::Effects);
    p.openLibrary(LibraryKind::Model);
    p.refresh(20000);
    CHECK(p.view().screen == Screen::Library);
    CHECK(backend.rescans == 0);
}

TEST_CASE("on a computer the screens that list files ask for a fresh list when they open and every two seconds") {
    DeviceBackend backend(testing::makeUiLibraryState());
    backend.foldersOpenable = true;
    UiPresenter p(backend);
    p.refresh(0);
    p.refresh(5000);
    CHECK(backend.rescans == 0);  // not from Home
    p.showScreen(Screen::Presets);
    p.refresh(5001);
    CHECK(backend.rescans == 1);
    p.refresh(6000);
    CHECK(backend.rescans == 1);
    p.refresh(7001);
    CHECK(backend.rescans == 2);
    p.showScreen(Screen::Home);
    p.refresh(20000);
    CHECK(backend.rescans == 2);
}

TEST_CASE("the folder button exists on a computer and opens the folder on screen") {
    DeviceBackend device(testing::makeUiLibraryState());
    UiPresenter onDevice(device);
    onDevice.refresh(0);
    CHECK_FALSE(onDevice.view().canOpenFolders);
    onDevice.openPresetFolder();
    CHECK(onDevice.view().messageSeverity == Severity::Error);

    DeviceBackend computer(testing::makeUiLibraryState());
    computer.foldersOpenable = true;
    UiPresenter p(computer);
    p.refresh(0);
    CHECK(p.view().canOpenFolders);
    p.showScreen(Screen::Presets);
    p.openPresetFolder();
    p.selectPresetRow(0);
    p.selectPresetRow(0);
    p.openPresetFolder();
    CHECK(computer.openedFolders == std::vector<std::string>{"presets", "presets"});  // the package, with its presets folder selected
}

TEST_CASE("the amp and the cabinet show their file and open the library on it") {
    DeviceBackend backend(testing::makeUiLibraryState());
    backend.foldersOpenable = true;
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Effects);
    const EffectRow& amp = p.view().effects[3];
    CHECK(amp.file == LibraryKind::Model);
    CHECK(amp.fileText == "Plexi");
    CHECK(p.view().effects[4].file == LibraryKind::Cabinet);
    CHECK(p.view().effects[4].fileText == "clean-cab");
    CHECK(p.view().effects[0].file == LibraryKind::None);

    p.openLibrary(LibraryKind::Model);
    CHECK(p.view().screen == Screen::Library);
    CHECK(p.view().libraryTitle == "Amp model");
    // Opens in the folder of the model in use
    CHECK(p.view().libraryPathText == "models / Marshall");
    CHECK(rowTexts(p.view().libraryRows) == std::vector<std::string>{"<Back", "JCM800 (crunch)", "Plexi"});
    CHECK(p.view().libraryRows[2].active);
    CHECK(p.view().libraryRows[1].detail == "nam");

    p.openLibraryFolder();
    CHECK(backend.openedFolders == std::vector<std::string>{"models"});

    p.selectLibraryRow(0);  // up to the root: folders, None, then the files there
    CHECK(rowTexts(p.view().libraryRows) == std::vector<std::string>{"<Back", "[Fender", "[Marshall", "None", "clean-amp"});
    CHECK(p.view().libraryRows[2].active);
    CHECK(p.view().libraryRows[0].detail == "Effects");

    p.selectLibraryRow(1);  // Fender
    p.selectLibraryRow(1);  // Twin
    CHECK(backend.last.type == CommandType::SetModel);
    CHECK(backend.last.text == "models/Fender/Twin.nam");
    CHECK(p.view().screen == Screen::Effects);
    CHECK(p.view().effects[3].fileText == "Twin");
    CHECK(p.view().presetModified);
    CHECK(p.view().message == "Amp model: Twin");
}

TEST_CASE("the library offers None, refuses quietly the file in use and reports a file that cannot be loaded") {
    DeviceBackend backend(testing::makeUiLibraryState());
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Effects);
    p.openLibrary(LibraryKind::Cabinet);
    CHECK(rowTexts(p.view().libraryRows) == std::vector<std::string>{"<Back", "None", "clean-cab"});
    // The file in use closes the library without a command
    p.selectLibraryRow(2);
    CHECK(p.view().screen == Screen::Effects);
    CHECK(backend.submitted == 0);

    p.openLibrary(LibraryKind::Cabinet);
    p.selectLibraryRow(1);  // None
    CHECK(backend.last.type == CommandType::SetCabinet);
    CHECK(backend.last.text.empty());
    CHECK(p.view().effects[4].fileText == "None");

    backend.loadFailsWith = "models/clean-amp.json";
    p.openLibrary(LibraryKind::Model);
    p.selectLibraryRow(0);  // root
    p.selectLibraryRow(rowOf(p.view().libraryRows, "clean-amp"));
    CHECK(p.view().screen == Screen::Library);
    CHECK(p.view().message == "Cannot load clean-amp");
    CHECK(p.view().messageSeverity == Severity::Error);

    // Back at the root closes the library
    p.selectLibraryRow(0);
    CHECK(p.view().screen == Screen::Effects);
}

TEST_CASE("an empty library says where the files go") {
    domain::DeviceState s = testing::makeUiLibraryState();
    s.models.clear();
    s.modelPath.clear();
    DeviceBackend device(s);
    UiPresenter p(device);
    p.refresh(0);
    p.openLibrary(LibraryKind::Model);
    CHECK(rowTexts(p.view().libraryRows) == std::vector<std::string>{"<Back", "None"});
    CHECK(p.view().libraryHint == "Copy .nam or .json model files into the models folder of the card");
    DeviceBackend computer(s);
    computer.foldersOpenable = true;
    UiPresenter q(computer);
    q.refresh(0);
    q.openLibrary(LibraryKind::Model);
    CHECK(q.view().libraryHint == "Open folder, then drop .nam or .json model files into models, they appear here");
}

TEST_CASE("the library is not a tab and leaves with the chain") {
    DeviceBackend backend(testing::makeUiLibraryState());
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Library);
    CHECK(p.view().screen == Screen::Home);
    p.openLibrary(LibraryKind::Model);
    REQUIRE(p.view().screen == Screen::Library);
    p.changeMode(DeviceMode::Audio);
    CHECK(p.view().screen != Screen::Library);
}

TEST_CASE("a standalone node picks its output, its input and the input channel on the audio screen") {
    DeviceBackend backend;
    UiPresenter device(backend);
    device.refresh(0);
    CHECK_FALSE(device.view().canSelectAudio);
    device.openAudioSettings();
    CHECK(device.view().screen == Screen::Home);

    backend.audioSelectable = true;
    UiPresenter p(backend);
    p.refresh(0);
    CHECK(p.view().canSelectAudio);
    CHECK(p.view().audioSummary == "Speakers / Microphone");
    CHECK(backend.audioListings == 0);  // the devices are listed only when the screen opens

    p.showScreen(Screen::Settings);
    p.openAudioSettings();
    CHECK(backend.audioListings == 1);
    CHECK(p.view().screen == Screen::Audio);
    CHECK(rowTexts(p.view().audioRows) == std::vector<std::string>{"System default", "Speakers", "Interface 4x4", "Broken"});
    CHECK(p.view().audioRows[0].active);
    CHECK(p.view().audioRows[0].detail == "Speakers");
    CHECK(p.view().audioStatus == "Speakers, 44100 Hz, 64 frames");

    p.selectAudioRow(2);
    CHECK(backend.lastAudio.output == "Interface 4x4");
    CHECK(p.view().audioRows[2].active);
    CHECK(p.view().message == "Output: Interface 4x4");

    // A device that cannot be opened: the error shows and the previous choice stays
    p.selectAudioRow(3);
    CHECK(p.view().messageSeverity == Severity::Error);
    CHECK(p.view().message == "cannot open the audio device");
    CHECK(p.view().audioRows[2].active);

    p.showAudioInputs(true);
    CHECK(rowTexts(p.view().audioRows) == std::vector<std::string>{"No input", "System default", "Microphone", "Interface 4x4"});
    CHECK_FALSE(p.view().audioChannelVisible);  // a one-channel microphone
    p.selectAudioRow(3);
    CHECK(backend.lastAudio.input == "Interface 4x4");
    CHECK(backend.lastAudio.output == "Interface 4x4");  // the output stays
    REQUIRE(p.view().audioChannelVisible);
    CHECK(p.view().audioChannelText == "Input channel 1 of 4");
    CHECK(p.view().audioStatus == "Interface 4x4, 44100 Hz, 64 frames");
    p.stepInputChannel(1);
    p.stepInputChannel(1);
    CHECK(p.view().audioChannelText == "Input channel 3 of 4");
    p.stepInputChannel(5);
    CHECK(p.view().audioChannelText == "Input channel 4 of 4");
    const int before = backend.audioSelections;
    p.stepInputChannel(1);  // already the last one
    CHECK(backend.audioSelections == before);

    p.selectAudioRow(0);
    CHECK_FALSE(backend.lastAudio.capture);
    CHECK(p.view().audioRows[0].active);
    CHECK(p.view().audioSummary == "Interface 4x4 / no input");

    p.closeAudioSettings();
    CHECK(p.view().screen == Screen::Settings);
}

TEST_CASE("the chain puts the input, the gate and the stages before the amp on one line, the rest on the other") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.setEffectType(kAddPre, 2);  // a dual delay before the amp
    const ViewModel& v = p.view();
    REQUIRE(v.chainBeforeAmp.size() == 4);
    CHECK(v.chainBeforeAmp[0].caption == "IN");
    CHECK(v.chainBeforeAmp[1].tone == BlockTone::Gate);
    CHECK_FALSE(v.chainBeforeAmp[1].enabled);  // the gate is off in this preset
    CHECK(v.chainBeforeAmp[2].title == "Dual");
    CHECK(v.chainBeforeAmp[2].caption == "DELAY");
    CHECK(v.chainBeforeAmp[2].tone == BlockTone::Delay);
    CHECK(v.chainBeforeAmp[3].add);
    REQUIRE(v.chainAfterAmp.size() == 5);
    CHECK(v.chainAfterAmp[0].tone == BlockTone::Amp);
    CHECK(v.chainAfterAmp[3].add);
    CHECK(v.chainAfterAmp[4].caption == "OUT");
}

TEST_CASE("an empty place opens the picker: a category, then a model, then the new effect's page") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Effects);
    p.openEffectBlock(kAddPost);
    REQUIRE(p.view().screen == Screen::EffectPicker);
    CHECK(p.view().pickerTitle == "Add an effect after the amp");
    REQUIRE(p.view().pickerCategories.size() == 3);
    CHECK(p.view().pickerCategories[0].text == "Drive");
    CHECK(p.view().pickerTones[2] == BlockTone::Pitch);
    CHECK(p.view().pickerModels.empty());
    p.pickModel(0);  // no category yet
    CHECK(backend.submitted == 0);
    p.pickCategory(1);
    REQUIRE(p.view().pickerModels.size() == 5);
    CHECK(p.view().pickerModels[4].text == "Rhythm");
    p.pickModel(4);
    CHECK(backend.last.text == "delay_rhythm");
    CHECK(backend.last.index == kAddPost);
    CHECK(p.view().screen == Screen::EffectPage);
    CHECK(p.view().pageEffect == kAddPost);
    CHECK(p.view().pageTitle == "Delay - Rhythm");
    CHECK(p.view().pageCanRemove);

    // Back from the picker of a replacement returns to the page, of an addition to the chain
    p.openTypePicker();
    CHECK(p.view().pickerTitle == "Replace Rhythm delay");
    CHECK(p.view().pickerCategories[1].selected);
    CHECK(p.view().pickerModels[4].active);
    p.closePicker();
    CHECK(p.view().screen == Screen::EffectPage);
    p.closeEffectPage();
    p.openEffectBlock(kAddPre);
    p.closePicker();
    CHECK(p.view().screen == Screen::Effects);
}

TEST_CASE("a fixed block's page has no type to change and cannot be removed") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.openEffectBlock(kAmp);
    CHECK(p.view().screen == Screen::EffectPage);
    CHECK(p.view().pageTitle == "Amp");
    CHECK_FALSE(p.view().pageCanChangeType);
    CHECK_FALSE(p.view().pageCanRemove);
    p.removePageEffect();
    p.openTypePicker();
    CHECK(backend.submitted == 0);
    CHECK(p.view().screen == Screen::EffectPage);
    p.holdEffectBlock(kAmp);  // only from the chain, and only stages
    CHECK_FALSE(p.view().moving);
}

TEST_CASE("the move bar moves a held stage, follows it across the amp and stops at the ends") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Effects);
    p.setEffectType(kAddPre, 1);  // single delay, before the amp
    p.setEffectType(kAddPre + 1, 6);  // then a pitch after it
    p.holdEffectBlock(kGate);
    CHECK_FALSE(p.view().moving);
    p.holdEffectBlock(kAddPre);
    REQUIRE(p.view().moving);
    CHECK(p.view().moveText == "Move Single delay");
    CHECK_FALSE(p.view().canMoveBack);  // first stage of the chain
    CHECK(p.view().canMoveForward);
    p.moveHeldEffect(1);  // past the pitch
    CHECK(p.view().chainBeforeAmp[2].title == "Pitch shifter");
    CHECK(p.view().chainBeforeAmp[3].moving);
    p.moveHeldEffect(1);  // past the amp
    CHECK(p.view().chainAfterAmp[3].moving);
    CHECK(p.view().chainAfterAmp[3].title == "Single");
    CHECK_FALSE(p.view().canMoveForward);  // last stage of the chain
    p.moveHeldEffect(-1);  // back before the amp, at the end of its stages
    CHECK(p.view().chainBeforeAmp[3].moving);
    p.endMove();
    CHECK_FALSE(p.view().moving);
    // Leaving the screen ends the move too
    p.holdEffectBlock(kAddPre);
    p.showScreen(Screen::Home);
    p.showScreen(Screen::Effects);
    CHECK_FALSE(p.view().moving);
}

namespace {

// A sequencer stage before the amp: tempo, division (named), steps, glide, mix, then 16 steps of which `used` play
domain::EffectState sequencerRow(int used) {
    using domain::EffectParamState;
    domain::EffectState e{"pitch_sequencer", "Pitch sequencer", "pitch_sequencer", true, true, true, {}};
    e.params = {EffectParamState{"Tempo", "BPM", 40.0f, 300.0f, 1.0f, 120.0f, {}, {}},
                EffectParamState{"Division", "", 0.0f, 5.0f, 1.0f, 3.0f, {"1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"}, {}},
                EffectParamState{"Steps", "", 1.0f, 16.0f, 1.0f, static_cast<float>(used), {}, {}},
                EffectParamState{"Glide", "ms", 1.0f, 200.0f, 1.0f, 1.0f, {}, {}},
                EffectParamState{"Mix", "%", 0.0f, 100.0f, 5.0f, 55.0f, {}, {}}};
    for (int i = 0; i < 16; ++i) e.params.push_back(EffectParamState{"Step " + std::to_string(i + 1), "st", -24.0f, 24.0f, 1.0f, 0.0f, {}, {}});
    e.stepCountParam = 2;
    e.firstStepParam = 5;
    return e;
}

}  // namespace

TEST_CASE("a sequencer's page shows its used steps, adds and removes one at the end, and names its division") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.effectTypes.push_back({"pitch_sequencer", "Pitch sequencer", "pitch", "Pitch", "Sequencer"});
    s.effects.insert(s.effects.begin() + 2, sequencerRow(4));
    testing::numberSlots(s.effects);
    DeviceBackend backend(s);
    UiPresenter p(backend);
    p.refresh(0);
    p.openEffectBlock(2);
    const EffectRow& row = p.view().effects[2];
    CHECK(p.view().pageTitle == "Pitch - Sequencer");
    REQUIRE(row.hasSteps);
    CHECK(row.stepsText == "4 steps");
    REQUIRE(row.params.size() == 9);  // five settings and four steps
    CHECK(row.params[8].name == "Step 4");
    CHECK(row.params[1].valueText == "1/16");
    CHECK(row.canAddStep);
    CHECK(row.canRemoveStep);

    p.addStep(2);
    CHECK(backend.last.type == CommandType::SetEffectParam);
    CHECK(backend.last.param == 2);
    CHECK(backend.last.value == 5.0f);
    CHECK(p.view().effects[2].params.size() == 10);
    CHECK(p.view().effects[2].stepsText == "5 steps");

    for (int i = 0; i < 5; ++i) p.removeStep(2);
    CHECK(p.view().effects[2].stepsText == "1 step");  // at least one step stays
    CHECK_FALSE(p.view().effects[2].canRemoveStep);
    for (int i = 0; i < 20; ++i) p.addStep(2);
    CHECK(p.view().effects[2].stepsText == "16 steps");
    CHECK_FALSE(p.view().effects[2].canAddStep);
}

TEST_CASE("late blocks are those of the last 10 s, shown once per health tick") {
    DeviceBackend backend;
    UiPresenter p(backend);
    backend.health_.deadlineMisses = 5;  // start-up, before the screen
    p.refresh(0);
    CHECK(p.view().audioHealthText == "Audio OK");
    backend.health_.deadlineMisses = 6;  // a preset change
    for (uint64_t t = 500; t < 10000; t += 500) p.refresh(t);
    CHECK(p.view().audioHealthText == "Audio OK");  // not before the tick
    p.refresh(10000);
    CHECK(p.view().audioHealthText == "Audio: 1 late block (10 s)");
    CHECK(p.view().audioHealthSeverity == Severity::Warning);
    for (uint64_t t = 10500; t < 20000; t += 500) p.refresh(t);
    CHECK(p.view().audioHealthText == "Audio: 1 late block (10 s)");
    p.refresh(20000);  // more than 10 s after it
    CHECK(p.view().audioHealthText == "Audio OK");
    CHECK(p.view().audioHealthSeverity == Severity::Ok);
    backend.health_.deadlineMisses = 0;  // the node started again
    p.refresh(20500);
    backend.health_.deadlineMisses = 2;
    for (uint64_t t = 21000; t <= 30000; t += 500) p.refresh(t);
    CHECK(p.view().audioHealthText == "Audio: 2 late blocks (10 s)");
}

TEST_CASE("an overloaded node changes the late block count once per health tick, not at every frame") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    uint64_t versions = 0, last = p.version();
    for (uint64_t t = 20; t <= 2000; t += 20) {  // 50 frames per second, a block missed at every frame
        backend.health_.deadlineMisses += 15;
        p.refresh(t);
        if (p.version() != last) ++versions, last = p.version();
    }
    CHECK(versions == 0);
    p.refresh(UiPresenter::kHealthTickMs);  // the tick: the samples up to 2 s
    CHECK(p.view().audioHealthText == "Audio: 1500 late blocks (10 s)");
}

TEST_CASE("the view model is built again on a new state, an intent, or every kIdleRebuildMs, not at every frame") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    const uint64_t v0 = p.version();
    backend.health_.available = false;  // read only by a rebuild
    p.refresh(20);
    CHECK(p.version() == v0);
    p.refresh(UiPresenter::kIdleRebuildMs);
    CHECK(p.view().audioHealthText == "Audio: no data");
    p.showScreen(Screen::Settings);  // an intent rebuilds at once
    CHECK(p.view().screen == Screen::Settings);
    backend.device().apply(domain::Command::setVolume(-6.0f));  // a new snapshot: rebuilt at the next frame
    p.refresh(UiPresenter::kIdleRebuildMs + 20);
    CHECK(p.view().volumeText == "-6 dB");
}

TEST_CASE("dropped network blocks are those of the last 10 s, shown once per health tick") {
    DeviceBackend backend;
    UiPresenter p(backend);
    REQUIRE(backend.state()->connection == domain::ConnectionState::Connected);
    backend.health_.blocksDropped = 0;
    backend.health_.packetLossPercent = 0.0;
    p.refresh(0);
    CHECK(p.view().networkHealthSeverity == Severity::Ok);
    backend.health_.blocksDropped = 2;  // a short glitch on the link
    p.refresh(1000);
    CHECK(p.view().networkHealthSeverity == Severity::Ok);  // not before the tick
    for (uint64_t t = 1500; t <= 10000; t += 500) p.refresh(t);
    CHECK(p.view().networkHealthText == "Network: 2 dropped (10 s), loss 0.0%");
    CHECK(p.view().networkHealthSeverity == Severity::Warning);
    for (uint64_t t = 10500; t < 20000; t += 500) p.refresh(t);
    CHECK(p.view().networkHealthSeverity == Severity::Warning);
    p.refresh(20000);  // more than 10 s after it
    CHECK(p.view().networkHealthSeverity == Severity::Ok);
    backend.health_.blocksDropped = 0;  // a new network session (mode or room change)
    for (uint64_t t = 20500; t <= 30000; t += 500) p.refresh(t);
    CHECK(p.view().networkHealthSeverity == Severity::Ok);
}

TEST_CASE("an empty card that can be recorded to says where audio files go") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.recorder.available = true;
    DeviceBackend backend(s);
    UiPresenter p(backend);
    p.showScreen(Screen::Player);
    REQUIRE(p.view().screen == Screen::Player);
    CHECK(p.view().tracks.empty());
    CHECK(p.view().recordAvailable);
    CHECK(p.view().playerEmptyText.find("tracks folder") != std::string::npos);
}

namespace {

// A node that makes rooms: the package's Studio, a room made here with a local name, one joined by code (active), one member in
// it and a slot still waiting
domain::DeviceState roomsState() {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.roomsEditable = true;
    s.playerName = "Alice";
    s.rooms = {{"studio", "Studio", "", ""}, {"ab23cd45ef01", "Friday", "AB23CD45EF01", "Friday"}, {"7e1f2a9c11b0", "7E1F-2A9C-11B0", "7E1F2A9C11B0", ""}};
    s.roomIndex = 2;
    s.streams = {{1, "Guitar", 0.0f, false, false, true}, {100, "Bob", 0.0f, false, true, true}, {101, "Player 3", 0.0f, false, true, false}};
    return s;
}

}  // namespace

TEST_CASE("a node that makes rooms shows the code of the active room, its members and what can be done") {
    DeviceBackend backend(roomsState());
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Rooms);
    const ViewModel& v = p.view();
    CHECK(v.roomsEditable);
    CHECK(v.roomActive);
    CHECK(v.roomManaged);
    CHECK(v.roomCode == "7E1F-2A9C-11B0");
    REQUIRE(v.rooms.size() == 3);
    CHECK(v.rooms[0].detail.empty());          // a package room
    CHECK(v.rooms[1].text == "Friday");
    CHECK(v.rooms[1].detail == "AB23-CD45-EF01");   // a named room shows its code
    CHECK(v.rooms[2].active);
    CHECK(v.rooms[2].detail == "Connected");
    // Only the member who is there is listed
    REQUIRE(v.streams.size() == 2);
    CHECK(v.streams[1].name == "Bob");

    // Settings shows the player name
    p.showScreen(Screen::Settings);
    CHECK(p.view().playerName == "Alice");
    bool found = false;
    for (const auto& kv : p.view().info) found = found || (kv.first == "Player" && kv.second == "Alice");
    CHECK(found);
}

TEST_CASE("a node without rooms that can make them still has the Rooms tab") {
    domain::DeviceState s = testing::makeUiDeviceState();
    s.rooms.clear();
    s.roomIndex = -1;
    s.roomsEditable = true;
    DeviceBackend backend(s);
    UiPresenter p(backend);
    p.refresh(0);
    CHECK(p.view().networked);
    p.showScreen(Screen::Rooms);
    CHECK(p.view().screen == Screen::Rooms);
    CHECK(p.view().roomStatus == "No room yet: create one, or join with a code");
    CHECK_FALSE(p.view().roomActive);
}

TEST_CASE("room intents send their commands; the dialogs check what is typed") {
    DeviceBackend backend(roomsState());
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Rooms);

    p.createRoom();
    CHECK(backend.last.type == domain::CommandType::CreateRoom);

    p.requestJoinRoom();
    CHECK(p.view().saveDialog == SaveDialog::RoomCode);
    CHECK(p.view().saveDialogButton == "Join");
    p.setCloneName("7e1f-2a9c-11b");
    CHECK_FALSE(p.view().cloneNameValid);
    const int before = backend.submitted;
    p.confirmSave();
    CHECK(backend.submitted == before);  // nothing sent for 7 characters
    p.setCloneName("ab23 cd45 ef01");
    CHECK(p.view().cloneNameValid);
    p.confirmSave();
    CHECK(backend.last.type == domain::CommandType::JoinRoom);
    CHECK(backend.last.text == "AB23CD45EF01");
    CHECK(p.view().saveDialog == SaveDialog::None);

    p.requestRoomRename();
    CHECK(p.view().saveDialog == SaveDialog::RoomName);
    CHECK(p.view().cloneName.empty());  // the room has no local name yet
    CHECK(p.view().cloneNameValid);     // empty is allowed: the code is shown
    p.setCloneName("Rehearsal");
    p.confirmSave();
    CHECK(backend.last.type == domain::CommandType::RenameRoom);
    CHECK(backend.last.index == 2);
    CHECK(backend.last.text == "Rehearsal");

    p.requestRoomForget();
    CHECK(p.view().saveDialog == SaveDialog::ConfirmForget);
    CHECK(p.view().saveDialogText == "Forget 7E1F-2A9C-11B0?");
    p.confirmSave();
    CHECK(backend.last.type == domain::CommandType::ForgetRoom);
    CHECK(backend.last.index == 2);

    p.leaveRoom();
    CHECK(backend.last.type == domain::CommandType::LeaveRoom);

    // A room dialog dies when the screen changes
    p.requestRoomRename();
    p.showScreen(Screen::Home);
    CHECK(p.view().saveDialog == SaveDialog::None);

    p.showScreen(Screen::Settings);
    p.requestPlayerName();
    CHECK(p.view().saveDialog == SaveDialog::PlayerName);
    CHECK(p.view().cloneName == "Alice");
    p.setCloneName("   ");
    CHECK_FALSE(p.view().cloneNameValid);
    p.setCloneName(" Baptiste ");
    p.confirmSave();
    CHECK(backend.last.type == domain::CommandType::SetPlayerName);
    CHECK(backend.last.text == "Baptiste");
}

TEST_CASE("a package room cannot be renamed or forgotten, and a node without rooms of its own has no room actions") {
    domain::DeviceState s = roomsState();
    s.roomIndex = 0;  // the package's Studio
    DeviceBackend backend(s);
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Rooms);
    CHECK_FALSE(p.view().roomManaged);
    CHECK(p.view().roomCode.empty());
    p.requestRoomRename();
    p.requestRoomForget();
    CHECK(p.view().saveDialog == SaveDialog::None);

    domain::DeviceState fixed = testing::makeUiDeviceState();  // a package with rooms on a node that makes none
    DeviceBackend backend2(fixed);
    UiPresenter q(backend2);
    q.refresh(0);
    q.showScreen(Screen::Rooms);
    CHECK_FALSE(q.view().roomsEditable);
    const int before = backend2.submitted;
    q.createRoom();
    q.requestJoinRoom();
    q.showScreen(Screen::Settings);
    q.requestPlayerName();
    CHECK(backend2.submitted == before);
    CHECK(q.view().saveDialog == SaveDialog::None);
}

TEST_CASE("Settings opens the licenses of this build; a row shows its text a page at a time, Back goes up") {
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Settings);
    p.openLicenses();
    CHECK(p.view().screen == Screen::Licenses);
    const notices::NoticeList notices = notices::thirdParty();
    REQUIRE(p.view().licenseRows.size() == notices.count);
    CHECK(p.view().licenseText.empty());
    bool aoo = false, lvgl = false;
    size_t apache = notices.count;
    for (size_t i = 0; i < notices.count; ++i) {
        CHECK(std::string(notices.items[i].text).size() > 100);  // a whole license, not a name
        aoo = aoo || p.view().licenseRows[i].text.find("AoO") == 0;
        lvgl = lvgl || p.view().licenseRows[i].text == "LVGL";
        if (std::string(notices.items[i].text).find("Apache License") != std::string::npos) apache = i;  // not the same component on every platform
    }
    CHECK(aoo);
    CHECK(lvgl);

    // A long text (the Apache License) is cut into pages
    REQUIRE(apache < notices.count);
    p.selectLicenseRow(static_cast<int>(apache));
    CHECK(p.view().licenseText == licensePages(notices.items[apache].text, 2400).front());
    CHECK(p.view().licensePageText == "Page 1 of " + std::to_string(licensePages(notices.items[apache].text, 2400).size()));
    CHECK_FALSE(p.view().licensePrev);
    CHECK(p.view().licenseNext);
    const std::string first = p.view().licenseText;
    p.stepLicensePage(1);
    CHECK(p.view().licenseText != first);
    CHECK(p.view().licensePrev);
    p.stepLicensePage(-5);
    CHECK(p.view().licenseText == first);

    p.closeLicenses();
    CHECK(p.view().screen == Screen::Licenses);
    CHECK(p.view().licenseText.empty());
    p.selectLicenseRow(static_cast<int>(notices.count));  // no such row
    CHECK(p.view().licenseText.empty());
    p.closeLicenses();
    CHECK(p.view().screen == Screen::Settings);
}

TEST_CASE("a license text becomes printable ASCII pages cut at line ends") {
    CHECK(licensePages("", 10).empty());
    CHECK(licensePages("Copyright \xC2\xA9 2020 J\xC3\xA9r\xC3\xB4me\r\n\t\xE2\x80\x9Cquoted\xE2\x80\x9D", 100) ==
          std::vector<std::string>{"Copyright (c) 2020 J?r?me\n    \"quoted\""});
    const auto pages = licensePages("aaaa\nbbbb\ncccc\n", 11);
    CHECK(pages == std::vector<std::string>{"aaaa\nbbbb\n", "cccc\n"});
    // A line longer than a page is cut where it must
    CHECK(licensePages("abcdefghij", 4) == std::vector<std::string>{"abcd", "efgh", "ij"});
    // A sequence cut short at the end of the text does not read past it
    CHECK(licensePages("x\xE2\x80", 10) == std::vector<std::string>{"x?"});
}

TEST_CASE("a delay's tempo is tapped, its note takes the place of the time, and a time set by hand takes over again") {
    using domain::EffectParamState;
    domain::DeviceState s = testing::makeUiDeviceState();
    domain::EffectState e{"delay_single", "Single delay", "delay_single", true, true, true, {}};
    e.params = {EffectParamState{"Note", "", 0.0f, 10.0f, 1.0f, 0.0f, {"Off", "1/2", "1/4 dotted", "1/4", "1/4 triplet", "1/8 dotted", "1/8", "1/8 triplet", "1/16 dotted", "1/16", "1/16 triplet"}, "note"},
                EffectParamState{"Tempo", "BPM", 40.0f, 300.0f, 1.0f, 120.0f, {}, "tempo"},
                EffectParamState{"Time", "ms", 20.0f, 1000.0f, 10.0f, 380.0f, {}, "time_ms"}};
    s.effects.insert(s.effects.begin() + 2, e);
    testing::numberSlots(s.effects);
    DeviceBackend backend(s);
    UiPresenter p(backend);
    const auto value = [&](size_t param) { return backend.state()->effects[2].params[param].value; };
    uint64_t now = 10000;
    const auto tapAfter = [&](uint64_t ms) {
        now += ms;
        p.refresh(now);
        p.tapTempo(2);
    };
    p.refresh(now);
    CHECK(p.view().effects[2].params[1].tap);
    CHECK_FALSE(p.view().effects[2].params[2].idle);

    tapAfter(0);
    CHECK(value(1) == 120.0f);  // one beat says nothing
    tapAfter(600);
    CHECK(value(1) == 100.0f);
    CHECK(value(0) == 3.0f);  // the delay follows: a quarter note
    CHECK(p.view().effects[2].params[2].idle);
    CHECK(p.view().effects[2].params[2].valueText == "set by the note");
    tapAfter(40);  // a bounce does not count
    tapAfter(590);
    tapAfter(570);
    CHECK(value(1) == 100.0f);  // the mean of the beats
    tapAfter(400);              // another tempo begins
    tapAfter(400);
    CHECK(value(1) == 150.0f);
    tapAfter(5000);  // after a pause too
    CHECK(value(1) == 150.0f);
    tapAfter(500);
    CHECK(value(1) == 120.0f);

    p.setEffectParam(2, 0, 5.0f);
    tapAfter(500);
    CHECK(value(0) == 5.0f);  // a chosen note stays
    p.setEffectParam(2, 2, 400.0f);
    CHECK(value(0) == 0.0f);
    CHECK(value(2) == 400.0f);
    p.tapTempo(0);  // an effect without a tempo, or no effect at all
    p.tapTempo(-1);
    p.tapTempo(99);
}

TEST_CASE("settings looks for a firmware update, asks before installing it and restarts on it") {
    using State = UpdateInfo::State;
    DeviceBackend backend;
    UiPresenter p(backend);
    uint64_t now = 0;
    const auto show = [&](State state) {
        backend.update.state = state;
        p.refresh(now += 1000);
    };
    p.showScreen(Screen::Settings);
    show(State::Idle);
    CHECK_FALSE(p.view().updateVisible);  // not a pedal
    p.touchUpdate();
    CHECK(backend.updateChecks == 0);

    backend.update.supported = true;
    show(State::Idle);
    CHECK(p.view().updateVisible);
    CHECK(p.view().updateText == "Check for updates");
    p.touchUpdate();
    CHECK(backend.updateChecks == 1);
    show(State::Checking);
    p.touchUpdate();  // already looking
    CHECK(backend.updateChecks == 1);
    show(State::UpToDate);
    CHECK(p.view().updateText == "Up to date");

    backend.update.version = "0.2.0";
    show(State::Available);
    CHECK(p.view().updateText == "Install version 0.2.0");
    p.touchUpdate();
    CHECK(p.view().saveDialog == SaveDialog::ConfirmUpdate);
    CHECK(backend.updateInstalls == 0);
    p.cancelSaveDialog();
    CHECK(backend.updateInstalls == 0);
    p.touchUpdate();
    p.showScreen(Screen::Home);  // the question does not outlive its screen
    CHECK(p.view().saveDialog == SaveDialog::None);
    p.showScreen(Screen::Settings);
    p.touchUpdate();
    p.confirmSave();
    CHECK(backend.updateInstalls == 1);
    CHECK(p.view().saveDialog == SaveDialog::None);

    backend.update.percent = 45;
    show(State::Installing);
    CHECK(p.view().updateText == "Installing 45%, do not unplug");
    p.touchUpdate();
    CHECK(backend.updateInstalls == 1);
    show(State::Installed);
    CHECK(backend.restarts == 0);
    p.touchUpdate();
    CHECK(backend.restarts == 1);

    backend.update.error = "connection lost";
    show(State::Failed);
    CHECK(p.view().updateText == "Not updated: connection lost");
    CHECK(p.view().updateSeverity == Severity::Error);
    p.touchUpdate();  // tries again
    CHECK(backend.updateChecks == 2);
}

TEST_CASE("a computer's app announces a later version once and opens its download in the browser") {
    using State = UpdateInfo::State;
    domain::DeviceState state = jamzero::testing::makeUiDeviceState();
    state.recorder.recording = true;  // a download stops nothing
    DeviceBackend backend(state);
    backend.update.supported = true;
    backend.update.download = true;
    UiPresenter p(backend);
    uint64_t now = 0;
    const auto show = [&](State s) {
        backend.update.state = s;
        p.refresh(now += 1000);
    };
    show(State::Checking);  // looking at start
    CHECK(p.view().message.empty());
    backend.update.version = "0.4.0";
    show(State::Available);
    CHECK(p.view().message == "JamZero 0.4.0 is available: Settings");
    p.refresh(now += 5000);
    CHECK(p.view().message.empty());
    show(State::Available);
    CHECK(p.view().message.empty());  // said once

    p.showScreen(Screen::Settings);
    CHECK(p.view().updateText == "Download version 0.4.0");
    p.touchUpdate();
    CHECK(p.view().saveDialog == SaveDialog::None);  // nothing to confirm: the browser downloads it
    CHECK(backend.updateInstalls == 1);
    CHECK(p.view().message == "The browser downloads version 0.4.0");

    backend.update.version = "0.5.0";  // a later check finds another
    show(State::Available);
    CHECK(p.view().message == "JamZero 0.5.0 is available: Settings");
}

TEST_CASE("a recording is not cut by a firmware update") {
    domain::DeviceState state = jamzero::testing::makeUiDeviceState();
    state.recorder.recording = true;
    DeviceBackend backend(state);
    backend.update.supported = true;
    backend.update.version = "0.2.0";
    UiPresenter p(backend);
    p.showScreen(Screen::Settings);
    for (const auto s : {UpdateInfo::State::Available, UpdateInfo::State::Installed}) {
        backend.update.state = s;
        p.touchUpdate();
        CHECK(p.view().saveDialog == SaveDialog::None);
        CHECK(p.view().message == "Stop the recording first");
    }
    CHECK(backend.updateInstalls == 0);
    CHECK(backend.restarts == 0);
}

TEST_CASE("A preset of the site is asked by its code and joins the list") {
    using Download = PresetDownloadInfo::State;
    DeviceBackend backend;
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Presets);
    CHECK_FALSE(p.view().canDownloadPresets);
    p.requestPresetDownload();
    CHECK(p.view().saveDialog == SaveDialog::None);

    backend.download.supported = true;
    p.refresh(1000);
    CHECK(p.view().canDownloadPresets);
    p.requestPresetDownload();
    REQUIRE(p.view().saveDialog == SaveDialog::PresetCode);
    p.setCloneName("48291");
    CHECK_FALSE(p.view().cloneNameValid);
    p.confirmSave();
    CHECK(backend.downloadCode.empty());
    p.setCloneName("482913");
    CHECK(p.view().cloneNameValid);
    p.confirmSave();
    CHECK(backend.downloadCode == "482913");
    CHECK(p.view().saveDialog == SaveDialog::None);
    CHECK(p.view().message == "Getting the preset...");

    // Its answer becomes a preset, chosen at once
    backend.downloaded = "{}";
    backend.download.state = Download::Ready;
    p.refresh(1100);
    CHECK(backend.last.type == domain::CommandType::ImportPreset);
    CHECK(backend.last.text == "{}");
    CHECK(p.view().message == "Preset: Imported");
    const int sent = backend.submitted;
    p.refresh(1200);
    CHECK(backend.submitted == sent);  // once

    // A link of the site starts a download without the dialog; a failure says why
    backend.downloadPreset("111111");
    p.showScreen(Screen::Home);
    backend.download.state = Download::Failed;
    backend.download.error = "this code is wrong or has expired";
    p.refresh(1300);
    CHECK(p.view().message == "No preset: this code is wrong or has expired");
    CHECK(backend.submitted == sent);

    // Unsaved edits: the preset waits in the list
    REQUIRE(backend.submit(domain::Command::setEffectEnabled(1, false)) == domain::CommandStatus::Ok);
    if (backend.state()->presetModified) {
        backend.download.state = Download::Ready;
        p.refresh(1400);
        CHECK(p.view().message == "Imported added to your presets");
    }
}

TEST_CASE("A pedal without a card says what a downloaded preset needs") {
    domain::DeviceState state = jamzero::testing::makeUiDeviceState();
    state.presetsWritable = false;
    DeviceBackend backend(state);
    backend.download.supported = true;
    UiPresenter p(backend);
    p.refresh(0);
    p.showScreen(Screen::Presets);
    p.requestPresetDownload();
    CHECK(p.view().saveDialog == SaveDialog::None);
    CHECK(p.view().message == "A microSD card is needed to keep presets");
}
