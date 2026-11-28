#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "jamzero/audio_io.hpp"
#include "jamzero/clock.hpp"
#include "jamzero/config/file_source.hpp"
#include "jamzero/network/packet_transport.hpp"

namespace jamzero::esp {

// 64-bit monotonic time and CPU cycle counter (the hardware counter is 32 bits and per core)
class EspClock final : public IClock {
public:
    uint64_t nowNs() const noexcept override;
    uint64_t cycles() const noexcept override;

private:
    mutable std::atomic<uint64_t> lastCycles_{0};
};

// Read-only package stored as plain files below a mounted directory (internal flash now, microSD later)
class PosixFileSource final : public config::IFileSource {
public:
    explicit PosixFileSource(std::string root) : root_(std::move(root)) {}
    ~PosixFileSource() override;

    bool fileSize(const std::string& path, uint64_t& size) override;
    bool read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) override;
    // Streams a big file: the last file read stays open, so sequential chunks need no reopen
    bool readRange(const std::string& path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string* error) override;
    bool list(const std::string& dir, std::vector<std::string>& names, std::string* error) override;
    bool listFolders(const std::string& dir, std::vector<std::string>& names, std::string* error) override;

private:
    // Lists the regular files (or the folders) of a package folder; hidden entries are left out
    bool listEntries(const std::string& dir, bool folders, std::vector<std::string>& names, std::string* error);
    bool resolve(const std::string& path, std::string& full, std::string* error) const;
    void closeStream();

    std::string root_;
    std::mutex streamMutex_;
    std::FILE* stream_ = nullptr;  // the file of the last readRange
    std::string streamPath_;
    uint64_t streamPos_ = 0;
};

// Stand-in for the I2S input: a sine wave on every channel
class SineInput final : public IAudioInput {
public:
    SineInput(uint32_t channels, float frequencyHz, float amplitude, uint32_t sampleRate);
    uint32_t channelCount() const noexcept override { return channels_; }
    void read(AudioBlock& out) noexcept override;

private:
    uint32_t channels_;
    float phase_ = 0.0f;
    float step_;
    float amplitude_;
};

// Meters what is played (level, frame count and a hash, no sample storage) and forwards it to the real output when there is one;
// without a downstream it stands in for the I2S output
class MeterOutput final : public IAudioOutput {
public:
    explicit MeterOutput(uint32_t channels, IAudioOutput* downstream = nullptr) : channels_(channels), downstream_(downstream) {}
    void setDownstream(IAudioOutput* downstream) { downstream_ = downstream; }
    uint32_t channelCount() const noexcept override { return channels_; }
    void write(const ConstAudioBlock& in) noexcept override;

    uint64_t frames() const noexcept { return frames_.load(std::memory_order_relaxed); }
    float peak() const noexcept { return peak_.load(std::memory_order_relaxed); }
    uint64_t hash() const noexcept { return hash_.load(std::memory_order_relaxed); }
    // Upward zero crossings of the first channel since boot (a tone's frequency is their rate)
    uint64_t crossings() const noexcept { return crossings_.load(std::memory_order_relaxed); }

    // Onsets of the first channel: the first sample at or above `threshold` after `holdoffFrames` quieter frames, timed in
    // esp_timer microseconds as the time of the write call plus the sample's offset. Off until enabled; at most kMaxOnsets kept.
    static constexpr uint32_t kMaxOnsets = 512;
    void enableOnsets(float threshold, uint32_t holdoffFrames, uint32_t sampleRate) noexcept;
    uint32_t onsetCount() const noexcept { return onsetCount_.load(std::memory_order_acquire); }
    int64_t onsetUs(uint32_t i) const noexcept { return onsets_[i]; }
    void resetPeak() noexcept { peak_.store(0.0f, std::memory_order_relaxed); }

private:
    uint32_t channels_;
    IAudioOutput* downstream_;
    std::atomic<uint64_t> frames_{0};
    std::atomic<float> peak_{0.0f};
    std::atomic<uint64_t> hash_{1469598103934665603ull};
    std::atomic<uint64_t> crossings_{0};
    float last_ = 0.0f;
    std::atomic<float> onsetThreshold_{0.0f};
    uint32_t onsetHoldoff_ = 0, onsetQuiet_ = 0, onsetRate_ = 48000;
    int64_t onsets_[kMaxOnsets] = {};
    std::atomic<uint32_t> onsetCount_{0};
};

// State of the wired network interface
struct EthernetInfo {
    bool linkUp = false;
    bool hasAddress = false;
    uint32_t ipv4 = 0;     // host byte order
    uint32_t gateway = 0;  // host byte order
    uint8_t mac[6] = {};
};

// Brings up the internal EMAC (RMII PHY as on the ESP32-P4 Function EV Board) and waits for a DHCP lease or, without a DHCP
// server, a link-local 169.254.x.x address (AutoIP);
// returns true once the interface has an address. Safe to call once.
// With staticIp (host order, not 0) the DHCP client stays off and the interface takes that address with a /24 mask
// as soon as the link is up (a direct cable between two boards has no DHCP server).
bool startEthernet(uint32_t timeoutMs, EthernetInfo& info, uint32_t staticIp = 0);
// Reads the interface's current address into `info` (DHCP may replace a link-local address later); false without one
bool refreshEthernetAddress(EthernetInfo& info);

}  // namespace jamzero::esp
