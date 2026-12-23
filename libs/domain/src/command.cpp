#include <initializer_list>

#include "jamzero/domain/command.hpp"

#include <cstring>

namespace jamzero::domain {

const char* deviceModeName(DeviceMode mode) noexcept {
    switch (mode) {
        case DeviceMode::Guitar: return "guitar";
        case DeviceMode::Audio: return "audio";
        case DeviceMode::Monitor: return "monitor";
    }
    return "unknown";
}

bool parseDeviceMode(const char* text, DeviceMode& out) noexcept {
    if (text == nullptr) return false;
    if (std::strcmp(text, "jam") == 0) {
        out = DeviceMode::Guitar;
        return true;
    }
    for (const DeviceMode m : {DeviceMode::Guitar, DeviceMode::Audio, DeviceMode::Monitor}) {
        if (std::strcmp(text, deviceModeName(m)) == 0) {
            out = m;
            return true;
        }
    }
    return false;
}

const char* commandTypeName(CommandType type) noexcept {
    switch (type) {
        case CommandType::ChangeMode: return "ChangeMode";
        case CommandType::SelectPreset: return "SelectPreset";
        case CommandType::SelectRoom: return "SelectRoom";
        case CommandType::SetVolume: return "SetVolume";
        case CommandType::SetGain: return "SetGain";
        case CommandType::SetMute: return "SetMute";
        case CommandType::SetStreamGain: return "SetStreamGain";
        case CommandType::SetStreamMute: return "SetStreamMute";
        case CommandType::SetEffectEnabled: return "SetEffectEnabled";
        case CommandType::SetEffectParam: return "SetEffectParam";
        case CommandType::SetEffectType: return "SetEffectType";
        case CommandType::SavePreset: return "SavePreset";
        case CommandType::ClonePreset: return "ClonePreset";
        case CommandType::ImportPreset: return "ImportPreset";
        case CommandType::PlayTrack: return "PlayTrack";
        case CommandType::StopTrack: return "StopTrack";
        case CommandType::SeekTrack: return "SeekTrack";
        case CommandType::SetTrackLoop: return "SetTrackLoop";
        case CommandType::Record: return "Record";
        case CommandType::RenameTrack: return "RenameTrack";
        case CommandType::DeleteTrack: return "DeleteTrack";
        case CommandType::SetTuner: return "SetTuner";
        case CommandType::SetModel: return "SetModel";
        case CommandType::SetCabinet: return "SetCabinet";
        case CommandType::RescanLibrary: return "RescanLibrary";
        case CommandType::MoveEffect: return "MoveEffect";
        case CommandType::CreateRoom: return "CreateRoom";
        case CommandType::JoinRoom: return "JoinRoom";
        case CommandType::RenameRoom: return "RenameRoom";
        case CommandType::ForgetRoom: return "ForgetRoom";
        case CommandType::LeaveRoom: return "LeaveRoom";
        case CommandType::SetPlayerName: return "SetPlayerName";
        case CommandType::SetScreenTurned: return "SetScreenTurned";
    }
    return "Unknown";
}

Command Command::changeMode(DeviceMode m) {
    Command c;
    c.type = CommandType::ChangeMode;
    c.mode = m;
    return c;
}

Command Command::selectPreset(int32_t presetIndex) {
    Command c;
    c.type = CommandType::SelectPreset;
    c.index = presetIndex;
    return c;
}

Command Command::selectRoom(int32_t roomIndex) {
    Command c;
    c.type = CommandType::SelectRoom;
    c.index = roomIndex;
    return c;
}

Command Command::setVolume(float db) {
    Command c;
    c.type = CommandType::SetVolume;
    c.value = db;
    return c;
}

Command Command::setGain(float db) {
    Command c;
    c.type = CommandType::SetGain;
    c.value = db;
    return c;
}

Command Command::setMute(bool muted) {
    Command c;
    c.type = CommandType::SetMute;
    c.flag = muted;
    return c;
}

Command Command::setStreamGain(StreamId stream, float db) {
    Command c;
    c.type = CommandType::SetStreamGain;
    c.streamId = stream;
    c.value = db;
    return c;
}

Command Command::setStreamMute(StreamId stream, bool muted) {
    Command c;
    c.type = CommandType::SetStreamMute;
    c.streamId = stream;
    c.flag = muted;
    return c;
}

Command Command::setEffectEnabled(int32_t effect, bool enabled) {
    Command c;
    c.type = CommandType::SetEffectEnabled;
    c.index = effect;
    c.flag = enabled;
    return c;
}

Command Command::setEffectParam(int32_t effect, int32_t param, float value) {
    Command c;
    c.type = CommandType::SetEffectParam;
    c.index = effect;
    c.param = param;
    c.value = value;
    return c;
}

Command Command::setEffectType(int32_t effect, std::string typeId) {
    Command c;
    c.type = CommandType::SetEffectType;
    c.index = effect;
    c.text = std::move(typeId);
    return c;
}

Command Command::savePreset() {
    Command c;
    c.type = CommandType::SavePreset;
    return c;
}

Command Command::clonePreset(std::string name) {
    Command c;
    c.type = CommandType::ClonePreset;
    c.text = std::move(name);
    return c;
}

Command Command::playTrack(int32_t trackIndex) {
    Command c;
    c.type = CommandType::PlayTrack;
    c.index = trackIndex;
    return c;
}

Command Command::seekTrack(int32_t positionMs) {
    Command c;
    c.type = CommandType::SeekTrack;
    c.index = positionMs;
    return c;
}

Command Command::setTrackLoop(bool loop) {
    Command c;
    c.type = CommandType::SetTrackLoop;
    c.flag = loop;
    return c;
}

Command Command::record(bool start) {
    Command c;
    c.type = CommandType::Record;
    c.flag = start;
    return c;
}

Command Command::renameTrack(int32_t trackIndex, std::string name) {
    Command c;
    c.type = CommandType::RenameTrack;
    c.index = trackIndex;
    c.text = std::move(name);
    return c;
}

Command Command::deleteTrack(int32_t trackIndex) {
    Command c;
    c.type = CommandType::DeleteTrack;
    c.index = trackIndex;
    return c;
}

Command Command::createRoom(std::string name) {
    Command c;
    c.type = CommandType::CreateRoom;
    c.text = std::move(name);
    return c;
}

Command Command::importPreset(std::string json) {
    Command c;
    c.type = CommandType::ImportPreset;
    c.text = std::move(json);
    return c;
}

Command Command::joinRoom(std::string code) {
    Command c;
    c.type = CommandType::JoinRoom;
    c.text = std::move(code);
    return c;
}

Command Command::renameRoom(int32_t roomIndex, std::string name) {
    Command c;
    c.type = CommandType::RenameRoom;
    c.index = roomIndex;
    c.text = std::move(name);
    return c;
}

Command Command::forgetRoom(int32_t roomIndex) {
    Command c;
    c.type = CommandType::ForgetRoom;
    c.index = roomIndex;
    return c;
}

Command Command::leaveRoom() {
    Command c;
    c.type = CommandType::LeaveRoom;
    return c;
}

Command Command::setPlayerName(std::string name) {
    Command c;
    c.type = CommandType::SetPlayerName;
    c.text = std::move(name);
    return c;
}

Command Command::setScreenTurned(bool turned) {
    Command c;
    c.type = CommandType::SetScreenTurned;
    c.flag = turned;
    return c;
}

Command Command::setTuner(bool active) {
    Command c;
    c.type = CommandType::SetTuner;
    c.flag = active;
    return c;
}

Command Command::setModel(std::string path) {
    Command c;
    c.type = CommandType::SetModel;
    c.text = std::move(path);
    return c;
}

Command Command::setCabinet(std::string path) {
    Command c;
    c.type = CommandType::SetCabinet;
    c.text = std::move(path);
    return c;
}

Command Command::rescanLibrary() {
    Command c;
    c.type = CommandType::RescanLibrary;
    return c;
}

Command Command::moveEffect(int32_t effect, int32_t delta) {
    Command c;
    c.type = CommandType::MoveEffect;
    c.index = effect;
    c.param = delta;
    return c;
}

Command Command::stopTrack() {
    Command c;
    c.type = CommandType::StopTrack;
    return c;
}

}  // namespace jamzero::domain
