#pragma once

#include <cstdint>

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
    SetStreamMute
};

const char* commandTypeName(CommandType type) noexcept;

// Control command independent of its origin (touchscreen, web configurator, future controls)
struct Command {
    CommandType type = CommandType::SetMute;
    DeviceMode mode = DeviceMode::Guitar;  // ChangeMode
    int32_t index = 0;                     // SelectPreset / SelectRoom
    StreamId streamId = 0;                 // SetStreamGain / SetStreamMute
    float value = 0.0f;                    // dB for SetVolume / SetGain / SetStreamGain
    bool flag = false;                     // SetMute / SetStreamMute

    static Command changeMode(DeviceMode m);
    static Command selectPreset(int32_t presetIndex);
    static Command selectRoom(int32_t roomIndex);
    static Command setVolume(float db);
    static Command setGain(float db);
    static Command setMute(bool muted);
    static Command setStreamGain(StreamId stream, float db);
    static Command setStreamMute(StreamId stream, bool muted);
};

}  // namespace audionode::domain
