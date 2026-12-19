#include "jamzero/desktop/duplex_audio.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

#include "jamzero/windows_api.hpp"  // before miniaudio, which includes windows.h

// Only what a duplex device needs; the file formats, the engine and the node graph stay out of the binary
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

namespace jamzero::desktop {

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// Finds the device called `wanted`, else the first whose name contains it (case-insensitive); an empty name keeps the default (id left null)
bool pickDevice(const ma_device_info* infos, ma_uint32 count, const std::string& wanted, ma_device_id& id, bool& useId, std::string& name) {
    useId = false;
    if (wanted.empty()) return true;
    for (ma_uint32 i = 0; i < count; ++i) {
        if (wanted == infos[i].name) {
            id = infos[i].id;
            useId = true;
            name = infos[i].name;
            return true;
        }
    }
    const std::string needle = lower(wanted);
    for (ma_uint32 i = 0; i < count; ++i) {
        if (lower(infos[i].name).find(needle) != std::string::npos) {
            id = infos[i].id;
            useId = true;
            name = infos[i].name;
            return true;
        }
    }
    return false;
}

}  // namespace

struct DuplexAudio::Impl {
    ma_context context{};
    ma_device device{};
    bool contextOpen = false;
    bool deviceOpen = false;
    bool capture = true;
    Callback callback = nullptr;
    void* user = nullptr;
    std::string inputName = "default input";
    std::string outputName = "default output";
    uint32_t requestedPeriod = 0;
    uint32_t deviceInputChannels = 0;

    static void onData(ma_device* device, void* output, const void* input, ma_uint32 frames) {
        auto* self = static_cast<Impl*>(device->pUserData);
        self->callback(self->user, static_cast<const float*>(input), self->deviceInputChannels, static_cast<float*>(output), frames);
    }
};

DuplexAudio::DuplexAudio() : impl_(std::make_unique<Impl>()) {}

DuplexAudio::~DuplexAudio() {
    stop();
    if (impl_->deviceOpen) ma_device_uninit(&impl_->device);
    if (impl_->contextOpen) ma_context_uninit(&impl_->context);
}

bool DuplexAudio::list(std::vector<AudioDeviceInfo>& inputs, std::vector<AudioDeviceInfo>& outputs, std::string* error) {
    ma_context context;
    if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS) {
        if (error) *error = "cannot open the audio system";
        return false;
    }
    ma_device_info* playback = nullptr;
    ma_device_info* capture = nullptr;
    ma_uint32 playbackCount = 0, captureCount = 0;
    const bool ok = ma_context_get_devices(&context, &playback, &playbackCount, &capture, &captureCount) == MA_SUCCESS;
    if (ok) {
        for (ma_uint32 i = 0; i < captureCount; ++i) inputs.push_back({capture[i].name, capture[i].isDefault != 0});
        for (ma_uint32 i = 0; i < playbackCount; ++i) outputs.push_back({playback[i].name, playback[i].isDefault != 0});
    } else if (error) {
        *error = "cannot list the audio devices";
    }
    ma_context_uninit(&context);
    return ok;
}

bool DuplexAudio::open(const DuplexConfig& config, Callback callback, void* user, std::string* error) {
    Impl& s = *impl_;
    const auto fail = [&](const std::string& message) {
        if (error) *error = message;
        return false;
    };
    if (ma_context_init(nullptr, 0, nullptr, &s.context) != MA_SUCCESS) return fail("cannot open the audio system");
    s.contextOpen = true;

    ma_device_info* playback = nullptr;
    ma_device_info* capture = nullptr;
    ma_uint32 playbackCount = 0, captureCount = 0;
    if (ma_context_get_devices(&s.context, &playback, &playbackCount, &capture, &captureCount) != MA_SUCCESS) return fail("cannot list the audio devices");

    ma_device_config dc = ma_device_config_init(config.capture ? ma_device_type_duplex : ma_device_type_playback);
    dc.sampleRate = config.sampleRate;
    dc.periodSizeInFrames = config.periodFrames;
    dc.periods = 2;
    dc.performanceProfile = ma_performance_profile_low_latency;
    dc.dataCallback = &Impl::onData;
    dc.pUserData = &s;
    dc.playback.format = ma_format_f32;
    dc.playback.channels = 2;
    dc.capture.format = ma_format_f32;
    dc.capture.channels = 0;  // the capture device's own channel count, so any channel of an interface can be picked

    ma_device_id outputId{}, inputId{};
    bool useOutputId = false, useInputId = false;
    if (!pickDevice(playback, playbackCount, config.outputDevice, outputId, useOutputId, s.outputName)) {
        return fail("no output device matches \"" + config.outputDevice + "\"");
    }
    if (useOutputId) dc.playback.pDeviceID = &outputId;
    if (config.capture) {
        if (!pickDevice(capture, captureCount, config.inputDevice, inputId, useInputId, s.inputName)) {
            return fail("no input device matches \"" + config.inputDevice + "\"");
        }
        if (useInputId) dc.capture.pDeviceID = &inputId;
    }

    s.capture = config.capture;
    s.callback = callback;
    s.user = user;
    s.requestedPeriod = config.periodFrames;
    if (ma_device_init(&s.context, &dc, &s.device) != MA_SUCCESS) {
        return fail("cannot open the audio device (macOS asks for microphone access the first time: allow it for the app running jamzero)");
    }
    s.deviceOpen = true;
    s.deviceInputChannels = config.capture ? s.device.capture.channels : 0;
    return true;
}

bool DuplexAudio::start(std::string* error) {
    if (ma_device_start(&impl_->device) != MA_SUCCESS) {
        if (error) *error = "cannot start the audio device";
        return false;
    }
    return true;
}

void DuplexAudio::stop() {
    if (impl_->deviceOpen && ma_device_is_started(&impl_->device)) ma_device_stop(&impl_->device);
}

uint32_t DuplexAudio::inputChannels() const { return impl_->deviceInputChannels; }

std::string DuplexAudio::outputName() const { return impl_->deviceOpen ? std::string(impl_->device.playback.name) : std::string(); }

std::string DuplexAudio::inputName() const {
    return impl_->deviceOpen && impl_->capture ? std::string(impl_->device.capture.name) : std::string();
}

uint32_t DuplexAudio::periodFrames() const { return impl_->deviceOpen ? impl_->device.playback.internalPeriodSizeInFrames : 0; }

uint32_t DuplexAudio::sampleRate() const { return impl_->deviceOpen ? impl_->device.sampleRate : 0; }

std::string DuplexAudio::describe() const {
    const Impl& s = *impl_;
    if (!s.deviceOpen) return "audio device closed\n";
    const ma_device& d = s.device;
    const double msPerFrame = 1000.0 / d.sampleRate;
    char line[512];
    std::string text;
    const uint32_t outFrames = d.playback.internalPeriodSizeInFrames;
    std::snprintf(line, sizeof(line), "audio out: %s, %u Hz (device %u Hz), %u x %u frames (%.2f ms per buffer)\n", d.playback.name, d.sampleRate,
                  d.playback.internalSampleRate, d.playback.internalPeriods, outFrames, outFrames * msPerFrame);
    text += line;
    if (!s.capture) return text;
    const uint32_t inFrames = d.capture.internalPeriodSizeInFrames;
    std::snprintf(line, sizeof(line), "audio in: %s, %u channel(s), device %u Hz, %u x %u frames (%.2f ms per buffer)\n", d.capture.name,
                  d.capture.channels, d.capture.internalSampleRate, d.capture.internalPeriods, inFrames, inFrames * msPerFrame);
    text += line;
    std::snprintf(line, sizeof(line),
                  "software latency around the node: about %u frames (%.2f ms) = input buffer + output buffer + one block (ASSUMED from the buffer sizes,"
                  " not measured; converter and driver latency come on top)\n",
                  inFrames + outFrames + s.requestedPeriod, (inFrames + outFrames + s.requestedPeriod) * msPerFrame);
    text += line;
    return text;
}

}  // namespace jamzero::desktop
