#pragma once

#include <algorithm>

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "jamzero/domain/device.hpp"
#include "jamzero/ui/backend.hpp"

namespace jamzero::testing {

// Zone and place of every slot row, as the controller numbers them: before the amp row, then after it; an "add" row follows the stages
inline void numberSlots(std::vector<domain::EffectState>& rows) {
    domain::EffectZone zone = domain::EffectZone::BeforeAmp;
    int position = 0;
    for (auto& r : rows) {
        if (!r.slot && r.id == "amp") {
            zone = domain::EffectZone::AfterAmp;
            position = 0;
        }
        if (!r.slot) continue;
        r.zone = zone;
        r.position = position++;
    }
}

// The effects of a guitar preset as the controller reports them (same ranges as the effect table)
inline std::vector<domain::EffectState> makeUiEffects() {
    using domain::EffectParamState;
    using domain::EffectState;
    auto level = [](const char* name, float lo, float hi, float value) { return EffectParamState{name, "dB", lo, hi, 1.0f, value, {}, {}}; };
    std::vector<EffectState> rows = {
        EffectState{"trim", "Input trim", "", false, false, true, {level("Level", -24.0f, 24.0f, -2.0f)}},
        EffectState{"gate", "Noise gate", "", false, true, false, {level("Threshold", -100.0f, 0.0f, -50.0f), EffectParamState{"Release", "ms", 10.0f, 1000.0f, 10.0f, 100.0f, {}, {}}}},
        EffectState{"", "", "", true, false, true, {}},  // empty slot before the amp
        EffectState{"amp", "Amp", "", false, true, true, {}},
        EffectState{"cab", "Cabinet", "", false, true, true, {}},
        EffectState{"eq", "EQ", "", false, true, false, {level("Low", -18.0f, 18.0f, 0.0f), level("Mid", -18.0f, 18.0f, 0.0f), level("High", -18.0f, 18.0f, 0.0f)}},
        EffectState{"", "", "", true, false, true, {}},  // empty slot after the amp
        EffectState{"output", "Output level", "", false, false, true, {level("Level", -60.0f, 12.0f, -3.0f)}},
    };
    numberSlots(rows);
    return rows;
}

// The same chain with an amp model that has knobs: six main ones and fourteen behind "More settings" (same table as the amp's)
inline std::vector<domain::EffectState> makeUiKnobAmpEffects() {
    using domain::EffectParamState;
    auto knob = [](const char* name, float lo, float hi, float value) { return EffectParamState{name, "", lo, hi, 0.1f, value, {}, {}}; };
    std::vector<domain::EffectState> effects = makeUiEffects();
    domain::EffectState& amp = effects[3];
    amp.params = {
        knob("Gain", 0.0f, 10.0f, 6.5f), knob("Bass", -5.0f, 5.0f, 0.0f), knob("Middle", -5.0f, 5.0f, 1.2f), knob("Treble", -5.0f, 5.0f, -0.8f),
        knob("Presence", -5.0f, 5.0f, 0.0f), EffectParamState{"Volume", "dB", -12.0f, 12.0f, 0.5f, -3.0f, {}, {}},
        knob("Definition", 0.0f, 10.0f, 5.0f), knob("Clarity", 0.0f, 10.0f, 0.0f), knob("Power sagging", 0.0f, 10.0f, 0.0f), knob("Pick", -5.0f, 5.0f, 0.0f),
        knob("Compressor", 0.0f, 10.0f, 0.0f), knob("Tube shape", 0.0f, 10.0f, 3.3f), knob("Tube bias", 0.0f, 10.0f, 0.0f), knob("Direct mix", 0.0f, 10.0f, 0.0f),
        knob("Clean sense", -5.0f, 5.0f, 0.0f), knob("Distortion sense", -5.0f, 5.0f, 0.0f), knob("Noise gate", 0.0f, 10.0f, 0.0f),
        knob("Cab high shift", -5.0f, 5.0f, 0.0f), knob("Cab low shift", -5.0f, 5.0f, 0.0f), knob("Cab character", -5.0f, 5.0f, 0.0f),
    };
    amp.mainParams = 6;
    return effects;
}

// The stage types a slot can hold, as the controller reports them
inline std::vector<domain::EffectTypeInfo> makeUiEffectTypes() {
    return {{"fuzz_maker", "Fuzz Maker", "drive", "Drive", "Fuzz Maker"},
            {"delay_single", "Single delay", "delay", "Delay", "Single"},
            {"delay_dual", "Dual delay", "delay", "Delay", "Dual"},
            {"delay_twotap", "TwoTap delay", "delay", "Delay", "TwoTap"},
            {"delay_serial", "Serial TwoTap delay", "delay", "Delay", "Serial TwoTap"},
            {"delay_rhythm", "Rhythm delay", "delay", "Delay", "Rhythm"},
            {"pitch", "Pitch", "pitch", "Pitch", "Pitch shifter"}};
}

// Device state used by the UI tests: a connected guitar node with four presets and two rooms
inline domain::DeviceState makeUiDeviceState() {
    domain::DeviceState s;
    s.playerName = "Guitar Node";
    s.mode = domain::DeviceMode::Guitar;
    s.presets = {{"clean", "Clean", ""}, {"crunch", "Crunch", ""}, {"lead", "Lead", ""}, {"ambient", "Ambient", ""}};
    s.presetIndex = 0;
    s.rooms = {{"studio", "Studio", "", ""}, {"garage", "Garage", "", ""}};
    s.roomIndex = 0;
    s.connection = domain::ConnectionState::Connected;
    s.volumeDb = -12.0f;
    s.effects = makeUiEffects();
    s.effectTypes = makeUiEffectTypes();
    s.presetsWritable = true;
    s.tuner.available = true;
    return s;
}

// A guitar node whose presets sit in folders and whose card has a library of models and impulse responses
inline domain::DeviceState makeUiLibraryState() {
    domain::DeviceState s = makeUiDeviceState();
    s.presets = {{"clean", "Clean", ""}, {"crunch", "Crunch", ""}, {"slow", "Slow blues", "Blues"}, {"shuffle", "Shuffle", "Blues"},
                 {"encore", "Encore", "Blues/Live"}, {"ambient", "Ambient", "Pads"}};
    s.presetIndex = 4;  // Encore, in Blues/Live
    s.models = {{"models/clean-amp.json", "clean-amp", ""}, {"models/Fender/Twin.nam", "Twin", "Fender"},
                {"models/Marshall/JCM800 (crunch).nam", "JCM800 (crunch)", "Marshall"}, {"models/Marshall/Plexi.nam", "Plexi", "Marshall"}};
    s.cabinets = {{"impulses/clean-cab.wav", "clean-cab", ""}};
    s.modelPath = "models/Marshall/Plexi.nam";
    s.cabinetPath = "impulses/clean-cab.wav";
    return s;
}

// A guitar node whose preset has a pitch sequencer before the amp, four of its steps used
inline domain::DeviceState makeUiSequencerState() {
    using domain::EffectParamState;
    domain::DeviceState s = makeUiDeviceState();
    s.effectTypes.push_back({"pitch_sequencer", "Pitch sequencer", "pitch", "Pitch", "Sequencer"});
    domain::EffectState e{"pitch_sequencer", "Pitch sequencer", "pitch_sequencer", true, true, true, {}};
    e.params = {EffectParamState{"Tempo", "BPM", 40.0f, 300.0f, 1.0f, 120.0f, {}, "tempo"},
                EffectParamState{"Division", "", 0.0f, 5.0f, 1.0f, 3.0f, {"1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"}, {}},
                EffectParamState{"Steps", "", 1.0f, 16.0f, 1.0f, 4.0f, {}, {}},
                EffectParamState{"Glide", "ms", 1.0f, 200.0f, 1.0f, 1.0f, {}, {}},
                EffectParamState{"Mix", "%", 0.0f, 100.0f, 5.0f, 55.0f, {}, {}}};
    const float pattern[16] = {-12, 0, 12, 0, 12, 0, -12, 0, 12, 0, 12, 0, -12, 0, 12, 0};
    for (int i = 0; i < 16; ++i) e.params.push_back(EffectParamState{"Step " + std::to_string(i + 1), "st", -24.0f, 24.0f, 1.0f, pattern[i], {}, {}});
    e.stepCountParam = 2;
    e.firstStepParam = 5;
    s.effects.insert(s.effects.begin() + 2, e);
    numberSlots(s.effects);
    return s;
}

// A guitar node playing the "Crunch" preset, whose amp has knobs
inline domain::DeviceState makeUiKnobAmpState() {
    domain::DeviceState s = makeUiDeviceState();
    s.presetIndex = 1;
    s.effects = makeUiKnobAmpEffects();
    return s;
}

// An audio-interface node listening to two remote players, no guitar chain
inline domain::DeviceState makeUiAudioState() {
    domain::DeviceState s = makeUiDeviceState();
    s.playerName = "JamZero";
    s.mode = domain::DeviceMode::Audio;
    s.presets.clear();
    s.presetIndex = -1;
    s.effects.clear();
    s.presetsWritable = false;
    s.tuner = domain::TunerState{};
    s.streams = {{1, "Drums", -6.0f, false, true}, {2, "Bass", 0.0f, false, true}};
    return s;
}

// A guitar node whose card has three backing tracks, nothing playing
inline domain::DeviceState makeUiPlayerState() {
    domain::DeviceState s = makeUiDeviceState();
    s.tracks = {{"tracks/Blues in A.mp3", "Blues in A", "", false}, {"tracks/Funk groove.mp3", "Funk groove", "", false}, {"tracks/Slow ballad.mp3", "Slow ballad", "", false}};
    s.streams = {{domain::kTrackStreamId, "Track", 0.0f, false}};
    return s;
}

// A card that can be recorded to, with two recordings next to the backing tracks
inline domain::DeviceState makeUiRecorderState() {
    domain::DeviceState s = makeUiPlayerState();
    s.tracks.insert(s.tracks.begin(), {{"recordings/rec-001.wav", "rec-001", "recordings", true},
                                       {"recordings/Riff idea.wav", "Riff idea", "recordings", true}});
    s.recorder.available = true;
    return s;
}

// UI backend over a plain domain::Device, with health and failures under the test's control
class DeviceBackend final : public ui::IUiBackend {
public:
    explicit DeviceBackend(domain::DeviceState state = makeUiDeviceState(), domain::DeviceCapabilities caps = {})
        : device_(std::move(state), caps) {}

    std::shared_ptr<const domain::DeviceState> state() override { return device_.snapshot(); }
    domain::DeviceCapabilities capabilities() override { return device_.capabilities(); }
    ui::HealthInfo health() override { return health_; }
    ui::DeviceInfo info() override { return info_; }
    // The firmware update as a pedal's updater reports it; the calls are counted
    ui::UpdateInfo updateInfo() override { return update; }
    bool checkForUpdate() override { return ++updateChecks > 0; }
    bool installUpdate() override { return ++updateInstalls > 0; }
    void restart() override { ++restarts; }
    // A preset download as the devices report it: the test plays the server
    ui::PresetDownloadInfo presetDownload() override { return download; }
    bool downloadPreset(const std::string& code) override {
        downloadCode = code;
        download.state = ui::PresetDownloadInfo::State::Downloading;
        return true;
    }
    std::string takePreset() override {
        download.state = ui::PresetDownloadInfo::State::Idle;
        return downloaded;
    }
    ui::PresetDownloadInfo download;
    std::string downloadCode, downloaded;
    ui::UpdateInfo update;
    int updateChecks = 0, updateInstalls = 0, restarts = 0;
    domain::CommandStatus submit(const domain::Command& command) override {
        // The screens that list files ask for a fresh list now and then; counted apart so the tests see the user's commands
        if (command.type == domain::CommandType::RescanLibrary) {
            ++rescans;
            return domain::CommandStatus::Ok;
        }
        ++submitted;
        last = command;
        if (forcedStatus) return *forcedStatus;
        // Choosing a library file as the node controller does it: the path is kept and the preset is modified
        if (command.type == domain::CommandType::SetModel || command.type == domain::CommandType::SetCabinet) {
            const auto state = device_.snapshot();
            const bool model = command.type == domain::CommandType::SetModel;
            const auto& items = model ? state->models : state->cabinets;
            const bool known = command.text.empty() ||
                               std::any_of(items.begin(), items.end(), [&](const domain::LibraryItem& i) { return i.path == command.text; });
            if (!known) return domain::CommandStatus::InvalidArgument;
            if (!loadFailsWith.empty() && command.text == loadFailsWith) return domain::CommandStatus::Failed;
            device_.setChainFiles(model ? command.text : state->modelPath, model ? state->cabinetPath : command.text, state->effects, true);
            return domain::CommandStatus::Ok;
        }
        // Saving as the node controller does it: the edits become the saved state, a clone is appended and selected
        if (command.type == domain::CommandType::ImportPreset) {
            const auto state = device_.snapshot();
            if (!state->presetsWritable) return domain::CommandStatus::Unsupported;
            auto presets = state->presets;
            presets.push_back({"imported", "Imported", ""});
            device_.setPresets(presets, state->presetModified ? state->presetIndex : static_cast<int32_t>(presets.size() - 1));
            return domain::CommandStatus::Ok;
        }
        if (command.type == domain::CommandType::SavePreset || command.type == domain::CommandType::ClonePreset) {
            const auto state = device_.snapshot();
            if (!state->presetsWritable) return domain::CommandStatus::Unsupported;
            if (command.type == domain::CommandType::ClonePreset) {
                auto presets = state->presets;
                const std::string name = command.text.empty() ? "Copy" : command.text;
                presets.push_back({"clone-" + std::to_string(presets.size()), name, ""});
                device_.setPresets(presets, static_cast<int32_t>(presets.size() - 1));
            }
            device_.setEffects(state->effects, false);
            return domain::CommandStatus::Ok;
        }
        // Playing as the node controller does it: the player state follows, a failure keeps the error for the screen
        if (command.type == domain::CommandType::PlayTrack) {
            const auto state = device_.snapshot();
            if (command.index < 0 || static_cast<size_t>(command.index) >= state->tracks.size()) return domain::CommandStatus::InvalidArgument;
            domain::PlayerState p;
            if (!playFailsWith.empty()) {
                p.error = playFailsWith;
                device_.setPlayer(p);
                return domain::CommandStatus::Failed;
            }
            p.state = domain::PlaybackState::Playing;
            p.trackIndex = command.index;
            p.loop = state->player.loop;
            p.durationMs = 125000;
            p.durationExact = true;
            device_.setPlayer(p);
            return domain::CommandStatus::Ok;
        }
        if (command.type == domain::CommandType::SeekTrack) {
            domain::PlayerState p = device_.snapshot()->player;
            if (p.state == domain::PlaybackState::Stopped) return domain::CommandStatus::Failed;
            p.state = domain::PlaybackState::Playing;
            p.positionMs = static_cast<uint32_t>(command.index);
            device_.setPlayer(p);
            return domain::CommandStatus::Ok;
        }
        if (command.type == domain::CommandType::StopTrack) {
            domain::PlayerState p = device_.snapshot()->player;
            p.state = domain::PlaybackState::Stopped;
            p.positionMs = 0;
            p.durationMs = 0;
            device_.setPlayer(p);
            return domain::CommandStatus::Ok;
        }
        // Loop, recording, rename and delete as the node controller does them
        if (command.type == domain::CommandType::SetTrackLoop) {
            domain::PlayerState p = device_.snapshot()->player;
            p.loop = command.flag;
            device_.setPlayer(p);
            return domain::CommandStatus::Ok;
        }
        if (command.type == domain::CommandType::Record) {
            const auto state = device_.snapshot();
            domain::RecorderState r = state->recorder;
            if (!r.available) return domain::CommandStatus::Unsupported;
            if (command.flag && !r.recording) {
                r.recording = true;
                r.path = "recordings/rec-002.wav";
                r.elapsedMs = 0;
            } else if (!command.flag && r.recording) {
                r.recording = false;
                auto tracks = state->tracks;
                tracks.insert(tracks.begin() + 1, {r.path, "rec-002", "recordings", true});
                const domain::PlayerState p = state->player;
                device_.setTracks(tracks);
                device_.setPlayer(p);
            }
            device_.setRecorder(r);
            return domain::CommandStatus::Ok;
        }
        if (command.type == domain::CommandType::RenameTrack || command.type == domain::CommandType::DeleteTrack) {
            const auto state = device_.snapshot();
            if (command.index < 0 || static_cast<size_t>(command.index) >= state->tracks.size()) return domain::CommandStatus::InvalidArgument;
            if (!state->tracks[static_cast<size_t>(command.index)].recording) return domain::CommandStatus::InvalidArgument;
            auto tracks = state->tracks;
            if (command.type == domain::CommandType::DeleteTrack) {
                tracks.erase(tracks.begin() + command.index);
            } else {
                tracks[static_cast<size_t>(command.index)].name = command.text;
                tracks[static_cast<size_t>(command.index)].id = "recordings/" + command.text + ".wav";
            }
            device_.setTracks(tracks);  // the player stops, as the controller stops a renamed or deleted file
            return domain::CommandStatus::Ok;
        }
        if (command.type == domain::CommandType::SetEffectType) return setEffectType(command);
        if (command.type == domain::CommandType::MoveEffect) return moveEffect(command);
        const domain::CommandStatus status = device_.apply(command);
        // Selecting a preset loads its saved effects, which drops any edits
        if (command.type == domain::CommandType::SelectPreset && domain::isAccepted(status) && !device_.snapshot()->effects.empty()) {
            device_.setEffects(makeUiEffects(), false);
        }
        // A mode change rebuilds the graph: only Guitar has a chain, and the edits are gone
        if (command.type == domain::CommandType::ChangeMode && domain::isAccepted(status)) {
            const bool chain = command.mode == domain::DeviceMode::Guitar;
            device_.setEffects(chain ? makeUiEffects() : std::vector<domain::EffectState>{}, false);
        }
        return status;
    }

    domain::Device& device() { return device_; }

    // A standalone node with two outputs and two inputs; a device called "Broken" cannot be opened
    bool canSelectAudioDevices() override { return audioSelectable; }
    ui::AudioSetup audioSetup(bool listDevices) override {
        ui::AudioSetup a = audio;
        if (!listDevices) a.outputs.clear(), a.inputs.clear();
        if (listDevices) ++audioListings;
        return a;
    }
    bool selectAudioDevices(const ui::AudioSelection& s, std::string* error) override {
        if (s.output == "Broken" || s.input == "Broken") {
            if (error) *error = "cannot open the audio device";
            return false;
        }
        audio.output = s.output;
        audio.input = s.input;
        audio.capture = s.capture;
        audio.inputChannel = s.inputChannel;
        audio.outputOpen = s.output.empty() ? "Speakers" : s.output;
        audio.inputOpen = !s.capture ? "" : s.input.empty() ? "Microphone" : s.input;
        audio.inputChannelCount = !s.capture ? 0 : s.input == "Interface 4x4" ? 4 : 1;
        lastAudio = s;
        ++audioSelections;
        return true;
    }

    bool canOpenFolders() override { return foldersOpenable; }
    bool openFolder(const std::string& packageFolder) override {
        if (!foldersOpenable) return false;
        openedFolders.push_back(packageFolder);
        return true;
    }

    // Puts a stage on a slot row (a new empty slot follows it), or empties the row; parameters are one generic slider
    domain::CommandStatus setEffectType(const domain::Command& command) {
        std::vector<domain::EffectState> rows = device_.snapshot()->effects;
        const auto types = device_.snapshot()->effectTypes;
        if (command.index < 0 || command.index >= static_cast<int>(rows.size()) || !rows[static_cast<size_t>(command.index)].slot) return domain::CommandStatus::Unsupported;
        const size_t at = static_cast<size_t>(command.index);
        if (command.text.empty()) {
            if (rows[at].type.empty()) return domain::CommandStatus::Ok;
            rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(at));
        } else {
            const domain::EffectTypeInfo* info = nullptr;
            for (const domain::EffectTypeInfo& t : types) {
                if (t.id == command.text) info = &t;
            }
            if (!info) return domain::CommandStatus::InvalidArgument;
            const bool wasEmpty = rows[at].type.empty();
            rows[at] = domain::EffectState{info->id, info->name, info->id, true, true, true, {domain::EffectParamState{"Level", "%", 0.0f, 100.0f, 1.0f, 35.0f, {}, {}}}};
            if (wasEmpty) rows.insert(rows.begin() + static_cast<std::ptrdiff_t>(at) + 1, domain::EffectState{"", "", "", true, false, true, {}});
        }
        numberSlots(rows);
        device_.setEffects(std::move(rows), true);
        return domain::CommandStatus::Ok;
    }

    // Moves a stage as the node controller does: within its zone, or across the amp at the edge (the other zone has room)
    domain::CommandStatus moveEffect(const domain::Command& command) {
        std::vector<domain::EffectState> rows = device_.snapshot()->effects;
        if (command.index < 0 || command.index >= static_cast<int>(rows.size())) return domain::CommandStatus::InvalidArgument;
        const auto isStage = [&](int i) { return i >= 0 && i < static_cast<int>(rows.size()) && rows[static_cast<size_t>(i)].slot && !rows[static_cast<size_t>(i)].type.empty(); };
        if (!isStage(command.index)) return domain::CommandStatus::Unsupported;
        const int next = command.index + command.param;
        if (isStage(next)) {
            std::swap(rows[static_cast<size_t>(command.index)], rows[static_cast<size_t>(next)]);
        } else {
            // Across the amp: past the "add" row (or the last stage) and the amp, cabinet and EQ rows
            const domain::EffectState moved = rows[static_cast<size_t>(command.index)];
            const bool forward = command.param > 0;
            int stagesThere = 0;
            for (const auto& r : rows) {
                if (r.slot && !r.type.empty() && r.zone == (forward ? domain::EffectZone::AfterAmp : domain::EffectZone::BeforeAmp)) ++stagesThere;
            }
            if (stagesThere >= 4 || (forward && moved.zone != domain::EffectZone::BeforeAmp) || (!forward && moved.zone != domain::EffectZone::AfterAmp)) {
                return domain::CommandStatus::Unsupported;
            }
            rows.erase(rows.begin() + command.index);
            size_t at = 0;
            for (size_t i = 0; i < rows.size(); ++i) {
                if (forward && !rows[i].slot && rows[i].id == "eq") at = i + 1;  // first after the EQ
                if (!forward && rows[i].slot && rows[i].zone == domain::EffectZone::BeforeAmp) at = rows[i].type.empty() ? i : i + 1;  // before the "add" row
            }
            rows.insert(rows.begin() + static_cast<std::ptrdiff_t>(at), moved);
        }
        numberSlots(rows);
        device_.setEffects(std::move(rows), true);
        return domain::CommandStatus::Ok;
    }

    ui::HealthInfo health_{true, 0, 0, 0.0, 2, 2};
    ui::DeviceInfo info_{"0.1.0-test", "ESP32-P4 + ES8388 shield", "10.0.0.1:9000", 48000, 64};
    std::optional<domain::CommandStatus> forcedStatus;
    std::string playFailsWith;  // when set, PlayTrack fails and the player state carries this error
    int submitted = 0;
    int rescans = 0;
    domain::Command last;
    bool foldersOpenable = false;            // a computer: the folder buttons exist
    std::vector<std::string> openedFolders;  // what openFolder was asked for
    std::string loadFailsWith;               // SetModel / SetCabinet of this path fails
    bool audioSelectable = false;
    ui::AudioSetup audio{{{"Speakers", true}, {"Interface 4x4", false}, {"Broken", false}},
                         {{"Microphone", true}, {"Interface 4x4", false}},
                         "", "", true, 0, 1, true, "Speakers", "Microphone", 44100, 64};
    ui::AudioSelection lastAudio;
    int audioSelections = 0;
    int audioListings = 0;

private:
    domain::Device device_;
};

}  // namespace jamzero::testing
