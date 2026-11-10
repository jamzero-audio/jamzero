#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace audionode::ui {

enum class Screen : uint8_t { Home, Presets, Rooms, Volume, Settings };

inline constexpr int kScreenCount = 5;

const char* screenName(Screen screen) noexcept;

enum class Severity : uint8_t { Neutral, Ok, Warning, Error };

// One selectable line of a list screen
struct Row {
    std::string text;
    std::string detail;
    bool active = false;    // what the device is using now
    bool selected = false;  // chosen on screen, not applied yet
    bool enabled = true;
};

// Everything a screen displays, as plain strings and numbers; LVGL and the tests only read this
struct ViewModel {
    Screen screen = Screen::Home;

    // Header, visible on every screen
    std::string deviceName;
    std::string modeText;
    std::string connectionText;
    Severity connectionSeverity = Severity::Neutral;

    // Home
    std::string presetNumber;
    std::string presetName;
    std::string roomName;
    std::string volumeText;
    int volumePercent = 0;
    std::string inputGainText;
    std::string audioHealthText;
    Severity audioHealthSeverity = Severity::Neutral;
    std::string networkHealthText;
    Severity networkHealthSeverity = Severity::Neutral;

    // Presets
    std::vector<Row> presets;
    bool confirmVisible = false;
    std::string confirmText;

    // Rooms
    std::vector<Row> rooms;
    std::string roomStatus;

    // Volume screen: input gain and output volume
    float inputGainDb = 0.0f;
    float minGainDb = -24.0f;
    float maxGainDb = 24.0f;
    float volumeDb = 0.0f;
    float minVolumeDb = -60.0f;
    float maxVolumeDb = 6.0f;
    bool muted = false;

    // Settings
    std::vector<Row> modes;
    std::vector<std::pair<std::string, std::string>> info;

    // Short feedback after a command (cleared after a few seconds)
    std::string message;
    Severity messageSeverity = Severity::Neutral;

    // Deterministic text form of every field, used to detect changes and in test failures
    std::string describe() const;
};

}  // namespace audionode::ui
