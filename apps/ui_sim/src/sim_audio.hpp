#pragma once

#include <atomic>
#include <string>
#include <thread>

#include "audionode/desktop/duplex_audio.hpp"
#include "audionode/sim/live_pump.hpp"

namespace audionode::uisim {

// Real speakers and capture for a LivePump through one duplex device (miniaudio). The device callback pushes the capture
// and renders the output, so the node runs on the audio clock. A small thread runs the card player's decoder like the firmware does.
class SimAudio {
public:
    explicit SimAudio(sim::LivePump& pump) : pump_(pump) {}
    ~SimAudio() { stop(); }

    SimAudio(const SimAudio&) = delete;
    SimAudio& operator=(const SimAudio&) = delete;

    // Opens the device (stopped); false with a reason on failure
    bool open(const desktop::DuplexConfig& config, std::string* error);
    // Starts the player service thread and the device callback
    bool start(std::string* error);
    // Stops the callback and the thread; safe to call twice
    void stop();

    // Device names, buffers and the latency they add
    std::string describe() const { return audio_.describe(); }

private:
    static void callback(void* user, const float* in, uint32_t deviceChannels, float* out, uint32_t frames);

    sim::LivePump& pump_;
    desktop::DuplexAudio audio_;
    uint32_t inputChannel_ = 0;
    std::atomic<bool> serviceRun_{false};
    std::thread service_;
    bool started_ = false;
};

}  // namespace audionode::uisim
