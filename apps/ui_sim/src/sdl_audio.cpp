#include "sdl_audio.hpp"

#include <SDL.h>

#include <chrono>
#include <cstdio>

#include "device_buffer.hpp"

namespace audionode::uisim {

namespace {

constexpr auto kServicePeriod = std::chrono::milliseconds(5);

}  // namespace

SdlAudio::~SdlAudio() {
    stop();
    if (outputDevice_) SDL_CloseAudioDevice(outputDevice_);
    if (captureDevice_) SDL_CloseAudioDevice(captureDevice_);
    if (audioInit_) SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void SdlAudio::listDevices() {
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        std::fprintf(stderr, "SDL audio: %s\n", SDL_GetError());
        return;
    }
    for (int capture = 0; capture <= 1; ++capture) {
        std::printf("%s devices:\n", capture ? "input" : "output");
        for (int i = 0; i < SDL_GetNumAudioDevices(capture); ++i) std::printf("  %s\n", SDL_GetAudioDeviceName(i, capture));
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

bool SdlAudio::open(const SdlAudioConfig& config, std::string* error) {
    config_ = config;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        *error = std::string("SDL audio: ") + SDL_GetError();
        return false;
    }
    audioInit_ = true;

    // No frequency, format or channel change is allowed for the output: SDL converts rather than the node adapting
    SDL_AudioSpec want{};
    want.freq = static_cast<int>(pump_.sampleRate());
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = static_cast<Uint16>(config.bufferFrames);
    want.callback = &SdlAudio::outputCallback;
    want.userdata = this;
    SDL_AudioSpec have{};
    outputName_ = config.outputDevice.empty() ? "default output" : config.outputDevice;
    outputHardwareFrames_ = requestDeviceBufferFrames(config.outputDevice, false, config.bufferFrames);
    outputDevice_ = SDL_OpenAudioDevice(config.outputDevice.empty() ? nullptr : config.outputDevice.c_str(), 0, &want, &have, 0);
    if (!outputDevice_) {
        *error = "cannot open the output " + outputName_ + ": " + SDL_GetError();
        return false;
    }
    outputFrames_ = have.samples;

    if (pump_.hasLiveInput()) {
        // The capture keeps the device's own channel count so that any channel of an interface can be picked
        SDL_AudioSpec wantIn{};
        wantIn.freq = static_cast<int>(pump_.sampleRate());
        wantIn.format = AUDIO_F32SYS;
        wantIn.channels = 1;
        wantIn.samples = static_cast<Uint16>(config.bufferFrames);
        wantIn.callback = &SdlAudio::captureCallback;
        wantIn.userdata = this;
        SDL_AudioSpec haveIn{};
        captureName_ = config.inputDevice.empty() ? "default input" : config.inputDevice;
        captureHardwareFrames_ = requestDeviceBufferFrames(config.inputDevice, true, config.bufferFrames);
        captureDevice_ = SDL_OpenAudioDevice(config.inputDevice.empty() ? nullptr : config.inputDevice.c_str(), 1, &wantIn, &haveIn,
                                             SDL_AUDIO_ALLOW_CHANNELS_CHANGE);
        if (!captureDevice_) {
            *error = "cannot open the input " + captureName_ + ": " + SDL_GetError() +
                     " (macOS asks for microphone access the first time: allow it for the terminal or editor running ui-sim)";
            return false;
        }
        captureFrames_ = haveIn.samples;
        captureChannels_ = haveIn.channels;
    }
    return true;
}

void SdlAudio::start() {
    serviceRun_ = true;
    service_ = std::thread([this] {
        while (serviceRun_.load(std::memory_order_relaxed)) {
            pump_.servicePlayer();
            std::this_thread::sleep_for(kServicePeriod);
        }
    });
    if (captureDevice_) SDL_PauseAudioDevice(captureDevice_, 0);
    SDL_PauseAudioDevice(outputDevice_, 0);
}

void SdlAudio::stop() {
    // Pausing waits for a running callback to finish, so nothing touches the pump afterwards
    if (outputDevice_) SDL_PauseAudioDevice(outputDevice_, 1);
    if (captureDevice_) SDL_PauseAudioDevice(captureDevice_, 1);
    serviceRun_ = false;
    if (service_.joinable()) service_.join();
}

std::string SdlAudio::describe() const {
    const double msPerFrame = 1000.0 / pump_.sampleRate();
    char line[640];
    std::string text;
    // The hardware buffer is what the driver granted; the SDL buffer sits on top of it
    const uint32_t outHw = outputHardwareFrames_ ? outputHardwareFrames_ : outputFrames_;
    std::snprintf(line, sizeof(line), "audio out: %s, %u Hz, SDL buffer %u frames, hardware buffer %s%u frames (%.2f ms)\n",
                  outputName_.c_str(), pump_.sampleRate(), outputFrames_, outputHardwareFrames_ ? "" : "unknown, assumed ", outHw,
                  outHw * msPerFrame);
    text += line;
    if (!captureDevice_) {
        std::snprintf(line, sizeof(line), "input: the scenario's capture; output side adds about %.2f ms (hardware buffer, ASSUMED to be the only one)\n",
                      outHw * msPerFrame);
        text += line;
        return text;
    }
    const uint32_t inHw = captureHardwareFrames_ ? captureHardwareFrames_ : captureFrames_;
    std::snprintf(line, sizeof(line), "audio in: %s, %u channel(s), channel %u used, SDL buffer %u frames, hardware buffer %s%u frames (%.2f ms)\n",
                  captureName_.c_str(), captureChannels_, config_.inputChannel, captureFrames_, captureHardwareFrames_ ? "" : "unknown, assumed ", inHw,
                  inHw * msPerFrame);
    text += line;
    // Capture buffer, then the ring (one block + margin) the node waits for, then the output buffer; the converters come on top
    const uint32_t frames = inHw + pump_.inputPrefillFrames() + outHw;
    std::snprintf(line, sizeof(line),
                  "round trip around the node: about %u frames (%.2f ms) = input buffer + input ring %u + output buffer (ASSUMED from the buffer"
                  " sizes, not measured; converter and driver latency come on top)\n",
                  frames, frames * msPerFrame, pump_.inputPrefillFrames());
    text += line;
    return text;
}

void SdlAudio::outputCallback(void* user, uint8_t* stream, int length) {
    auto* self = static_cast<SdlAudio*>(user);
    self->pump_.render(reinterpret_cast<float*>(stream), static_cast<uint32_t>(length) / (2 * sizeof(float)));
}

void SdlAudio::captureCallback(void* user, uint8_t* stream, int length) {
    auto* self = static_cast<SdlAudio*>(user);
    const uint32_t channels = self->captureChannels_;
    self->pump_.pushInput(reinterpret_cast<const float*>(stream), static_cast<uint32_t>(length) / (channels * sizeof(float)), channels,
                          self->config_.inputChannel);
}

}  // namespace audionode::uisim
