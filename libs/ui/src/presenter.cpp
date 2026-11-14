#include "audionode/ui/presenter.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <functional>

namespace audionode::ui {

namespace {

using domain::CommandStatus;
using domain::ConnectionState;
using domain::DeviceMode;

constexpr DeviceMode kModes[] = {DeviceMode::Guitar, DeviceMode::Audio, DeviceMode::Monitor, DeviceMode::Jam};

// printf into a std::string
template <typename... Args>
std::string format(const char* fmt, Args... args) {
    char buf[160];
    std::snprintf(buf, sizeof(buf), fmt, args...);
    return buf;
}

std::string capitalized(const char* text) {
    std::string s = text;
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

Severity connectionSeverity(ConnectionState c) {
    switch (c) {
        case ConnectionState::Connected: return Severity::Ok;
        case ConnectionState::Connecting: return Severity::Warning;
        case ConnectionState::Failed: return Severity::Error;
        case ConnectionState::Disconnected: break;
    }
    return Severity::Neutral;
}

bool hasGuitarChain(DeviceMode m) { return m == DeviceMode::Guitar || m == DeviceMode::Jam; }

std::string volumeText(float db, bool muted) { return muted ? "MUTED" : format("%.0f dB", static_cast<double>(db)); }

// Gain is signed so that +0 and -0 read the same way on screen
std::string gainText(float db) { return format("%+.0f dB", static_cast<double>(db)); }

}  // namespace

UiPresenter::UiPresenter(IUiBackend& backend, uint32_t messageDurationMs) : backend_(backend), messageDurationMs_(messageDurationMs) {}

void UiPresenter::refresh(uint64_t nowMs) {
    nowMs_ = nowMs;
    if (!message_.empty() && nowMs_ >= messageUntilMs_) {
        message_.clear();
        dirty_ = true;
    }
    rebuild();
}

void UiPresenter::rebuild() {
    const auto state = backend_.state();
    const domain::DeviceCapabilities caps = backend_.capabilities();
    const HealthInfo health = backend_.health();
    const DeviceInfo info = backend_.info();

    // A pending choice dies when it is applied elsewhere or no longer exists
    const int presetCount = static_cast<int>(state->presets.size());
    if (pendingPreset_ >= presetCount || pendingPreset_ == state->presetIndex) pendingPreset_ = -1;

    // The second tab follows the mode: a mode switch moves the screen with it
    const bool guitarChain = hasGuitarChain(state->mode);
    if (guitarChain && screen_ == Screen::Mix) screen_ = Screen::Presets;
    if (!guitarChain && screen_ == Screen::Presets) screen_ = Screen::Mix;

    ViewModel v;
    v.screen = screen_;
    v.guitarChain = guitarChain;
    v.secondTabText = guitarChain ? "Presets" : "Mix";

    v.deviceName = state->name;
    v.modeText = capitalized(domain::deviceModeName(state->mode));
    v.connectionText = capitalized(domain::connectionStateName(state->connection));
    v.connectionSeverity = connectionSeverity(state->connection);

    const bool hasPreset = state->presetIndex >= 0 && state->presetIndex < presetCount;
    if (guitarChain) {
        v.presetNumber = hasPreset ? format("%02d", state->presetIndex + 1) : "--";
        v.presetName = hasPreset ? state->presets[static_cast<size_t>(state->presetIndex)].name : "No preset";
    } else {
        // Without a guitar chain the home screen names what the node does instead of a preset
        v.presetNumber = "";
        v.presetName = state->mode == DeviceMode::Monitor ? "Monitor mix" : "Audio interface";
    }
    const bool hasRoom = state->roomIndex >= 0 && state->roomIndex < static_cast<int>(state->rooms.size());
    v.roomName = hasRoom ? state->rooms[static_cast<size_t>(state->roomIndex)].name : "No room";
    v.volumeText = volumeText(state->volumeDb, state->muted);
    const float span = caps.maxVolumeDb - caps.minVolumeDb;
    const float fraction = span > 0.0f ? (state->volumeDb - caps.minVolumeDb) / span : 0.0f;
    v.volumePercent = static_cast<int>(std::lround(std::clamp(fraction, 0.0f, 1.0f) * 100.0f));
    v.inputGainText = gainText(state->inputGainDb);

    if (!health.available) {
        v.audioHealthText = "Audio: no data";
        v.audioHealthSeverity = Severity::Neutral;
    } else if (health.deadlineMisses == 0) {
        v.audioHealthText = "Audio OK";
        v.audioHealthSeverity = Severity::Ok;
    } else {
        v.audioHealthText = format("Audio: %llu late block%s", static_cast<unsigned long long>(health.deadlineMisses),
                                   health.deadlineMisses == 1 ? "" : "s");
        v.audioHealthSeverity = Severity::Warning;
    }
    switch (state->connection) {
        case ConnectionState::Connected:
            if (health.available && (health.blocksDropped > 0 || health.packetLossPercent > 1.0)) {
                v.networkHealthText = format("Network: %llu dropped, loss %.1f%%", static_cast<unsigned long long>(health.blocksDropped),
                                             health.packetLossPercent);
                v.networkHealthSeverity = Severity::Warning;
            } else {
                v.networkHealthText = health.available ? format("Network OK: %u peer%s, loss %.1f%%", health.activePeers,
                                                                health.activePeers == 1 ? "" : "s", health.packetLossPercent)
                                                       : std::string("Network OK");
                v.networkHealthSeverity = Severity::Ok;
            }
            break;
        case ConnectionState::Connecting:
            v.networkHealthText = "Network: connecting...";
            v.networkHealthSeverity = Severity::Warning;
            break;
        case ConnectionState::Failed:
            v.networkHealthText = "Network: failed";
            v.networkHealthSeverity = Severity::Error;
            break;
        case ConnectionState::Disconnected:
            v.networkHealthText = "Network: no peers";
            v.networkHealthSeverity = Severity::Neutral;
            break;
    }

    for (int i = 0; i < presetCount; ++i) {
        Row r;
        r.text = state->presets[static_cast<size_t>(i)].name;
        r.detail = format("%02d", i + 1);
        r.active = i == state->presetIndex;
        r.selected = i == pendingPreset_;
        v.presets.push_back(std::move(r));
    }
    v.confirmVisible = pendingPreset_ >= 0;
    if (v.confirmVisible) v.confirmText = "Activate " + state->presets[static_cast<size_t>(pendingPreset_)].name + "?";

    for (size_t i = 0; i < state->rooms.size(); ++i) {
        Row r;
        r.text = state->rooms[i].name;
        r.active = static_cast<int>(i) == state->roomIndex;
        if (r.active) r.detail = capitalized(domain::connectionStateName(state->connection));
        v.rooms.push_back(std::move(r));
    }
    v.roomStatus = hasRoom ? state->rooms[static_cast<size_t>(state->roomIndex)].name + ": " + v.connectionText
                           : (state->rooms.empty() ? "No rooms configured" : "Not in a room");

    for (const domain::StreamState& st : state->streams) {
        StreamRow r;
        r.name = st.name;
        r.gainDb = st.gainDb;
        r.muted = st.muted;
        r.gainText = st.muted ? "MUTED" : format("%+.0f dB", static_cast<double>(st.gainDb));
        v.streams.push_back(std::move(r));
    }
    v.mixStatus = state->streams.empty() ? "No remote streams" : format("%zu stream%s", state->streams.size(), state->streams.size() == 1 ? "" : "s");
    v.minStreamGainDb = caps.minVolumeDb;
    v.maxStreamGainDb = caps.maxVolumeDb;

    v.inputGainDb = state->inputGainDb;
    v.minGainDb = caps.minGainDb;
    v.maxGainDb = caps.maxGainDb;
    v.volumeDb = state->volumeDb;
    v.minVolumeDb = caps.minVolumeDb;
    v.maxVolumeDb = caps.maxVolumeDb;
    v.muted = state->muted;

    for (const DeviceMode m : kModes) {
        Row r;
        r.text = capitalized(domain::deviceModeName(m));
        r.active = m == state->mode;
        r.enabled = caps.supportsMode(m);
        v.modes.push_back(std::move(r));
    }
    v.info = {{"Firmware", info.firmwareVersion},
              {"Hardware", info.hardware},
              {"Device", state->name},
              {"Network", v.connectionText},
              {"Address", info.address.empty() ? std::string("-") : info.address},
              {"Audio", format("%u Hz, %u frames", info.sampleRate, info.blockFrames)}};

    v.message = message_;
    v.messageSeverity = messageSeverity_;

    std::string signature = v.describe();
    if (dirty_ || signature != signature_) {
        signature_ = std::move(signature);
        view_ = std::move(v);
        ++version_;
        dirty_ = false;
    }
}

void UiPresenter::notify(const std::string& text, Severity severity) {
    message_ = text;
    messageSeverity_ = severity;
    messageUntilMs_ = nowMs_ + messageDurationMs_;
}

void UiPresenter::send(const domain::Command& command, const std::function<std::string()>& successText) {
    const CommandStatus status = backend_.submit(command);
    const std::string text = isAccepted(status) ? successText() : std::string();
    switch (status) {
        case CommandStatus::Ok: notify(text, Severity::Ok); break;
        case CommandStatus::Clamped: notify(text + " (limited)", Severity::Warning); break;
        case CommandStatus::InvalidArgument: notify("Invalid value", Severity::Error); break;
        case CommandStatus::UnknownStream: notify("Unknown stream", Severity::Error); break;
        case CommandStatus::Unsupported: notify("Not supported on this device", Severity::Error); break;
        case CommandStatus::Failed: notify("Could not apply, previous setting kept", Severity::Error); break;
    }
    rebuild();
}

void UiPresenter::showScreen(Screen screen) {
    // Presets and Mix share the second tab; the mode decides which one exists
    const bool guitarChain = hasGuitarChain(backend_.state()->mode);
    if (screen == Screen::Presets && !guitarChain) screen = Screen::Mix;
    if (screen == Screen::Mix && guitarChain) screen = Screen::Presets;
    if (screen == screen_) return;
    screen_ = screen;
    pendingPreset_ = -1;  // leaving the list abandons an unconfirmed choice
    rebuild();
}

void UiPresenter::selectPresetRow(int row) {
    const auto state = backend_.state();
    if (row < 0 || row >= static_cast<int>(state->presets.size())) return;
    pendingPreset_ = row == state->presetIndex ? -1 : row;
    rebuild();
}

void UiPresenter::confirmPreset() {
    if (pendingPreset_ < 0) return;
    const auto state = backend_.state();
    if (pendingPreset_ >= static_cast<int>(state->presets.size())) {
        pendingPreset_ = -1;
        rebuild();
        return;
    }
    const std::string name = state->presets[static_cast<size_t>(pendingPreset_)].name;
    const int row = pendingPreset_;
    pendingPreset_ = -1;
    send(domain::Command::selectPreset(row), [&] { return "Preset: " + name; });
}

void UiPresenter::cancelPreset() {
    pendingPreset_ = -1;
    rebuild();
}

void UiPresenter::joinRoom(int row) {
    const auto state = backend_.state();
    if (row < 0 || row >= static_cast<int>(state->rooms.size()) || row == state->roomIndex) return;
    send(domain::Command::selectRoom(row), [&] { return "Room: " + state->rooms[static_cast<size_t>(row)].name; });
}

void UiPresenter::setVolumeDb(float db) {
    const float rounded = std::round(db);
    if (rounded == backend_.state()->volumeDb) return;
    // The message states what the device ended up with, which differs from the request when it was limited
    send(domain::Command::setVolume(rounded), [&] { return "Volume " + volumeText(backend_.state()->volumeDb, false); });
}

void UiPresenter::setInputGainDb(float db) {
    const float rounded = std::round(db);
    if (rounded == backend_.state()->inputGainDb) return;
    send(domain::Command::setGain(rounded), [&] { return "Input gain " + gainText(backend_.state()->inputGainDb); });
}

void UiPresenter::setMuted(bool muted) {
    if (muted == backend_.state()->muted) return;
    send(domain::Command::setMute(muted), [&] { return std::string(muted ? "Muted" : "Unmuted"); });
}

void UiPresenter::setStreamGainDb(int row, float db) {
    const auto state = backend_.state();
    if (row < 0 || row >= static_cast<int>(state->streams.size())) return;
    const float rounded = std::round(db);
    const domain::StreamState& st = state->streams[static_cast<size_t>(row)];
    if (rounded == st.gainDb) return;
    const std::string name = st.name;
    const domain::StreamId id = st.id;
    send(domain::Command::setStreamGain(id, rounded), [&] {
        const domain::StreamState* now = backend_.state()->findStream(id);
        return name + " " + gainText(now ? now->gainDb : rounded);
    });
}

void UiPresenter::setStreamMuted(int row, bool muted) {
    const auto state = backend_.state();
    if (row < 0 || row >= static_cast<int>(state->streams.size())) return;
    const domain::StreamState& st = state->streams[static_cast<size_t>(row)];
    if (muted == st.muted) return;
    const std::string name = st.name;
    send(domain::Command::setStreamMute(st.id, muted), [&] { return name + (muted ? " muted" : " unmuted"); });
}

void UiPresenter::toggleStreamMute(int row) {
    const auto state = backend_.state();
    if (row < 0 || row >= static_cast<int>(state->streams.size())) return;
    setStreamMuted(row, !state->streams[static_cast<size_t>(row)].muted);
}

void UiPresenter::changeMode(DeviceMode mode) {
    if (mode == backend_.state()->mode) return;
    send(domain::Command::changeMode(mode), [&] { return "Mode: " + capitalized(domain::deviceModeName(mode)); });
}

}  // namespace audionode::ui
