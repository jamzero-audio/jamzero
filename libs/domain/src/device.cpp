#include "jamzero/domain/device.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::domain {

const char* connectionStateName(ConnectionState state) noexcept {
    switch (state) {
        case ConnectionState::Disconnected: return "disconnected";
        case ConnectionState::Connecting: return "connecting";
        case ConnectionState::Connected: return "connected";
        case ConnectionState::Failed: return "failed";
        case ConnectionState::NoLink: return "no_link";
    }
    return "unknown";
}

const char* playbackStateName(PlaybackState state) noexcept {
    switch (state) {
        case PlaybackState::Stopped: return "stopped";
        case PlaybackState::Playing: return "playing";
        case PlaybackState::Finished: return "finished";
    }
    return "unknown";
}

const char* commandStatusName(CommandStatus status) noexcept {
    switch (status) {
        case CommandStatus::Ok: return "ok";
        case CommandStatus::Clamped: return "clamped";
        case CommandStatus::InvalidArgument: return "invalid_argument";
        case CommandStatus::UnknownStream: return "unknown_stream";
        case CommandStatus::Unsupported: return "unsupported";
        case CommandStatus::Failed: return "failed";
        case CommandStatus::Overloaded: return "overloaded";
    }
    return "unknown";
}

const StreamState* DeviceState::findStream(StreamId id) const noexcept {
    for (const auto& s : streams) {
        if (s.id == id) return &s;
    }
    return nullptr;
}

namespace {

// Clamps a dB value into [lo, hi]; returns false for non-finite input
bool clampDb(float in, float lo, float hi, float& out, bool& clamped) {
    if (!std::isfinite(in)) return false;
    out = std::min(std::max(in, lo), hi);
    clamped = clamped || (out != in);
    return true;
}

}  // namespace

Device::Device(DeviceState initial, DeviceCapabilities capabilities)
    : capabilities_(capabilities), state_(std::make_shared<const DeviceState>(std::move(initial))) {}

std::shared_ptr<const DeviceState> Device::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

void Device::addListener(Listener listener) {
    std::lock_guard<std::mutex> lock(mutex_);
    listeners_.push_back(std::move(listener));
}

void Device::publish(DeviceState&& next) {
    next.revision = state_->revision + 1;
    state_ = std::make_shared<const DeviceState>(std::move(next));
}

void Device::setConnectionState(ConnectionState connection) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_->connection == connection) return;
    DeviceState next = *state_;
    next.connection = connection;
    publish(std::move(next));
}

void Device::setStreamPeer(StreamId id, std::string name, bool present) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::find_if(state_->streams.begin(), state_->streams.end(), [&](const StreamState& s) { return s.id == id; });
    if (it == state_->streams.end() || (it->name == name && it->present == present)) return;
    DeviceState next = *state_;
    StreamState& s = next.streams[static_cast<size_t>(it - state_->streams.begin())];
    s.name = std::move(name);
    s.present = present;
    publish(std::move(next));
}

void Device::setRooms(std::vector<RoomInfo> rooms, int32_t roomIndex, std::string playerName, bool editable) {
    std::lock_guard<std::mutex> lock(mutex_);
    DeviceState next = *state_;
    next.rooms = std::move(rooms);
    next.roomIndex = roomIndex;
    next.playerName = std::move(playerName);
    next.roomsEditable = editable;
    publish(std::move(next));
}

void Device::setScreen(bool turnable, bool turned) {
    std::lock_guard<std::mutex> lock(mutex_);
    DeviceState next = *state_;
    next.screenTurnable = turnable;
    next.screenTurned = turned;
    publish(std::move(next));
}

void Device::setEffects(std::vector<EffectState> effects, bool modified) {
    std::lock_guard<std::mutex> lock(mutex_);
    DeviceState next = *state_;
    next.effects = std::move(effects);
    next.presetModified = modified;
    publish(std::move(next));
}

void Device::setEffectTypes(std::vector<EffectTypeInfo> types) {
    std::lock_guard<std::mutex> lock(mutex_);
    DeviceState next = *state_;
    next.effectTypes = std::move(types);
    publish(std::move(next));
}

void Device::setPresetsWritable(bool writable) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_->presetsWritable == writable) return;
    DeviceState next = *state_;
    next.presetsWritable = writable;
    publish(std::move(next));
}

void Device::setTracks(std::vector<TrackInfo> tracks) {
    std::lock_guard<std::mutex> lock(mutex_);
    DeviceState next = *state_;
    next.tracks = std::move(tracks);
    next.player = PlayerState{};
    publish(std::move(next));
}

void Device::setPlayer(const PlayerState& player) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_->player == player) return;
    DeviceState next = *state_;
    next.player = player;
    publish(std::move(next));
}

void Device::setRecorder(const RecorderState& recorder) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_->recorder == recorder) return;
    DeviceState next = *state_;
    next.recorder = recorder;
    publish(std::move(next));
}

void Device::setTunerAvailable(bool available, float referenceHz) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_->tuner.available == available && state_->tuner.referenceHz == referenceHz) return;
    DeviceState next = *state_;
    next.tuner = TunerState{};
    next.tuner.available = available;
    next.tuner.referenceHz = referenceHz;
    publish(std::move(next));
}

void Device::setTunerReading(const TunerState& reading) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!state_->tuner.active) return;
    TunerState merged = reading;
    merged.available = state_->tuner.available;
    merged.active = true;
    merged.referenceHz = state_->tuner.referenceHz;
    if (state_->tuner == merged) return;
    DeviceState next = *state_;
    next.tuner = merged;
    publish(std::move(next));
}

void Device::setPresets(std::vector<PresetInfo> presets, int32_t presetIndex) {
    std::lock_guard<std::mutex> lock(mutex_);
    DeviceState next = *state_;
    next.presets = std::move(presets);
    next.presetIndex = presetIndex;
    publish(std::move(next));
}

namespace {

bool sameItems(const std::vector<LibraryItem>& a, const std::vector<LibraryItem>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].path != b[i].path || a[i].name != b[i].name || a[i].folder != b[i].folder) return false;
    }
    return true;
}

}  // namespace

void Device::setLibrary(std::vector<LibraryItem> models, std::vector<LibraryItem> cabinets) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (sameItems(state_->models, models) && sameItems(state_->cabinets, cabinets)) return;
    DeviceState next = *state_;
    next.models = std::move(models);
    next.cabinets = std::move(cabinets);
    publish(std::move(next));
}

void Device::setChainFiles(std::string modelPath, std::string cabinetPath, std::vector<EffectState> effects, bool modified) {
    std::lock_guard<std::mutex> lock(mutex_);
    DeviceState next = *state_;
    next.modelPath = std::move(modelPath);
    next.cabinetPath = std::move(cabinetPath);
    next.effects = std::move(effects);
    next.presetModified = modified;
    publish(std::move(next));
}

CommandStatus Device::apply(const Command& command) {
    std::lock_guard<std::mutex> lock(mutex_);
    DeviceState next = *state_;
    bool clamped = false;

    switch (command.type) {
        case CommandType::ChangeMode:
            if (!capabilities_.supportsMode(command.mode)) return CommandStatus::Unsupported;
            next.mode = command.mode;
            break;
        case CommandType::SelectPreset:
            if (command.index < 0 || static_cast<size_t>(command.index) >= next.presets.size()) {
                return CommandStatus::InvalidArgument;
            }
            next.presetIndex = command.index;
            break;
        case CommandType::SelectRoom:
            if (command.index < 0 || static_cast<size_t>(command.index) >= next.rooms.size()) {
                return CommandStatus::InvalidArgument;
            }
            next.roomIndex = command.index;
            break;
        case CommandType::SetVolume:
            if (!clampDb(command.value, capabilities_.minVolumeDb, capabilities_.maxVolumeDb, next.volumeDb, clamped)) {
                return CommandStatus::InvalidArgument;
            }
            break;
        case CommandType::SetGain:
            if (!clampDb(command.value, capabilities_.minGainDb, capabilities_.maxGainDb, next.inputGainDb, clamped)) {
                return CommandStatus::InvalidArgument;
            }
            break;
        case CommandType::SetMute:
            next.muted = command.flag;
            break;
        case CommandType::SetStreamGain:
        case CommandType::SetStreamMute: {
            auto it = std::find_if(next.streams.begin(), next.streams.end(),
                                   [&](const StreamState& s) { return s.id == command.streamId; });
            if (it == next.streams.end()) return CommandStatus::UnknownStream;
            if (command.type == CommandType::SetStreamGain) {
                if (!clampDb(command.value, capabilities_.minVolumeDb, capabilities_.maxVolumeDb, it->gainDb, clamped)) {
                    return CommandStatus::InvalidArgument;
                }
            } else {
                it->muted = command.flag;
            }
            break;
        }
        case CommandType::SetEffectEnabled: {
            if (command.index < 0 || static_cast<size_t>(command.index) >= next.effects.size()) return CommandStatus::InvalidArgument;
            EffectState& e = next.effects[static_cast<size_t>(command.index)];
            if (!e.toggleable) return CommandStatus::Unsupported;
            e.enabled = command.flag;
            next.presetModified = true;
            break;
        }
        case CommandType::SetEffectParam: {
            if (command.index < 0 || static_cast<size_t>(command.index) >= next.effects.size()) return CommandStatus::InvalidArgument;
            EffectState& e = next.effects[static_cast<size_t>(command.index)];
            if (command.param < 0 || static_cast<size_t>(command.param) >= e.params.size()) return CommandStatus::InvalidArgument;
            EffectParamState& p = e.params[static_cast<size_t>(command.param)];
            if (!clampDb(command.value, p.min, p.max, p.value, clamped)) return CommandStatus::InvalidArgument;
            next.presetModified = true;
            break;
        }
        case CommandType::SetTuner:
            if (!next.tuner.available) return CommandStatus::Unsupported;
            if (next.tuner.active == command.flag) return CommandStatus::Ok;
            // Starting or stopping forgets the last note
            next.tuner = TunerState{next.tuner.available, command.flag, false, 0, 0, 0.0f, 0.0f, next.tuner.referenceHz};
            break;
        case CommandType::SetEffectType:
        case CommandType::SavePreset:
        case CommandType::ClonePreset:
        case CommandType::ImportPreset:
            return CommandStatus::Unsupported;  // writing files belongs to the node controller, not to the state container
        case CommandType::PlayTrack:
        case CommandType::StopTrack:
        case CommandType::SeekTrack:
        case CommandType::SetModel:
        case CommandType::SetCabinet:
        case CommandType::RescanLibrary:
        case CommandType::MoveEffect:
        case CommandType::SetTrackLoop:
        case CommandType::Record:
        case CommandType::RenameTrack:
        case CommandType::DeleteTrack:
            return CommandStatus::Unsupported;  // reading files belongs to the node controller too
        case CommandType::CreateRoom:
        case CommandType::JoinRoom:
        case CommandType::RenameRoom:
        case CommandType::ForgetRoom:
        case CommandType::LeaveRoom:
        case CommandType::SetPlayerName:
        case CommandType::SetScreenTurned:
            return CommandStatus::Unsupported;  // the rooms a device remembers, its player name and its screen belong to the node controller
    }

    publish(std::move(next));
    for (const auto& listener : listeners_) listener(command, *state_);
    return clamped ? CommandStatus::Clamped : CommandStatus::Ok;
}

}  // namespace jamzero::domain
