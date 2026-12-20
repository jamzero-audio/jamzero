#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "jamzero/desktop/desktop_node.hpp"
#include "jamzero/desktop/duplex_audio.hpp"

namespace jamzero::desktop {

// The audio device a standalone node plays through, chosen on the screen or the command line
struct AudioDeviceChoice {
    std::string output;         // exact device name; empty = the system default
    std::string input;          // same, for the capture
    bool capture = true;        // false: no capture device (the guitar input is silence)
    uint32_t inputChannel = 0;  // first device channel the node reads

    bool operator==(const AudioDeviceChoice& o) const noexcept {
        return output == o.output && input == o.input && capture == o.capture && inputChannel == o.inputChannel;
    }
};

// Reads the last choice saved on this computer; false (choice untouched) when there is none or it cannot be read
bool loadAudioDeviceChoice(const std::string& path, AudioDeviceChoice& choice);
// Writes it (one "key=value" line each); false when the file cannot be written
bool saveAudioDeviceChoice(const std::string& path, const AudioDeviceChoice& choice);
// ~/.config/jamzero/audio-devices.settings (the devices belong to the computer, not to a package)
std::string defaultAudioDeviceChoicePath();

// The duplex device that runs a DesktopNode, and switching it to other devices while the node keeps running: the old device is
// stopped and closed, the new one opened at its own rate and started. A device that cannot be opened brings the previous one back.
// Control thread only (the UI); the device callback is the audio thread.
class AudioSession {
public:
    AudioSession(DesktopNode& node, DuplexConfig base) : node_(node), base_(std::move(base)) {}
    ~AudioSession() { stop(); }

    // Opens and starts the device of `choice`; false with a reason (nothing runs then)
    bool start(const AudioDeviceChoice& choice, std::string* error);
    // Moves to the device of `choice`; on failure the previous device runs again and `error` says why
    bool select(const AudioDeviceChoice& choice, std::string* error);
    void stop();

    bool running() const;
    AudioDeviceChoice choice() const;
    std::string outputName() const;   // devices actually open
    std::string inputName() const;
    uint32_t inputChannelCount() const;  // channels of the open capture device (0 without capture)
    uint32_t sampleRate() const;
    uint32_t periodFrames() const;
    uint64_t inputGaps() const;  // DuplexAudio::inputGaps of the open device
    DevicePackets packets() const;  // DuplexAudio::packets of the open device
    std::string describe() const;

private:
    bool open(const AudioDeviceChoice& choice, std::string* error);

    DesktopNode& node_;
    DuplexConfig base_;  // buffer and rate options of the command line
    mutable std::mutex mutex_;
    std::unique_ptr<DuplexAudio> device_;
    AudioDeviceChoice choice_;
};

}  // namespace jamzero::desktop
