#pragma once

#include <cstdint>
#include <string>

namespace audionode::domain {

using StreamId = uint32_t;

// Declarative operating modes; changed by configuration, never by reflashing
enum class DeviceMode : uint8_t { Guitar, Audio, Monitor, Jam };

const char* deviceModeName(DeviceMode mode) noexcept;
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
    SavePreset,
    ClonePreset
};

const char* commandTypeName(CommandType type) noexcept;

// Control command independent of its origin (touchscreen, web configurator, future controls)
struct Command {
    CommandType type = CommandType::SetMute;
    DeviceMode mode = DeviceMode::Guitar;  // ChangeMode
    int32_t index = 0;                     // SelectPreset / SelectRoom / effect index
    int32_t param = 0;                     // SetEffectParam: parameter of the effect
    std::string text;                      // ClonePreset: name of the new preset (empty = automatic)
    StreamId streamId = 0;                 // SetStreamGain / SetStreamMute
    float value = 0.0f;                    // dB for SetVolume / SetGain / SetStreamGain, parameter value for SetEffectParam
    bool flag = false;                     // SetMute / SetStreamMute / SetEffectEnabled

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
    // Writes the edited settings over the current preset
    static Command savePreset();
    // Writes the edited settings as a new preset and selects it
    static Command clonePreset(std::string name = {});
};

}  // namespace audionode::domain
