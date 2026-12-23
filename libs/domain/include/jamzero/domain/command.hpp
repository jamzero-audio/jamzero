#pragma once

#include <cstdint>
#include <string>

namespace jamzero::domain {

using StreamId = uint32_t;

// Stream of the backing track player in the device state; the Mix screen leaves it to the Player screen
constexpr StreamId kTrackStreamId = 50;

// Declarative operating modes; changed by configuration, never by reflashing. Guitar plays in a room with the low-latency
// settings that used to be a mode of their own (Jam).
enum class DeviceMode : uint8_t { Guitar, Audio, Monitor };

const char* deviceModeName(DeviceMode mode) noexcept;
// Reads a mode name; "jam" (the former mode, in older packages and saved settings) reads as Guitar
bool parseDeviceMode(const char* text, DeviceMode& out) noexcept;

enum class CommandType : uint8_t {
    ChangeMode,
    SelectPreset,
    SelectRoom,
    SetVolume,
    SetGain,
    SetMute,
    SetStreamGain,
    SetStreamMute,
    SetEffectEnabled,
    SetEffectParam,
    SetEffectType,
    SavePreset,
    ClonePreset,
    ImportPreset,
    PlayTrack,
    StopTrack,
    SeekTrack,
    SetTuner,
    SetModel,
    SetCabinet,
    RescanLibrary,
    MoveEffect,
    SetTrackLoop,
    Record,
    RenameTrack,
    DeleteTrack,
    CreateRoom,
    JoinRoom,
    RenameRoom,
    ForgetRoom,
    LeaveRoom,
    SetPlayerName,
    SetScreenTurned
};

const char* commandTypeName(CommandType type) noexcept;

// Control command independent of its origin (touchscreen, web configurator, future controls)
struct Command {
    CommandType type = CommandType::SetMute;
    DeviceMode mode = DeviceMode::Guitar;  // ChangeMode
    int32_t index = 0;                     // SelectPreset / SelectRoom / PlayTrack / effect index / SeekTrack position in ms
    int32_t param = 0;                     // SetEffectParam: parameter of the effect; MoveEffect: -1 towards the input, +1 towards the output
    std::string text;                      // ClonePreset: name of the new preset (empty = automatic); SetEffectType: effect type id (empty = none);
                                           // SetModel / SetCabinet: package path of the file (empty = none); RenameTrack: new name;
                                           // CreateRoom / RenameRoom: local name of the room; JoinRoom: its code; SetPlayerName: the name;
                                           // ImportPreset: the preset file's JSON
    StreamId streamId = 0;                 // SetStreamGain / SetStreamMute
    float value = 0.0f;                    // dB for SetVolume / SetGain / SetStreamGain, parameter value for SetEffectParam
    bool flag = false;                     // SetMute / SetStreamMute / SetEffectEnabled / SetTuner / SetTrackLoop / Record / SetScreenTurned

    static Command changeMode(DeviceMode m);
    static Command selectPreset(int32_t presetIndex);
    static Command selectRoom(int32_t roomIndex);
    static Command setVolume(float db);
    static Command setGain(float db);
    static Command setMute(bool muted);
    static Command setStreamGain(StreamId stream, float db);
    static Command setStreamMute(StreamId stream, bool muted);
    static Command setEffectEnabled(int32_t effect, bool enabled);
    static Command setEffectParam(int32_t effect, int32_t param, float value);
    // Puts an effect type on a stage row or on an "add" row of the effects list (empty id removes the stage)
    static Command setEffectType(int32_t effect, std::string typeId);
    // Writes the edited settings over the current preset
    static Command savePreset();
    // Writes the edited settings as a new preset and selects it
    static Command clonePreset(std::string name = {});
    // Adds a preset file made elsewhere (its JSON) to the saved presets; selects it unless that would lose unsaved edits
    static Command importPreset(std::string json);
    // Plays the track at `index` of the track list from its start (a running track fades out first)
    static Command playTrack(int32_t trackIndex);
    static Command stopTrack();
    // Jumps the playing track to a position in milliseconds (a finished track restarts there); clamped to the duration
    static Command seekTrack(int32_t positionMs);
    // Starts or stops the tuner: while it listens the output and the stream sent to the room are silent
    static Command setTuner(bool active);
    // Puts another amp model (a file of DeviceState::models) or none in the edited preset; the knobs take the new model's values
    static Command setModel(std::string path);
    // Puts another cabinet impulse response (a file of DeviceState::cabinets) or none in the edited preset
    static Command setCabinet(std::string path);
    // Lists the models, impulse responses and preset files again (files dropped into the package folders appear)
    static Command rescanLibrary();
    // Moves the stage of an effects row one place towards the input (-1) or the output (+1), across the amp when it is at the edge
    static Command moveEffect(int32_t effect, int32_t delta);
    // Plays the track again from its start whenever it ends
    static Command setTrackLoop(bool loop);
    // Starts recording what is heard to a new numbered file of the recordings folder, or stops and closes it
    static Command record(bool start);
    // Renames a recording (a file of the recordings folder); `name` is the new file name without its extension
    static Command renameTrack(int32_t trackIndex, std::string name);
    // Deletes a recording
    static Command deleteTrack(int32_t trackIndex);
    // Makes a room with a new code (and an optional local name), remembers it and joins it
    static Command createRoom(std::string name = {});
    // Joins the room of a code another musician gave (remembered on this device; dashes and case do not matter)
    static Command joinRoom(std::string code);
    // Sets the local name of a room this device remembers (only this device sees it; empty = show the code)
    static Command renameRoom(int32_t roomIndex, std::string name);
    // Forgets a room this device remembers (leaving it first when it is the active one)
    static Command forgetRoom(int32_t roomIndex);
    // Leaves the active room: the node plays alone
    static Command leaveRoom();
    // The name the other musicians of the room see for this device
    static Command setPlayerName(std::string name);
    // The screen shown the other way up (a case that holds the panel turned by 180 degrees)
    static Command setScreenTurned(bool turned);
};

}  // namespace jamzero::domain
