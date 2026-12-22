#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include "jamzero/desktop/duplex_bridge.hpp"
#include "jamzero/desktop/rate_adapter.hpp"
#include "jamzero/desktop/wake_signal.hpp"
#include "jamzero/network/udp_socket.hpp"
#include "jamzero/node/node_controller.hpp"
#include "jamzero/node/node_host.hpp"

namespace jamzero::desktop {

struct DesktopNodeConfig {
    std::string packageDir;        // the node's package (config.json, presets, models, tracks); edited in place
    bool factoryAmps = false;      // the amps that come with JamZero beside the package's, always there (the user's own package)
    std::string settingsFile;      // last mode, preset and room; empty = not remembered
    uint16_t port = 9000;          // UDP port of the AoO socket, the one the peers' configuration points at
    uint16_t nodeId = 1;
    uint32_t inputChannels = 1;    // channels of the local capture the node reads
    uint32_t marginFrames = 0;     // extra capture frames kept against device jitter (0 = none)
    bool network = true;           // false: no socket and no network thread (a plugin instance: no room, no port to share)
    bool fixedLatency = false;     // the bridge always holds one block minus one frame, so the delay does not depend on the
                                   // first buffer size (a plugin reports its latency to the host once)
    bool forceGuitarMode = false;  // the guitar chain whatever mode config.json or the saved settings name
    std::string roomServer;        // host[:port] where rooms also meet across networks (unless the package names one); empty: none
};

// Timing of the audio callbacks on the wall clock
struct DesktopAudioStats {
    uint64_t callbacks = 0;
    uint64_t lateCallbacks = 0;  // callbacks that took longer than the audio they produced
    double meanMicros = 0.0;
    double worstMicros = 0.0;
    uint64_t starvedFrames = 0;   // node output missing (bridge) plus converter FIFO underruns
    desktop::LiveInputStats input;
};

// A real node on a desktop OS: the same NodeHost, NodeController and AoO session as the firmware, on a real UDP socket and a real clock.
// Threads: the audio device calls process(); a network thread receives, pumps and sends; a service thread decodes the card player and
// frees retired graphs; the owner (the UI) is the control thread.
class DesktopNode {
public:
    explicit DesktopNode(DesktopNodeConfig config);
    ~DesktopNode();

    DesktopNode(const DesktopNode&) = delete;
    DesktopNode& operator=(const DesktopNode&) = delete;

    // Opens the socket, imports the package and starts the network and service threads; false with a reason on failure
    bool start(std::string* error);
    // Stops the threads (the audio device must already be stopped)
    void stop();

    // Audio thread, once per device callback: `in` has `deviceChannels` interleaved channels (null = silence), `out` gets `frames` stereo frames
    void process(const float* in, uint32_t deviceChannels, uint32_t firstChannel, float* out, uint32_t frames) noexcept;

    // The device callback shape of DuplexAudio (reads from the channel set by setInputChannel)
    static void deviceCallback(void* self, const float* in, uint32_t deviceChannels, float* out, uint32_t frames) {
        auto* node = static_cast<DesktopNode*>(self);
        node->process(in, deviceChannels, node->firstChannel_, out, frames);
    }

    node::NodeController& controller() { return *controller_; }
    node::NodeHost& host() { return *host_; }
    uint32_t sampleRate() const { return sampleRate_; }
    uint32_t blockFrames() const { return blockFrames_; }
    uint16_t port() const { return config_.network ? socket_.port() : 0; }
    // Frames the bridge holds in front of the node at the node rate (fixedLatency: block - 1)
    uint32_t bridgeLatencyFrames() const { return config_.fixedLatency ? blockFrames_ - 1 : 0; }
    const std::string& packageDir() const { return config_.packageDir; }
    // The first channel of the capture device the node listens to; call before the device starts
    void setInputChannel(uint32_t channel) { firstChannel_ = channel; }
    // Rate the audio device runs at; another rate than the node's puts a converter (dsp::RateConverter) on both directions.
    // Call after start() and before the device starts (also before a device switch: the rings start empty again). False when
    // the rate cannot be converted.
    bool setDeviceRate(uint32_t rate, std::string* error);
    uint32_t deviceRate() const { return deviceRate_; }
    // Round trip delay of the conversion in seconds (0 when the device runs at the node rate)
    double conversionLatencySeconds() const { return rate_.active() ? rate_.latencySeconds() : 0.0; }

    DesktopAudioStats audioStats() const;
    // Peaks (linear) since the last call
    float takeInputPeak() { return inputPeak_.exchange(0.0f, std::memory_order_relaxed); }
    float takeOutputPeak() { return outputPeak_.exchange(0.0f, std::memory_order_relaxed); }

private:
    class SteadyClock;

    void networkMain();
    void serviceMain();

    DesktopNodeConfig config_;
    uint32_t sampleRate_ = 48000;
    uint32_t blockFrames_ = 64;
    uint32_t firstChannel_ = 0;
    uint32_t deviceRate_ = 48000;
    RateAdapter rate_;

    std::unique_ptr<SteadyClock> clock_;
    network::UdpSocket socket_;
    std::unique_ptr<network::IPacketTransport> offline_;  // where datagrams go without a network
    std::unique_ptr<DuplexBridge> bridge_;
    std::unique_ptr<node::NodeHost> host_;
    std::unique_ptr<node::NodeController> controller_;

    std::atomic<bool> running_{false};
    WakeSignal wake_;  // the audio thread's wake, which the network thread polls with the socket
    std::thread network_;
    std::thread service_;

    std::atomic<uint64_t> callbacks_{0};
    std::atomic<uint64_t> late_{0};
    std::atomic<uint64_t> totalNs_{0};
    std::atomic<uint64_t> worstNs_{0};
    std::atomic<float> inputPeak_{0.0f};
    std::atomic<float> outputPeak_{0.0f};
};

}  // namespace jamzero::desktop
