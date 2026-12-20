#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace jamzero::desktop {

struct AudioDeviceInfo {
    std::string name;
    bool isDefault = false;
};

struct DuplexConfig {
    std::string inputDevice;     // exact name, else part of it (case-insensitive); empty = system default
    std::string outputDevice;    // same
    bool capture = true;         // false opens a playback-only device
    uint32_t sampleRate = 0;     // 0 = the rate the output device runs at; another one is set on the device
    uint32_t periodFrames = 64;  // the device buffer, and the size of every callback
    uint32_t inputChannel = 0;   // first device channel used as the node's capture
    bool separateStreams = false;  // opens one device as if it were two (to test that path)
};

// Packets a running device delivers, measured from the times of its callbacks (frames at the callbacks' rate; 0 = not
// measured yet). A driver may call several times in a row for one packet (WASAPI's shared mode: its engine period)
struct DevicePackets {
    uint32_t output = 0;
    uint32_t input = 0;  // 0 also without capture
};

// Duplex audio (RtAudio: CoreAudio on macOS, WASAPI on Windows, ALSA on Linux). A single callback gets the captured frames and
// returns the frames to play, on the output device's real-time thread. When the capture is another device (always the case of
// WASAPI, whose inputs and outputs are separate), it has a stream and a thread of its own and a DriftRing joins the two clocks.
class DuplexAudio {
public:
    // Called on the audio thread with `frames` frames; `in` is null without capture, `out` is interleaved stereo float
    using Callback = void (*)(void* user, const float* in, uint32_t deviceInputChannels, float* out, uint32_t frames);

    DuplexAudio();
    ~DuplexAudio();

    DuplexAudio(const DuplexAudio&) = delete;
    DuplexAudio& operator=(const DuplexAudio&) = delete;

    // Names the OS reports; false with a reason when the audio system cannot be opened
    static bool list(std::vector<AudioDeviceInfo>& inputs, std::vector<AudioDeviceInfo>& outputs, std::string* error);

    // Opens the device (stopped); false with a reason on failure
    bool open(const DuplexConfig& config, Callback callback, void* user, std::string* error);
    bool start(std::string* error);
    // Waits for a running callback to return; none reaches the node afterwards
    void stop();

    // Times the capture of another device came too late (0 when one device does both)
    uint64_t inputGaps() const;
    uint32_t inputChannels() const;  // channels of the capture device, 0 without capture
    uint32_t sampleRate() const;     // rate of the callbacks
    std::string outputName() const;  // name of the open playback device
    std::string inputName() const;   // name of the open capture device, empty without capture
    uint32_t periodFrames() const;   // playback buffer the driver granted
    DevicePackets packets() const;   // any thread
    // Device names, buffers granted by the driver and the software latency they add around the node (ASSUMED: buffer sizes only)
    std::string describe() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jamzero::desktop
