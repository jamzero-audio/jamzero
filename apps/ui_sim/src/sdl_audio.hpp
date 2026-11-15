#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

#include "audionode/sim/live_pump.hpp"

namespace audionode::uisim {

// Options of the SDL2 audio devices (the node's sample rate is fixed by the scenario)
struct SdlAudioConfig {
    std::string outputDevice;      // empty = system default
    std::string inputDevice;       // empty = system default
    uint32_t bufferFrames = 64;    // device buffer in frames (SDL rounds to a power of two)
    uint32_t inputChannel = 0;     // first device channel used as the node's capture
};

// Real speakers (and optionally a real capture device) for a LivePump through SDL2. The output callback drives the node;
// the capture callback only pushes frames into the pump. A small thread runs the card player's decoder like the firmware does.
class SdlAudio {
public:
    explicit SdlAudio(sim::LivePump& pump) : pump_(pump) {}
    ~SdlAudio();

    SdlAudio(const SdlAudio&) = delete;
    SdlAudio& operator=(const SdlAudio&) = delete;

    // Opens the devices (paused); false with a reason when one cannot be opened
    bool open(const SdlAudioConfig& config, std::string* error);
    // Starts the player service thread and the device callbacks
    void start();
    // Stops callbacks and the thread; safe to call twice
    void stop();

    // One line per device name SDL reports
    static void listDevices();
    // Human readable summary of what was opened and the latency it adds
    std::string describe() const;

private:
    static void outputCallback(void* user, uint8_t* stream, int length);
    static void captureCallback(void* user, uint8_t* stream, int length);

    sim::LivePump& pump_;
    SdlAudioConfig config_;
    uint32_t outputDevice_ = 0;
    uint32_t captureDevice_ = 0;
    uint32_t outputFrames_ = 0;
    uint32_t outputHardwareFrames_ = 0;  // hardware I/O buffer the driver granted, 0 = unknown
    uint32_t captureHardwareFrames_ = 0;
    uint32_t captureFrames_ = 0;
    uint32_t captureChannels_ = 0;
    std::string outputName_;
    std::string captureName_;
    std::atomic<bool> serviceRun_{false};
    std::thread service_;
    bool audioInit_ = false;
};

}  // namespace audionode::uisim
