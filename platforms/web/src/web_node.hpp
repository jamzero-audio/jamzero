#pragma once

// The node of a web page or Node.js (see web_node.cpp): one thread runs its audio, its commands and its service in turn

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include "jamzero/clock.hpp"
#include "jamzero/config/authoring.hpp"
#include "jamzero/config/documents.hpp"
#include "jamzero/config/file_source.hpp"
#include "jamzero/config/package.hpp"
#include "jamzero/control/control.hpp"
#include "jamzero/control/json.hpp"
#include "jamzero/control/session.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/node/node_controller.hpp"
#include "jamzero/node/node_host.hpp"

#ifndef JAMZERO_VERSION
#define JAMZERO_VERSION "0.0.0"
#endif

namespace jamzero::web {


inline constexpr uint32_t kMaxFrames = 4096;  // the most frames one jz_process call takes

// Monotonic time (WASI clock_time_get: performance.now() in a page)
class WebClock final : public IClock {
public:
    uint64_t nowNs() const noexcept override {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    uint64_t cycles() const noexcept override { return nowNs(); }
    double seconds() const noexcept { return static_cast<double>(nowNs()) * 1e-9; }
};

// The capture of one block: a window into the caller's mono input buffer
class BlockInput final : public IAudioInput {
public:
    void set(const float* samples) noexcept { samples_ = samples; }
    uint32_t channelCount() const noexcept override { return 1; }
    void read(AudioBlock& out) noexcept override {
        for (uint32_t c = 0; c < out.channelCount; ++c) {
            if (samples_) {
                std::memcpy(out.channels[c], samples_, out.frames * sizeof(float));
            } else {
                std::fill(out.channels[c], out.channels[c] + out.frames, 0.0f);
            }
        }
    }

private:
    const float* samples_ = nullptr;
};

// The master of one block, into the caller's left and right buffers (a mono master goes to both)
class BlockOutput final : public IAudioOutput {
public:
    void set(float* left, float* right) noexcept {
        left_ = left;
        right_ = right;
    }
    uint32_t channelCount() const noexcept override { return 2; }
    void write(const ConstAudioBlock& in) noexcept override {
        if (!left_ || in.channelCount == 0) return;
        std::memcpy(left_, in.channels[0], in.frames * sizeof(float));
        std::memcpy(right_, in.channels[in.channelCount > 1 ? 1 : 0], in.frames * sizeof(float));
    }

private:
    float* left_ = nullptr;
    float* right_ = nullptr;
};

// Datagrams of a node without network go nowhere
class DropTransport final : public network::IPacketTransport {
public:
    void sendPacket(const uint8_t*, uint32_t, const network::Endpoint&) noexcept override {}
};


// One node and its control session
struct WebNode {
    std::shared_ptr<config::MemoryFileSource> files = std::make_shared<config::MemoryFileSource>();
    WebClock clock;
    BlockInput input;
    BlockOutput output;
    DropTransport transport;
    std::unique_ptr<node::NodeHost> host;
    std::unique_ptr<node::NodeController> controller;
    std::unique_ptr<control::NodeTarget> target;
    std::unique_ptr<control::Api> api;
    control::SessionConfig sessionConfig;
    control::AuthGuard guard;
    std::unique_ptr<control::Session> session;
    control::LineReader reader{1u << 20};  // presets with every stage stay far below; the caller is in the same page
    uint32_t sampleRate = 48000;
    uint32_t blockFrames = 64;
    uint32_t serviceCalls = 0;
    std::vector<float> in = std::vector<float>(kMaxFrames, 0.0f);
    std::vector<float> outLeft = std::vector<float>(kMaxFrames, 0.0f);
    std::vector<float> outRight = std::vector<float>(kMaxFrames, 0.0f);
    std::string text;               // the last string result (valid until the next call that returns one)
    std::vector<uint8_t> bytes;     // the last file read
    std::string error;

    // Reads the package's rate and block, builds the host and the controller, imports the package
    bool start() {
        config::PackageLimits limits;
        std::vector<uint8_t> raw;
        config::DeviceConfig device;
        if (!config::readPackageFile(*files, limits, "config.json", limits.maxJsonBytes, raw, &error) ||
            !config::parseDeviceConfig(std::string_view(reinterpret_cast<const char*>(raw.data()), raw.size()), limits, device, &error)) {
            error = "config.json: " + error;
            return false;
        }
        sampleRate = device.audio.sampleRate;
        blockFrames = device.audio.blockFrames;
        if (blockFrames == 0 || kMaxFrames % blockFrames != 0) {
            error = "block_frames must divide " + std::to_string(kMaxFrames);
            return false;
        }

        network::initAooRuntime(16u << 20);
        host = std::make_unique<node::NodeHost>(output, blockFrames);
        node::ControllerSettings settings;
        settings.nodeId = 1;
        settings.costUnit = "host_ns";
        settings.deadlineTicks = static_cast<uint64_t>(blockFrames * 1e9 / sampleRate);
        settings.rooms = false;  // no network in a page yet
        controller = std::make_unique<node::NodeController>(*host, input, transport, clock, settings);
        if (!controller->importPackage(files, &error)) {
            if (error.empty()) error = controller->lastError();
            controller.reset();
            host.reset();
            return false;
        }
        target = std::make_unique<control::NodeTarget>(*host, *controller);
        api = std::make_unique<control::Api>(*target);
        sessionConfig.device = "JamZero Web";
        sessionConfig.firmware = JAMZERO_VERSION;
        session = std::make_unique<control::Session>(*api, sessionConfig, guard, 0x7F000001u);  // loopback: no password
        return true;
    }
};

}  // namespace jamzero::web
