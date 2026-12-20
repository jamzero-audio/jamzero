#include "jamzero/desktop/duplex_audio.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

#include "RtAudio.h"
#include "jamzero/desktop/drift_ring.hpp"
#include "jamzero/dsp/rate_converter.hpp"

namespace jamzero::desktop {

namespace {

constexpr uint32_t kDriftMarginFrames = 48;  // lateness of the two device threads the ring covers (ASSUMED)

double nowSeconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// RtAudio puts the manufacturer before the name on macOS ("Apple Inc.: MacBook Pro Speakers"): keep the name
std::string displayName(const std::string& name) {
#if defined(__APPLE__)
    const size_t colon = name.find(": ");
    if (colon != std::string::npos && colon + 2 < name.size()) return name.substr(colon + 2);
#endif
    return name;
}

// The rate the device runs at now
uint32_t ownRate(const RtAudio::DeviceInfo& info) { return info.currentSampleRate ? info.currentSampleRate : info.preferredSampleRate; }

// RtAudio and the last error it reported (it may report from a thread of its own)
struct Stream {
    std::mutex mutex;
    std::string text;
    RtAudio rt{RtAudio::UNSPECIFIED, [this](RtAudioErrorType, const std::string& message) {
                   std::lock_guard<std::mutex> lock(mutex);
                   text = message;
               }};

    std::string error() {
        std::lock_guard<std::mutex> lock(mutex);
        return text.empty() ? std::string("unknown error") : text;
    }
    std::vector<RtAudio::DeviceInfo> devices() {
        std::vector<RtAudio::DeviceInfo> found;
        for (unsigned int id : rt.getDeviceIds()) found.push_back(rt.getDeviceInfo(id));
        return found;
    }
    void close() {
        if (rt.isStreamRunning()) rt.abortStream();  // stopStream waits for a callback, which an unplugged device never makes
        if (rt.isStreamOpen()) rt.closeStream();
    }
};

// The device called `wanted`, else the first whose name contains it (case-insensitive); the default for an empty name
bool pickDevice(const std::vector<RtAudio::DeviceInfo>& devices, bool input, const std::string& wanted, RtAudio::DeviceInfo& picked) {
    const RtAudio::DeviceInfo* found = nullptr;
    int best = 0;
    for (const RtAudio::DeviceInfo& d : devices) {
        if ((input ? d.inputChannels : d.outputChannels) == 0) continue;
        int score = 0;
        if (wanted.empty()) score = (input ? d.isDefaultInput : d.isDefaultOutput) ? 2 : 1;
        else if (displayName(d.name) == wanted || d.name == wanted) score = 2;
        else if (lower(d.name).find(lower(wanted)) != std::string::npos) score = 1;
        if (score > best) {
            best = score;
            found = &d;
        }
    }
    if (found) picked = *found;
    return found != nullptr;
}

}  // namespace

struct DuplexAudio::Impl {
    Stream output;                  // the output, and the capture when both are one device
    std::unique_ptr<Stream> input;  // the capture of another device
    Callback callback = nullptr;
    void* user = nullptr;
    std::string inputName;
    std::string outputName;
    bool open = false;
    uint32_t rate = 0;
    uint32_t inputRate = 0;
    uint32_t inputChannels = 0;
    uint32_t outputChannels = 2;
    uint32_t period = 0;
    uint32_t inputPeriod = 0;
    std::vector<float> stereo;    // for an output of one channel
    std::atomic<bool> playing{false};
    std::atomic<int> inside{0};   // callbacks running now
    PacketMeter outputPackets;    // output thread only
    std::atomic<uint32_t> outputPacket{0};

    // Capture of another device: converted to the output's rate by its own thread, then pulled by the output's
    DriftRing ring;
    std::vector<float> captured;  // what the output thread pulled
    dsp::RateConverter converter;
    std::vector<std::vector<float>> planarIn, planarOut;
    std::vector<const float*> inPointers;
    std::vector<float*> outPointers;
    std::vector<float> converted;

    // Counts a callback in, and tells whether it may still touch the node
    struct Guard {
        explicit Guard(Impl& impl) : s(impl) { s.inside.fetch_add(1); }
        ~Guard() { s.inside.fetch_sub(1); }
        bool playing() const { return s.playing.load(); }
        Impl& s;
    };

    static int onOutput(void* out, void* in, unsigned int frames, double, RtAudioStreamStatus, void* user) {
        Impl& s = *static_cast<Impl*>(user);
        float* device = static_cast<float*>(out);
        const Guard guard(s);
        if (!guard.playing() || frames > s.period) {
            std::fill_n(device, static_cast<size_t>(frames) * s.outputChannels, 0.0f);
            return 0;
        }
        const double now = nowSeconds();
        if (s.outputPackets.add(frames, now, s.rate) && s.outputPackets.count >= 8) s.outputPacket.store(s.outputPackets.usual(), std::memory_order_relaxed);
        const float* capture = static_cast<const float*>(in);
        if (s.input) {
            s.ring.pull(s.captured.data(), frames, now);
            capture = s.captured.data();
        }
        float* play = s.outputChannels == 2 ? device : s.stereo.data();
        s.callback(s.user, capture, s.inputChannels, play, frames);
        if (s.outputChannels == 1) {
            for (unsigned int i = 0; i < frames; ++i) device[i] = 0.5f * (play[2 * i] + play[2 * i + 1]);
        }
        return 0;
    }

    static int onInput(void*, void* in, unsigned int frames, double, RtAudioStreamStatus, void* user) {
        Impl& s = *static_cast<Impl*>(user);
        const double now = nowSeconds();
        const Guard guard(s);
        if (!guard.playing() || !in || frames > s.inputPeriod) return 0;
        const float* samples = static_cast<const float*>(in);
        if (s.inputRate == s.rate) {
            s.ring.push(samples, frames, now);
            return 0;
        }
        const uint32_t channels = s.inputChannels;
        for (uint32_t c = 0; c < channels; ++c) {
            for (unsigned int i = 0; i < frames; ++i) s.planarIn[c][i] = samples[static_cast<size_t>(i) * channels + c];
        }
        const size_t made = s.converter.process(s.inPointers.data(), frames, s.outPointers.data());
        for (uint32_t c = 0; c < channels; ++c) {
            for (size_t i = 0; i < made; ++i) s.converted[i * channels + c] = s.planarOut[c][i];
        }
        s.ring.push(s.converted.data(), static_cast<uint32_t>(made), now);
        return 0;
    }

    // Opens the capture of another device than the output's, at its own rate
    bool openInput(const RtAudio::DeviceInfo& device, uint32_t wantedPeriod, std::string& why) {
        inputRate = ownRate(device);
        RtAudio::StreamParameters parameters;
        parameters.deviceId = device.ID;
        parameters.nChannels = inputChannels;
        RtAudio::StreamOptions options;
        options.numberOfBuffers = 2;
        unsigned int frames = std::max(1u, static_cast<uint32_t>(static_cast<uint64_t>(wantedPeriod) * inputRate / rate));
        if (input->rt.openStream(nullptr, &parameters, RTAUDIO_FLOAT32, inputRate, &frames, &Impl::onInput, this, &options) != RTAUDIO_NO_ERROR) {
            why = input->error();
            return false;
        }
        inputPeriod = frames;
        uint32_t pushed = frames;
        if (inputRate != rate) {
            if (!converter.prepare(inputRate, rate, inputChannels)) {
                why = "cannot convert its " + std::to_string(inputRate) + " Hz to the output's " + std::to_string(rate) + " Hz";
                return false;
            }
            pushed = static_cast<uint32_t>(converter.maxOutFrames(frames));
            planarIn.assign(inputChannels, std::vector<float>(frames));
            planarOut.assign(inputChannels, std::vector<float>(pushed));
            converted.assign(static_cast<size_t>(pushed) * inputChannels, 0.0f);
            for (uint32_t c = 0; c < inputChannels; ++c) {
                inPointers.push_back(planarIn[c].data());
                outPointers.push_back(planarOut[c].data());
            }
        }
        ring.prepare(inputChannels, rate, pushed, period, kDriftMarginFrames);
        captured.assign(static_cast<size_t>(period) * inputChannels, 0.0f);
        return true;
    }

    void close() {
        playing = false;
        while (inside.load() != 0) std::this_thread::yield();
        if (input) input->close();
        output.close();
        outputPackets = PacketMeter{};
        outputPacket = 0;
        open = false;
    }
};

DuplexAudio::DuplexAudio() : impl_(std::make_unique<Impl>()) {}

DuplexAudio::~DuplexAudio() { impl_->close(); }

bool DuplexAudio::list(std::vector<AudioDeviceInfo>& inputs, std::vector<AudioDeviceInfo>& outputs, std::string* error) {
    Stream stream;
    if (stream.rt.getCurrentApi() == RtAudio::RTAUDIO_DUMMY) {
        if (error) *error = "no audio system in this build";
        return false;
    }
    for (const RtAudio::DeviceInfo& d : stream.devices()) {
        if (d.inputChannels) inputs.push_back({displayName(d.name), d.isDefaultInput});
        if (d.outputChannels) outputs.push_back({displayName(d.name), d.isDefaultOutput});
    }
    return true;
}

bool DuplexAudio::open(const DuplexConfig& config, Callback callback, void* user, std::string* error) {
    Impl& s = *impl_;
    const auto fail = [&](const std::string& message) {
        s.close();
        if (error) *error = message;
        return false;
    };
    if (s.open) return fail("the audio device is already open");

    const std::vector<RtAudio::DeviceInfo> devices = s.output.devices();
    RtAudio::DeviceInfo out, in;
    if (!pickDevice(devices, false, config.outputDevice, out)) {
        return fail(config.outputDevice.empty() ? "no output device" : "no output device matches \"" + config.outputDevice + "\"");
    }
    s.outputName = displayName(out.name);
    s.outputChannels = std::min(2u, out.outputChannels);
    s.callback = callback;
    s.user = user;
    s.rate = s.inputRate = config.sampleRate ? config.sampleRate : ownRate(out);

    RtAudio::StreamParameters outParameters, inParameters;
    outParameters.deviceId = out.ID;
    outParameters.nChannels = s.outputChannels;
    bool together = false;
    if (config.capture) {
        if (config.inputDevice.empty() && pickDevice(devices, true, std::string(), in) && !in.isDefaultInput && out.inputChannels) in = out;
        if (!in.ID && !pickDevice(devices, true, config.inputDevice, in)) {
            return fail(config.inputDevice.empty() ? "no input device" : "no input device matches \"" + config.inputDevice + "\"");
        }
        s.inputName = displayName(in.name);
        s.inputChannels = in.inputChannels;  // all of them, so any channel of an interface can be picked
        together = in.ID == out.ID && !config.separateStreams;
        inParameters.deviceId = in.ID;
        inParameters.nChannels = in.inputChannels;
    }

    // Not RTAUDIO_MINIMIZE_LATENCY: it replaces the buffer asked for by the smallest the driver takes (15 frames)
    RtAudio::StreamOptions options;
    options.numberOfBuffers = 2;
    unsigned int frames = config.periodFrames;
    if (s.output.rt.openStream(&outParameters, together ? &inParameters : nullptr, RTAUDIO_FLOAT32, s.rate, &frames, &Impl::onOutput, &s, &options) !=
        RTAUDIO_NO_ERROR) {
        return fail("cannot open the audio device " + s.outputName + ": " + s.output.error());
    }
    s.period = s.inputPeriod = frames;
    s.stereo.assign(static_cast<size_t>(frames) * 2, 0.0f);
    if (config.capture && !together) {
        s.input = std::make_unique<Stream>();
        // The identifiers belong to one RtAudio: find the device again in the other
        RtAudio::DeviceInfo same;
        for (const RtAudio::DeviceInfo& d : s.input->devices()) {
            if (d.name == in.name && d.inputChannels && (!same.ID || d.ID == in.ID)) same = d;
        }
        std::string why = "it is gone";
        if (!same.ID || !s.openInput(same, config.periodFrames, why)) return fail("cannot open the input device " + s.inputName + ": " + why);
    }
    s.open = true;
    return true;
}

bool DuplexAudio::start(std::string* error) {
    Impl& s = *impl_;
    s.playing = true;
    Stream* failed = nullptr;
    if (s.input && s.input->rt.startStream() != RTAUDIO_NO_ERROR) failed = s.input.get();
    else if (s.output.rt.startStream() != RTAUDIO_NO_ERROR) failed = &s.output;
    if (!failed) return true;
    if (error) *error = "cannot start the audio device: " + failed->error();
    stop();
    return false;
}

void DuplexAudio::stop() {
    Impl& s = *impl_;
    s.playing = false;
    while (s.inside.load() != 0) std::this_thread::yield();
    if (s.input && s.input->rt.isStreamRunning()) s.input->rt.abortStream();
    if (s.output.rt.isStreamRunning()) s.output.rt.abortStream();
}

uint32_t DuplexAudio::inputChannels() const { return impl_->open ? impl_->inputChannels : 0; }

std::string DuplexAudio::outputName() const { return impl_->open ? impl_->outputName : std::string(); }

std::string DuplexAudio::inputName() const { return impl_->open ? impl_->inputName : std::string(); }

uint32_t DuplexAudio::periodFrames() const { return impl_->open ? impl_->period : 0; }

DevicePackets DuplexAudio::packets() const {
    const Impl& s = *impl_;
    if (!s.open) return {};
    DevicePackets p;
    p.output = s.outputPacket.load(std::memory_order_relaxed);
    if (s.inputChannels) p.input = s.input ? s.ring.capturePacketFrames() : p.output;
    return p;
}

uint32_t DuplexAudio::sampleRate() const { return impl_->open ? impl_->rate : 0; }

uint64_t DuplexAudio::inputGaps() const { return impl_->input ? impl_->ring.gaps() : 0; }

std::string DuplexAudio::describe() const {
    const Impl& s = *impl_;
    if (!s.open) return "audio device closed\n";
    const double msPerFrame = 1000.0 / s.rate;
    char line[512];
    std::string text;
    std::snprintf(line, sizeof(line), "audio out: %s, %u Hz, %u frames (%.2f ms per buffer)\n", s.outputName.c_str(), s.rate, s.period, s.period * msPerFrame);
    text += line;
    if (!s.inputChannels) return text;
    std::snprintf(line, sizeof(line), "audio in: %s, %u channel(s), %u Hz, %u frames%s\n", s.inputName.c_str(), s.inputChannels, s.inputRate, s.inputPeriod,
                  s.input ? ", another device than the output: joined by a ring that follows the two clocks" : "");
    text += line;
    // One device: input buffer + output buffer + the buffer the callback gets late. Two: the ring's distance on top of both buffers
    const double latency = s.input ? s.period + static_cast<double>(s.inputPeriod) * s.rate / s.inputRate + s.ring.targetFrames() + (s.inputRate != s.rate ? s.converter.latencySeconds() * s.rate : 0.0) : 3.0 * s.period;
    std::snprintf(line, sizeof(line),
                  "software latency around the node: about %.0f frames (%.2f ms) (ASSUMED from the buffer sizes, not measured; converter and driver latency"
                  " come on top)\n",
                  latency, latency * msPerFrame);
    text += line;
    return text;
}

}  // namespace jamzero::desktop
