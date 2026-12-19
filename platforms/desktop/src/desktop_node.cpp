#include "jamzero/desktop/desktop_node.hpp"

#include <cstdio>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>

#include "jamzero/clock.hpp"
#include "jamzero/config/documents.hpp"
#include "jamzero/config/package.hpp"
#include "jamzero/desktop/directory_file_source.hpp"
#include "jamzero/desktop/file_settings_store.hpp"
#include "jamzero/network/aoo_runtime.hpp"

namespace jamzero::desktop {

using SteadyNow = std::chrono::steady_clock;

namespace {

constexpr uint32_t kMaxBlockFrames = 1024;  // the bridge feeds silence from a 1024-frame table
constexpr auto kServicePeriod = std::chrono::milliseconds(5);

// Seconds on the monotonic clock
double steadySeconds() { return std::chrono::duration<double>(SteadyNow::now().time_since_epoch()).count(); }

void updatePeak(std::atomic<float>& peak, float value) {
    float seen = peak.load(std::memory_order_relaxed);
    while (value > seen && !peak.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
    }
}

// Datagrams of a node without network go nowhere
class DropTransport final : public network::IPacketTransport {
public:
    void sendPacket(const uint8_t*, uint32_t, const network::Endpoint&) noexcept override {}
};

}  // namespace

// Monotonic time; "cycles" of the host runtime are nanoseconds
class DesktopNode::SteadyClock final : public IClock {
public:
    uint64_t nowNs() const noexcept override { return cycles(); }
    uint64_t cycles() const noexcept override {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(SteadyNow::now().time_since_epoch()).count());
    }
};

DesktopNode::DesktopNode(DesktopNodeConfig config) : config_(std::move(config)) {}

DesktopNode::~DesktopNode() { stop(); }

bool DesktopNode::start(std::string* error) {
    const auto fail = [&](const std::string& message) {
        if (error) *error = message;
        return false;
    };
    if (running_.load()) return true;

    // The package decides the sample rate and the block size
    auto source = std::make_shared<desktop::DirectoryFileSource>(config_.packageDir);
    {
        config::PackageLimits limits;
        std::vector<uint8_t> text;
        std::string err;
        config::DeviceConfig device;
        if (!config::readPackageFile(*source, limits, "config.json", limits.maxJsonBytes, text, &err) ||
            !config::parseDeviceConfig(std::string_view(reinterpret_cast<const char*>(text.data()), text.size()), limits, device, &err)) {
            return fail("package " + config_.packageDir + ": " + err);
        }
        sampleRate_ = device.audio.sampleRate;
        deviceRate_ = sampleRate_;
        blockFrames_ = device.audio.blockFrames;
    }
    if (blockFrames_ == 0 || blockFrames_ > kMaxBlockFrames) return fail("block_frames must be between 1 and " + std::to_string(kMaxBlockFrames));

    network::initAooRuntime(64u << 20);
    std::string err;
    if (config_.network && !socket_.open(config_.port, &err)) return fail(err);
    if (config_.network) {
        // The audio thread wakes the network thread once it took its received blocks and queued the ones to send (as the P4's task
        // notification): without it the network thread made the next received block only when a datagram came or its wait ended,
        // which a socket timeout rounds up to the kernel's tick (4 ms on a Linux server), and blocks were late (heard as clicks)
        if (::pipe(wakePipe_) != 0) {
            socket_.close();
            return fail("pipe() failed");
        }
        for (int fd : wakePipe_) ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
        socket_.setWake(
            [](void* context) {
                auto* self = static_cast<DesktopNode*>(context);
                if (self->wakePending_.exchange(true, std::memory_order_acq_rel)) return;
                const uint8_t byte = 1;
                [[maybe_unused]] const auto n = ::write(self->wakePipe_[1], &byte, 1);  // non-blocking: never waits
            },
            this);
    }
    if (!config_.network) offline_ = std::make_unique<DropTransport>();

    clock_ = std::make_unique<SteadyClock>();
    bridge_ = std::make_unique<DuplexBridge>(config_.inputChannels, blockFrames_, config_.marginFrames, config_.fixedLatency);
    host_ = std::make_unique<node::NodeHost>(bridge_->output(), blockFrames_);

    node::ControllerSettings settings;
    settings.nodeId = config_.nodeId;
    settings.costUnit = "host_ns";
    settings.deadlineTicks = static_cast<uint64_t>(blockFrames_ * 1e9 / sampleRate_);
    if (!config_.settingsFile.empty()) settings.store = std::make_shared<desktop::FileSettingsStore>(config_.settingsFile);
    // Rooms are made and joined on a node with a socket; their announces go to its own port
    settings.rooms = config_.network;
    if (config_.network) settings.roomPort = socket_.port();
    if (config_.network) settings.roomServer = config_.roomServer;
    settings.securityThread = true;  // room handshakes (X25519, ML-KEM) off the network thread
    settings.watchSequence = true;
    settings.onSequence = [](const std::string& path, const std::string& error) {
        std::fprintf(stderr, "%s\n", error.empty() ? (path + ": read again").c_str() : error.c_str());
    };
    if (config_.forceGuitarMode) {
        settings.overrideMode = true;
        settings.mode = domain::DeviceMode::Guitar;
    }
    network::IPacketTransport& transport = config_.network ? static_cast<network::IPacketTransport&>(socket_) : *offline_;
    controller_ = std::make_unique<node::NodeController>(*host_, bridge_->input(), transport, *clock_, settings);
    if (!controller_->importPackage(source, &err)) {
        if (config_.network) socket_.close();
        return fail("package " + config_.packageDir + ": " + (err.empty() ? controller_->lastError() : err));
    }

    running_ = true;
    if (config_.network) network_ = std::thread([this] { networkMain(); });
    service_ = std::thread([this] { serviceMain(); });
    return true;
}

void DesktopNode::stop() {
    if (!running_.exchange(false)) return;
    if (network_.joinable()) network_.join();
    if (service_.joinable()) service_.join();
    if (config_.network) {
        socket_.setWake(nullptr, nullptr);
        socket_.close();
        for (int& fd : wakePipe_) {
            if (fd >= 0) ::close(fd);
            fd = -1;
        }
    }
}

void DesktopNode::process(const float* in, uint32_t deviceChannels, uint32_t firstChannel, float* out, uint32_t frames) noexcept {
    const auto begin = SteadyNow::now();
    if (!running_.load(std::memory_order_relaxed)) {
        std::fill(out, out + static_cast<size_t>(frames) * 2, 0.0f);
        return;
    }
    if (in) {
        float peak = 0.0f;
        for (uint32_t i = 0; i < frames; ++i) peak = std::max(peak, std::fabs(in[static_cast<size_t>(i) * deviceChannels + std::min(firstChannel, deviceChannels - 1)]));
        updatePeak(inputPeak_, peak);
    }
    if (rate_.active()) {
        rate_.process(in, deviceChannels, firstChannel, out, frames, [this](const float* nodeIn, uint32_t channels, float* nodeOut, uint32_t nodeFrames) {
            bridge_->process(nodeIn, channels, 0, nodeOut, nodeFrames, [this] { host_->processAudioBlock(); });
        });
    } else {
        bridge_->process(in, deviceChannels, firstChannel, out, frames, [this] { host_->processAudioBlock(); });
    }

    float peak = 0.0f;
    for (uint32_t i = 0; i < frames * 2; ++i) peak = std::max(peak, std::fabs(out[i]));
    updatePeak(outputPeak_, peak);

    const uint64_t ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(SteadyNow::now() - begin).count());
    callbacks_.fetch_add(1, std::memory_order_relaxed);
    totalNs_.fetch_add(ns, std::memory_order_relaxed);
    if (ns > static_cast<uint64_t>(static_cast<double>(frames) * 1e9 / deviceRate_)) late_.fetch_add(1, std::memory_order_relaxed);
    uint64_t worst = worstNs_.load(std::memory_order_relaxed);
    while (ns > worst && !worstNs_.compare_exchange_weak(worst, ns, std::memory_order_relaxed)) {
    }
}

bool DesktopNode::setDeviceRate(uint32_t rate, std::string* error) {
    if (!rate_.prepare(rate, sampleRate_, config_.inputChannels)) {
        if (error) *error = "cannot convert between the device rate " + std::to_string(rate) + " Hz and the node rate " + std::to_string(sampleRate_) + " Hz";
        return false;
    }
    deviceRate_ = rate;
    bridge_->reset();  // a device that starts again starts from empty rings
    return true;
}

DesktopAudioStats DesktopNode::audioStats() const {
    DesktopAudioStats s;
    s.callbacks = callbacks_.load(std::memory_order_relaxed);
    s.lateCallbacks = late_.load(std::memory_order_relaxed);
    if (s.callbacks > 0) s.meanMicros = static_cast<double>(totalNs_.load(std::memory_order_relaxed)) * 1e-3 / static_cast<double>(s.callbacks);
    s.worstMicros = static_cast<double>(worstNs_.load(std::memory_order_relaxed)) * 1e-3;
    if (bridge_) {
        s.starvedFrames = bridge_->starvedFrames() + (rate_.active() ? rate_.starvedFrames() : 0);
        s.input = bridge_->inputStats();
    }
    return s;
}

// Waits for a datagram or the audio thread's wake (at most 1 ms: poll's timeout is not rounded to the kernel's tick), takes the
// datagrams, then pumps and sends the AoO session (as on the ESP32-P4)
void DesktopNode::networkMain() {
    uint8_t packet[1536];
    while (running_.load(std::memory_order_relaxed)) {
        pollfd fds[3] = {{socket_.fd(), POLLIN, 0}, {wakePipe_[0], POLLIN, 0}, {socket_.fd6(), POLLIN, 0}};
        ::poll(fds, socket_.hasIpv6() ? 3 : 2, 1);
        if (fds[1].revents & POLLIN) {
            uint8_t drain[16];
            wakePending_.store(false, std::memory_order_release);  // before the read: a wake after it writes again
            while (::read(wakePipe_[0], drain, sizeof(drain)) > 0) {
            }
        }
        network::Endpoint from;
        uint32_t n = socket_.receive(packet, sizeof(packet), from, 0);
        for (int drained = 0; n > 0 && drained < 16; ++drained) {
            host_->onPacket(packet, n, from, network::AooSession::ntpFromSeconds(3.9e9 + steadySeconds()));
            n = socket_.receive(packet, sizeof(packet), from, 0);
        }
        host_->networkPump(network::AooSession::ntpFromSeconds(3.9e9 + steadySeconds()));
        host_->networkSend();
    }
}

// Decodes ahead for the card player, analyses the tuner and releases graphs the audio thread has left
void DesktopNode::serviceMain() {
    uint32_t tick = 0;
    while (running_.load(std::memory_order_relaxed)) {
        controller_->service();
        if (++tick % 20 == 0) host_->collectRetired();
        std::this_thread::sleep_for(kServicePeriod);
    }
}

}  // namespace jamzero::desktop
