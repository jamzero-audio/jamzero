#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "jamzero/domain/command.hpp"
#include "jamzero/domain/device.hpp"

namespace jamzero::ui {

// Audio and network health as the UI shows it; the backend fills it from the running node
struct HealthInfo {
    bool available = false;
    uint64_t deadlineMisses = 0;  // audio blocks that took longer than the block period
    uint64_t blocksDropped = 0;   // network blocks lost or late
    double packetLossPercent = 0.0;
    uint32_t activePeers = 0;
    uint32_t activeStreams = 0;
};

// Static information shown in Settings
struct DeviceInfo {
    std::string firmwareVersion;
    std::string hardware;
    std::string address;
    uint32_t sampleRate = 48000;
    uint32_t blockFrames = 64;
    std::string mcp{};  // address of the MCP server of a computer's app; empty = none
};

// The update of the device's own firmware, looked for and installed only when asked; or a computer's app, which only looks
struct UpdateInfo {
    enum class State : uint8_t { Idle, Checking, UpToDate, Available, Installing, Installed, Failed };
    bool supported = false;  // a pedal, or a computer's app whose releases have a file for it
    bool download = false;   // a computer's app: installUpdate() opens the release's file in the browser, nothing installs here
    State state = State::Idle;
    std::string version;     // of the update found or installed
    int percent = 0;         // while it installs
    std::string error;       // why it failed
};

// A preset of jamzero.audio fetched by the code its page shows
struct PresetDownloadInfo {
    enum class State : uint8_t { Idle, Downloading, Ready, Failed };
    bool supported = false;  // this device can reach the site
    State state = State::Idle;
    std::string error;       // why it failed
};

// One audio device of the computer
struct AudioDeviceEntry {
    std::string name;
    bool isDefault = false;  // the system's default device
};

// The audio devices a standalone node on a computer can use, and the ones it uses
struct AudioSetup {
    std::vector<AudioDeviceEntry> outputs;  // filled only when asked for (listing the devices takes a while)
    std::vector<AudioDeviceEntry> inputs;
    std::string output;               // chosen device names; empty = the system default
    std::string input;
    bool capture = true;              // false: no input device
    uint32_t inputChannel = 0;        // first channel the guitar is read from
    uint32_t inputChannelCount = 0;   // channels of the open input device
    bool running = false;             // a device is open and playing
    std::string outputOpen;           // devices actually open
    std::string inputOpen;
    uint32_t sampleRate = 0;          // of the open device
    uint32_t periodFrames = 0;
};

// What the user picks on the audio device screen
struct AudioSelection {
    std::string output;
    std::string input;
    bool capture = true;
    uint32_t inputChannel = 0;
};

// Everything the UI needs from the device, and the only way it acts on it (the UI never touches the audio or network code)
class IUiBackend {
public:
    virtual ~IUiBackend() = default;
    virtual std::shared_ptr<const domain::DeviceState> state() = 0;
    virtual domain::DeviceCapabilities capabilities() = 0;
    virtual HealthInfo health() = 0;
    virtual DeviceInfo info() = 0;
    // Single entry point for every touch action; may take a while (a preset or mode switch prepares first)
    virtual domain::CommandStatus submit(const domain::Command& command) = 0;
    // A computer can show the package in its file browser, so presets, models, impulse responses and audio files can be dropped into it;
    // the device itself cannot
    virtual bool canOpenFolders() { return false; }
    // Shows the package folder (where presets/, models/, impulses/ and tracks/ are, created when missing) with `packageFolder` ("presets",
    // "models", "impulses", "tracks"...) selected; false when it cannot
    virtual bool openFolder(const std::string& packageFolder) {
        (void)packageFolder;
        return false;
    }
    // A standalone node on a computer chooses its audio devices on the screen; the device itself has its own codec
    virtual bool canSelectAudioDevices() { return false; }
    // The devices in use, and with `listDevices` every device of the computer
    virtual AudioSetup audioSetup(bool listDevices) {
        (void)listDevices;
        return {};
    }
    // Moves the audio to other devices; false with a reason (the previous devices keep playing)
    virtual bool selectAudioDevices(const AudioSelection& selection, std::string* error) {
        (void)selection;
        if (error) *error = "not available on this device";
        return false;
    }
    // The firmware's update (or the app's download, see UpdateInfo::download): these return at once, updateInfo() tells how it
    // goes; false when it cannot be done now
    virtual UpdateInfo updateInfo() { return {}; }
    virtual bool checkForUpdate() { return false; }
    virtual bool installUpdate() { return false; }
    // The download of a preset by its code: downloadPreset() returns at once (false when it cannot start), presetDownload() tells
    // how it goes, takePreset() gives the preset file once Ready and ends it
    virtual PresetDownloadInfo presetDownload() { return {}; }
    virtual bool downloadPreset(const std::string& code) {
        (void)code;
        return false;
    }
    virtual std::string takePreset() { return {}; }
    // Starts the device again, on the firmware just installed
    virtual void restart() {}
};

}  // namespace jamzero::ui
