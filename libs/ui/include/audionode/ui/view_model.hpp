#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace audionode::ui {

// Mix replaces Presets in the navigation bar when the mode has no guitar chain (Audio, Monitor)
enum class Screen : uint8_t { Home, Presets, Rooms, Volume, Settings, Mix };

inline constexpr int kScreenCount = 6;
inline constexpr int kNavCount = 5;  // buttons of the navigation bar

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

// One remote stream of the Mix screen
struct StreamRow {
    std::string name;
    std::string gainText;
    float gainDb = 0.0f;
    bool muted = false;
};

// Everything a screen displays, as plain strings and numbers; LVGL and the tests only read this
struct ViewModel {
    Screen screen = Screen::Home;

    // Navigation: the second tab is Presets with a guitar chain (Guitar, Jam) and Mix without one (Audio, Monitor)
    bool guitarChain = true;
    std::string secondTabText = "Presets";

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

    // Mix
    std::vector<StreamRow> streams;
    std::string mixStatus;
    float minStreamGainDb = -60.0f;
    float maxStreamGainDb = 6.0f;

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
