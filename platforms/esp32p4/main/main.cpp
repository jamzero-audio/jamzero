// ESP32-P4 harness: the shared node runtime driven by FreeRTOS tasks, with a package stored in flash.
// Audio I/O is synthetic in the emulator (no I2S peripheral there) and the audio shield over I2S on the board
// (CONFIG_JAMZERO_REAL_I2S); everything else is the code the simulator runs.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "jamzero/config/authoring.hpp"
#include "jamzero/cost_model.hpp"
#include "jamzero/device/audio_shield.hpp"
#include "jamzero/device/i2s_audio_device.hpp"
#include "jamzero/network/aoo_runtime.hpp"
#include "jamzero/network/aoo_session.hpp"
#include "jamzero/network/udp_socket.hpp"
#include "jamzero/node/node_controller.hpp"
#include "jamzero/node/node_host.hpp"
#include "jamzero/player/mp3_stream.hpp"
#include "jamzero/player/resampler.hpp"
#include "esp_clk_tree.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "jamzero/fast_memory.hpp"
#include "esp_commands.hpp"
#include "esp_control.hpp"
#include "esp_display.hpp"
#include "esp_ui.hpp"
#include "esp_platform.hpp"
#include "esp_raw_udp.hpp"
#include "jamzero/network/profiling.hpp"
#include "esp_shield.hpp"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "resample_pie.hpp"
#include "jamzero/control/json.hpp"
#include "fir_amp_stage_p4.hpp"
#include "wavenet_int16_pie.hpp"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_update.hpp"
#include "esp_vfs_fat.h"
#include <dirent.h>
#include <sys/stat.h>
#if CONFIG_JAMZERO_SERVER_TEST
#include <netdb.h>
#include <thread>
#include "aoo.h"
#include "aoo_client.hpp"
#include "aoo_events.h"
#endif
#include "esp_pthread.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

using namespace jamzero;
using domain::Command;
using domain::CommandStatus;
using domain::DeviceMode;

namespace {

// AoO's allocator: PSRAM for everything (the network task reads it through the L2 cache; internal RAM stays for stacks,
// FreeRTOS objects and the drivers)
void* aooPsramAlloc(void* ptr, size_t oldSize, size_t newSize) {
    if (newSize == 0) {
        if (ptr && oldSize) heap_caps_free(ptr);
        return nullptr;
    }
    if (oldSize == 0) return heap_caps_malloc(newSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return heap_caps_realloc(ptr, newSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 64;
constexpr int kAudioCore = 1;
constexpr int kControlCore = 0;
constexpr UBaseType_t kAudioPriority = configMAX_PRIORITIES - 1;
constexpr UBaseType_t kNetworkPriority = 10;
constexpr UBaseType_t kControlPriority = 5;
// Above the control task (imports and model loads must not starve the decoder), below the network task
constexpr UBaseType_t kPlayerPriority = 8;
constexpr uint32_t kPlayerPeriodMs = 5;
// Recording writer: below the decoder, so a slow or failing card delays the recording (its ring holds 2.7 s), not the track
constexpr UBaseType_t kRecorderPriority = 6;
constexpr uint32_t kRecorderPeriodMs = 20;
// minimp3 keeps about 14 KiB of scratch on the stack; the measured use is printed after the player phase
constexpr uint32_t kPlayerStackBytes = 24576;

// Cycles spent in processAudioBlock, bounded storage so the audio task never allocates
class BlockStats {
public:
    static constexpr size_t kCapacity = 4096;

    void reset() {
        count_ = 0;
        stored_ = 0;
        max_ = 0;
        sum_ = 0;
        over_ = 0;
    }
    void add(uint32_t cycles, uint32_t budget) noexcept {
        ++count_;
        sum_ += cycles;
        max_ = std::max(max_, cycles);
        if (cycles > budget) ++over_;
        if (stored_ < kCapacity) samples_[stored_++] = cycles;
    }
    uint64_t count() const { return count_; }
    uint64_t over() const { return over_; }
    uint32_t max() const { return max_; }
    double mean() const { return count_ ? static_cast<double>(sum_) / static_cast<double>(count_) : 0.0; }
    // Nearest-rank percentile over the stored samples
    uint32_t percentile(double p) const {
        if (stored_ == 0) return 0;
        std::vector<uint32_t> copy(samples_, samples_ + stored_);
        std::sort(copy.begin(), copy.end());
        return copy[std::min(stored_ - 1, static_cast<size_t>(p * static_cast<double>(stored_)))];
    }

private:
    uint32_t samples_[kCapacity];
    size_t stored_ = 0;
    uint64_t count_ = 0;
    uint64_t sum_ = 0;
    uint64_t over_ = 0;
    uint32_t max_ = 0;
};

// Two-board test input: a tone, or for the latency phase clicks on a grid of this board's clock (one 1 kHz period every
// kClickGridUs, starting at multiples of it), so the receiver knows when each click left without being told
constexpr int64_t kClickGridUs = 200000;
class PairInput final : public IAudioInput {
public:
    explicit PairInput(float hz) : step_(2.0f * 3.14159265f * hz / static_cast<float>(kRate)) {}
    uint32_t channelCount() const noexcept override { return 1; }
    void setClicks(bool on) noexcept { clicks_.store(on, std::memory_order_relaxed); }
    // A sample is "captured" at the time the audio task reads its block plus its offset (no codec yet)
    void read(AudioBlock& out) noexcept override {
        const bool clicks = clicks_.load(std::memory_order_relaxed);
        const int64_t t0 = esp_timer_get_time();
        for (uint32_t i = 0; i < out.frames; ++i) {
            float v;
            if (clicks) {
                const int64_t inGrid = (t0 + static_cast<int64_t>(i) * 1000000 / kRate) % kClickGridUs;
                v = inGrid < 1000 ? 0.5f * std::sin(6.28318531f * static_cast<float>(inGrid) * 1e-3f) : 0.0f;
            } else {
                v = 0.3f * std::sin(phase_);
                phase_ += step_;
                if (phase_ > 6.28318531f) phase_ -= 6.28318531f;
            }
            for (uint32_t c = 0; c < out.channelCount; ++c) out.channels[c][i] = v;
        }
    }

private:
    std::atomic<bool> clicks_{false};
    float phase_ = 0.0f;
    float step_;
};

// NTP-style exchange between the two boards: t1 sent (ours), t2 answered (theirs), t3 received (ours)
struct PingSample {
    int64_t t1, t2, t3;
};

struct App {
    esp::EspClock clock;
#if CONFIG_JAMZERO_RAW_UDP
    esp::RawUdp transport;  // opened once the Ethernet interface has an address (lwIP's raw API)
#else
    network::UdpSocket transport;  // opened once the Ethernet interface has an address
#endif
    // A different tone per board in the two-board test, so each one can tell the other's stream from its own
#if CONFIG_JAMZERO_PAIR_ROLE
    PairInput input{CONFIG_JAMZERO_PAIR_ROLE == 2 ? 330.0f : 220.0f};
#else
    esp::SineInput input{1, 220.0f, 0.3f, kRate};
#endif
    IAudioInput* audioIn = &input;  // the I2S device on the board
    esp::MeterOutput output{2};

    // Audio shield: the codec is controlled over I2C in both builds, the I2S port only exists on the board
    esp::EspI2cBus i2c;
    esp::EspBoardPins pins;
    esp::EspDelay delay;
    esp::EspI2sPort i2sPort{kRate, kBlock};
    std::unique_ptr<device::I2sAudioDevice> i2sDevice;
    std::unique_ptr<esp::MeterInput> inputMeter;  // between the I2S input and the node (live audio)
    std::atomic<uint32_t> liveMaxCycles{0};       // live audio: slowest block and blocks over budget since the last status line
    std::atomic<uint32_t> liveOver{0};
    std::atomic<uint32_t> liveOverUi{0};    // of those, blocks that ended while the screen was drawing
    std::atomic<uint32_t> liveBlocksUi{0};  // every block that ended while the screen was drawing
    std::atomic<uint64_t> liveSum{0};
    std::atomic<uint32_t> liveBlocks{0};
    std::atomic<float> liveLoad{-1.0f};  // live audio: processing per block over the budget, smoothed over about 0.5 s
    std::unique_ptr<device::AudioShield> shield;
    esp::DisplayInfo display;  // empty when no panel answered
    node::NodeHost host{output, kBlock};
    std::unique_ptr<node::NodeController> controller;

    uint32_t budgetCycles = 0;  // one block at the real clock
    TaskHandle_t audioTask = nullptr;
    TaskHandle_t netWakeTask = nullptr;  // relays the audio task's wake to the network task
    std::atomic<bool> netWakeQueued{false};  // a wake datagram waits in the socket (at most one)
    std::atomic<uint32_t> netWakes{0};
    // Network task's work since the last status: passes of its loop, pumps, and the time in networkPump and networkSend (us)
    std::atomic<uint32_t> netPasses{0}, netPumps{0}, netPumpUs{0}, netSendUs{0}, netDatagrams{0};       // wakes asked by the audio task (the network task compares it with those it served)
    std::atomic<uint32_t> netPauseMaxUs{0};  // longest time between two passes of the network task since the last status
    TaskHandle_t playerTask = nullptr;
    SemaphoreHandle_t burstDone = nullptr;
    esp_timer_handle_t pacer = nullptr;

    // Shared with the audio task
    std::atomic<uint32_t> burstBlocks{0};
    std::atomic<uint64_t> pacedBlock{0};
    std::atomic<uint64_t> pacedStartUs{0};
    std::atomic<uint64_t> lateBlocks{0};
    std::atomic<bool> pacing{false};
    BlockStats stats;  // written by the audio task only while a phase is running
    // Paced blocks over budget: when (esp_timer us) and how long, first kMaxOver kept (audio task writes, control task reads after)
    static constexpr uint32_t kMaxOver = 16;
    int64_t overAtUs[kMaxOver] = {};
    uint32_t overCycles[kMaxOver] = {};
    std::atomic<uint32_t> overCount{0};
    // Paced statistics without stopping the audio (a pause is a real gap for the other board): the control task asks for a
    // reset, or freezes them while it prints; the audio task applies both
    std::atomic<bool> statsResetRequest{false};
    std::atomic<bool> statsFrozen{false};

    // Written by the player task, reset by the control task between phases
    std::atomic<uint32_t> playerMaxCycles{0};  // slowest servicePlayer() call
    std::atomic<uint32_t> recorderMaxUs{0};
    std::shared_ptr<esp::PosixFileSource> media;  // the microSD card's JamZero folder, when mounted    // slowest card write of the recorder task since the last status line
    std::atomic<uint32_t> playerCalls{0};
    std::atomic<uint32_t> playerLate{0};  // wake-ups more than one period behind their time

    // Source endpoints seen by the network task, with their datagram counts (the network task writes, the control task reads at the end)
    static constexpr size_t kMaxSources = 16;
    network::Endpoint sources[kMaxSources];
    std::atomic<uint32_t> sourceDatagrams[kMaxSources] = {};
    std::atomic<uint32_t> sourceCount{0};
    uint32_t switchPeak = 0;
    // Two-board clock pings (network task writes; the control task reads the samples below pingCount)
    static constexpr uint32_t kMaxPings = 2048;
    PingSample pings[kMaxPings] = {};
    std::atomic<uint32_t> pingCount{0};
    network::Endpoint pingPeer;
    bool pingPeerKnown = false;
    int64_t nextPingUs = 0;  // worst block among the first kSwitchWindow blocks of a burst (preset crossfade runs there)
};

App* app = nullptr;

// Blocks at the start of a burst that are excluded from the steady-state stats (preset crossfade)
constexpr uint32_t kSwitchWindow = 16;

void printStats(const char* label, const BlockStats& s, uint32_t budget) {
    std::printf("  %-28s blocks=%-5u mean=%7.0f p50=%7u p99=%7u max=%7u cycles  (%.1f%% of budget at p99, over budget: %u)\n", label,
                static_cast<unsigned>(s.count()), s.mean(), static_cast<unsigned>(s.percentile(0.50)),
                static_cast<unsigned>(s.percentile(0.99)), static_cast<unsigned>(s.max()),
                100.0 * static_cast<double>(s.percentile(0.99)) / static_cast<double>(budget), static_cast<unsigned>(s.over()));
}

// Audio task: the equivalent of the I2S DMA callback. Paced by a timer, or free-running for a burst benchmark
void audioTaskMain(void*) {
    App& a = *app;
#if CONFIG_JAMZERO_REAL_I2S
    // On the board the I2S DMA paces the loop: reading a block waits for it. Starts once the node is active.
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    float load = -1.0f;
    for (;;) {
        const uint32_t t0 = esp_cpu_get_cycle_count();
        a.host.processAudioBlock();
        const uint32_t total = esp_cpu_get_cycle_count() - t0;
        // The DMA paces the loop: the waits in the I2S read and write are not processing
        const uint32_t waits = a.inputMeter->lastReadCycles() + a.output.lastWriteCycles();
        const uint32_t cycles = total > waits ? total - waits : 0;
        if (cycles > a.liveMaxCycles.load(std::memory_order_relaxed)) a.liveMaxCycles.store(cycles, std::memory_order_relaxed);
        a.liveSum.fetch_add(cycles, std::memory_order_relaxed);
        a.liveBlocks.fetch_add(1, std::memory_order_relaxed);
        const bool drawing = esp::uiDrawing();
        if (drawing) a.liveBlocksUi.fetch_add(1, std::memory_order_relaxed);
        if (cycles > a.budgetCycles) {
            a.liveOver.fetch_add(1, std::memory_order_relaxed);
            if (drawing) a.liveOverUi.fetch_add(1, std::memory_order_relaxed);
        }
        load = load < 0.0f ? static_cast<float>(cycles) / static_cast<float>(a.budgetCycles)
                           : load + (static_cast<float>(cycles) / static_cast<float>(a.budgetCycles) - load) * (1.0f / 375.0f);
        a.liveLoad.store(load, std::memory_order_relaxed);
    }
#endif
    for (;;) {
        const uint32_t pending = ulTaskNotifyTake(pdFALSE, portMAX_DELAY);

        const uint32_t burst = a.burstBlocks.exchange(0);
        if (burst > 0) {
            for (uint32_t i = 0; i < burst; ++i) {
                const uint32_t t0 = esp_cpu_get_cycle_count();
                a.host.processAudioBlock();
                const uint32_t cycles = esp_cpu_get_cycle_count() - t0;
                if (i < kSwitchWindow) a.switchPeak = std::max(a.switchPeak, cycles);
                else a.stats.add(cycles, a.budgetCycles);
            }
            ulTaskNotifyTake(pdTRUE, 0);  // blocks that became due meanwhile belong to nobody
            xSemaphoreGive(a.burstDone);
            continue;
        }
        if (pending > 1 && a.pacing.load()) a.lateBlocks.fetch_add(1);  // woke up with a backlog: a deadline was missed
        const uint32_t t0 = esp_cpu_get_cycle_count();
        a.host.processAudioBlock();
        if (a.pacing.load() && !a.statsFrozen.load(std::memory_order_acquire)) {
            const uint32_t cycles = esp_cpu_get_cycle_count() - t0;
            if (a.statsResetRequest.exchange(false, std::memory_order_acq_rel)) {
                a.stats.reset();
                a.overCount.store(0, std::memory_order_relaxed);
            }
            a.stats.add(cycles, a.budgetCycles);
            const uint32_t n = a.overCount.load(std::memory_order_relaxed);
            if (cycles > a.budgetCycles && n < App::kMaxOver) {
                a.overAtUs[n] = esp_timer_get_time();
                a.overCycles[n] = cycles;
                a.overCount.store(n + 1, std::memory_order_release);
            }
        }
    }
}

// One-shot timer chain: block n is due at start + n * 64 / 48000 s, no drift from rounding
void pacerCallback(void*) {
    App& a = *app;
    if (!a.pacing.load()) return;
    xTaskNotifyGive(a.audioTask);
    const uint64_t next = a.pacedBlock.fetch_add(1) + 1;
    const uint64_t dueUs = a.pacedStartUs.load() + next * kBlock * 1000000ull / kRate;
    const uint64_t now = static_cast<uint64_t>(esp_timer_get_time());
    esp_timer_start_once(a.pacer, dueUs > now ? dueUs - now : 1);
}

// Counts datagrams per source endpoint (bounded; extra sources are ignored)
void noteSource(App& a, const network::Endpoint& from) {
    const uint32_t count = a.sourceCount.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < count; ++i) {
        if (a.sources[i] == from) {
            a.sourceDatagrams[i].fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    if (count < App::kMaxSources) {
        a.sources[count] = from;
        a.sourceDatagrams[count].store(1, std::memory_order_relaxed);
        a.sourceCount.store(count + 1, std::memory_order_release);
    }
}

#if CONFIG_JAMZERO_PAIR_ROLE
// Ping datagram: "JZPNG" | type (0 ping, 1 pong) | t1 | t2 (int64 little endian, esp_timer microseconds)
void sendPing(App& a, uint8_t type, int64_t t1, int64_t t2, const network::Endpoint& to) {
    uint8_t p[6 + 16];
    std::memcpy(p, "JZPNG", 5);
    p[5] = type;
    std::memcpy(p + 6, &t1, 8);
    std::memcpy(p + 14, &t2, 8);
    a.transport.sendPacket(p, sizeof(p), to);
}

void handlePing(App& a, const uint8_t* p, uint32_t n, const network::Endpoint& from) {
    if (n != 6 + 16) return;
    int64_t t1, t2;
    std::memcpy(&t1, p + 6, 8);
    std::memcpy(&t2, p + 14, 8);
    const int64_t now = esp_timer_get_time();
    if (p[5] == 0) {
        sendPing(a, 1, t1, now, from);  // answer at once with our time
    } else if (p[5] == 1) {
        const uint32_t k = a.pingCount.load(std::memory_order_relaxed);
        if (k < App::kMaxPings) {
            a.pings[k] = PingSample{t1, t2, now};
            a.pingCount.store(k + 1, std::memory_order_release);
        }
    }
}
#endif

// Audio task, twice per block (UdpSocket::wake): a task notification, which never waits (a send goes through lwIP's locks)
void wakeNetwork(void* context) {
    xTaskNotifyGive(static_cast<TaskHandle_t>(context));
}

// Raw UDP: the audio task's wake counted, then the network task notified by the transport itself
void countWake(void*) { app->netWakes.fetch_add(1, std::memory_order_release); }

// Relays the audio task's wake to the network task: one byte to the node's own socket through the loopback interface, so the
// network task's wait for a datagram ends. A select() over the socket and an eventfd did not sleep with a 1 ms timeout: the
// network task then took all of core 0
constexpr uint8_t kWakeByte = 0x57;
bool isWake(const uint8_t* p, uint32_t n, const network::Endpoint& from) {
    return n == 1 && p[0] == kWakeByte && from.ipv4 == 0x7F000001u;
}
void netWakeTaskMain(void*) {
    App& a = *app;
    int fd = -1;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        a.netWakes.fetch_add(1, std::memory_order_release);  // seen by a network task busy draining, before the datagram
        const uint16_t port = a.transport.port();
        if (!a.transport.isOpen() || port == 0) continue;
        if (fd < 0) fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);  // once the stack is up
        if (fd < 0 || a.netWakeQueued.exchange(true, std::memory_order_acq_rel)) continue;
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = htonl(0x7F000001u);
        to.sin_port = htons(port);
        if (::sendto(fd, &kWakeByte, 1, MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&to), sizeof(to)) != 1) {
            a.netWakeQueued.store(false, std::memory_order_release);
        }
    }
}

// The network task's NTP time: esp_timer from an arbitrary epoch, in integers (double arithmetic is a library call here)
uint64_t netNtpNow() {
    return network::AooSession::ntpFromMicros(3900000000ULL * 1000000ULL + static_cast<uint64_t>(esp_timer_get_time()));
}

// Network task: receives datagrams, then pumps and sends the AoO session, as in the simulator. It runs when a datagram
// arrives, when the audio task took its received blocks (the next ones are made while it processes) or queued its blocks
// to send, and at least every millisecond.
void networkTaskMain(void*) {
    App& a = *app;
    uint8_t packet[1536];
    TickType_t last = xTaskGetTickCount();
    int64_t lastPassUs = esp_timer_get_time();
    int64_t lastPumpUs = 0;
    uint32_t wakesServed = 0;
    // A wake asked since the last pump: make the received blocks before anything else
    const auto wakePending = [&] {
        const uint32_t w = a.netWakes.load(std::memory_order_acquire);
        if (w == wakesServed) return false;
        wakesServed = w;
        return true;
    };
    for (;;) {
        // A pass at least every millisecond while the socket is open: a longer pause means the task could not run
        const int64_t passUs = esp_timer_get_time();
        const uint32_t pause = static_cast<uint32_t>(passUs - lastPassUs);
        lastPassUs = passUs;
        if (pause > a.netPauseMaxUs.load(std::memory_order_relaxed)) a.netPauseMaxUs.store(pause, std::memory_order_relaxed);
        bool woke = false;
        a.netPasses.fetch_add(1, std::memory_order_relaxed);
        if (a.transport.isOpen()) {
            // The wait for a datagram (or the audio task's wake) is the loop's pacing; whatever else already arrived is drained
            network::Endpoint from;
            uint32_t n = a.transport.receive(packet, sizeof(packet), from, 1);
            for (int drained = 0; n > 0 && drained < 16; ++drained) {
                if (isWake(packet, n, from)) {
                    a.netWakeQueued.store(false, std::memory_order_release);
                    if (wakePending()) {
                        woke = true;
                        break;
                    }
                    n = a.transport.receive(packet, sizeof(packet), from, 0);
                    continue;
                }
                noteSource(a, from);
#if CONFIG_JAMZERO_PAIR_ROLE
                if (n >= 6 && std::memcmp(packet, "JZPNG", 5) == 0) {
                    handlePing(a, packet, n, from);
                    n = a.transport.receive(packet, sizeof(packet), from, 0);
                    continue;
                }
                // The other board is whoever sends AoO data (not an announce)
                if (!a.pingPeerKnown && !(n >= 2 && packet[0] == 'J' && packet[1] == 'Z')) {
                    a.pingPeer = from;
                    a.pingPeerKnown = true;
                }
#endif
                a.netDatagrams.fetch_add(1, std::memory_order_relaxed);
                a.host.onPacket(packet, n, from,
                                netNtpNow());
                // The audio task waits for its next received block: make it now, whatever else waits in the socket (its
                // wake datagram included) goes to the next pass. In an encrypted room each datagram costs about 60 us to
                // open: draining them first made a block late about 15 times a second on one of two boards
                if (wakePending()) {
                    woke = true;
                    break;
                }
                n = a.transport.receive(packet, sizeof(packet), from, 0);
            }
        } else {
            vTaskDelayUntil(&last, 2);
        }
#if CONFIG_JAMZERO_PAIR_ROLE
        if (a.pingPeerKnown && esp_timer_get_time() >= a.nextPingUs) {
            a.nextPingUs = esp_timer_get_time() + 50000;
            sendPing(a, 0, esp_timer_get_time(), 0, a.pingPeer);
        }
#endif
        if (!woke && wakePending()) woke = true;  // asked while the last datagram was handled
        // A pass that only handed packets to AoO has nothing to make or send: the pump runs on a wake from the audio task (its
        // blocks), else every millisecond (with it on every packet the task took 57% of core 0 and starved its idle task)
        if (!woke && esp_timer_get_time() - lastPumpUs < 1000) continue;
        lastPumpUs = esp_timer_get_time();
        const int64_t t0 = esp_timer_get_time();
        a.host.networkPump(netNtpNow());
        const int64_t t1 = esp_timer_get_time();
        a.host.networkSend();
        a.netPumps.fetch_add(1, std::memory_order_relaxed);
        a.netPumpUs.fetch_add(static_cast<uint32_t>(t1 - t0), std::memory_order_relaxed);
        a.netSendUs.fetch_add(static_cast<uint32_t>(esp_timer_get_time() - t1), std::memory_order_relaxed);
    }
}

// Brings up the audio shield: I2C, the LINE_MODE pin, the I2S clocks (board only), then the ES8388 sequence and a register read-back
bool shieldPhase() {
    App& a = *app;
    std::string error;
    if (!a.i2c.init(&error) || !a.pins.init()) {
        std::printf("  shield: I2C/GPIO init failed %s\n", error.c_str());
        return false;
    }
#if CONFIG_JAMZERO_REAL_I2S
    // The codec is an I2S slave: the clocks have to run before it is configured
    if (!a.i2sPort.start()) {
        std::printf("  shield: I2S start failed\n");
        return false;
    }
    a.i2sDevice = std::make_unique<device::I2sAudioDevice>(a.i2sPort, kBlock);
    a.inputMeter = std::make_unique<esp::MeterInput>(a.i2sDevice->input());
    a.audioIn = a.inputMeter.get();
    a.output.setDownstream(&a.i2sDevice->output());
    std::printf("  I2S: master, 48 kHz, 32-bit slots, MCLK 256 x fs on GPIO%d\n", esp::ShieldPins::kMclk);
#else
    std::printf("  I2S: not emulated, synthetic audio stays in use (build with CONFIG_JAMZERO_REAL_I2S on the board)\n");
#endif
    a.shield = std::make_unique<device::AudioShield>(a.i2c, a.pins, a.delay);
    device::AudioShieldConfig config;
    // Line (attenuated) until a mode is active: the safe state, and the hardware's own at boot; onModeActive sets the mode's input
    config.inputMode = device::InputMode::Line;
    const int64_t t0 = esp_timer_get_time();
    const bool ok = a.shield->begin(config);
    std::printf("  ES8388 at 0x%02x: %s after %.0f ms (registers read back, input %s)\n", device::es8388::kAddress,
                ok ? "started" : "NOT STARTED", static_cast<double>(esp_timer_get_time() - t0) / 1000.0,
                a.shield->inputMode() == device::InputMode::Instrument ? "instrument" : "line");
#if CONFIG_JAMZERO_REAL_I2S
    // The DSI panel shares the shield's I2C bus; without one the node runs headless
    std::string displayError;
    const bool shown = esp::startDisplay(a.i2c, a.display, &displayError);
    std::printf("  I2C devices:");
    for (uint8_t d : a.display.i2cDevices) std::printf(" 0x%02x", d);
    std::printf("\n");
    if (shown) {
        std::printf("  display: %ux%u DSI panel on\n", static_cast<unsigned>(a.display.width), static_cast<unsigned>(a.display.height));
    } else {
        std::printf("  display: %s\n", displayError.c_str());
    }
#endif
    return ok;
}

// Known instruction mixes timed with the cycle counter: shows what one "cycle" means on this target (emulator or silicon)
__attribute__((noinline)) void calibration() {
    constexpr int kIterations = 200000;
    volatile uint32_t isink = 0;
    volatile float fsink = 0.0f;

    uint32_t t0 = esp_cpu_get_cycle_count();
    uint32_t acc = 1;
    for (int i = 0; i < kIterations; ++i) acc = acc * 1664525u + 1013904223u;
    uint32_t t1 = esp_cpu_get_cycle_count();
    isink = acc;
    std::printf("  integer multiply-add chain   %6.2f cycles/iteration\n", static_cast<double>(t1 - t0) / kIterations);

    float f = 0.5f;
    t0 = esp_cpu_get_cycle_count();
    for (int i = 0; i < kIterations; ++i) f = f * 0.99999f + 0.00001f;
    t1 = esp_cpu_get_cycle_count();
    fsink = f;
    std::printf("  float multiply-add chain     %6.2f cycles/iteration\n", static_cast<double>(t1 - t0) / kIterations);

    float a[64], b[64];
    for (int i = 0; i < 64; ++i) {
        a[i] = 0.01f * static_cast<float>(i);
        b[i] = 1.0f - 0.01f * static_cast<float>(i);
    }
    float dot = 0.0f;
    t0 = esp_cpu_get_cycle_count();
    for (int rep = 0; rep < kIterations / 64; ++rep) {
        for (int i = 0; i < 64; ++i) dot += a[i] * b[i];
        a[rep & 63] += dot * 1e-9f;
    }
    t1 = esp_cpu_get_cycle_count();
    fsink = dot;
    std::printf("  float dot product (64)       %6.2f cycles/MAC\n", static_cast<double>(t1 - t0) / (kIterations / 64 * 64));

    t0 = esp_cpu_get_cycle_count();
    float s = 0.0f;
    for (int i = 0; i < kIterations / 20; ++i) s += sinf(0.001f * static_cast<float>(i));
    t1 = esp_cpu_get_cycle_count();
    fsink = s;
    std::printf("  sinf                         %6.2f cycles/call\n", static_cast<double>(t1 - t0) / (kIterations / 20));
    (void)isink;
    (void)fsink;
}

void runBurst(uint32_t blocks, const char* label) {
    App& a = *app;
    a.stats.reset();
    a.switchPeak = 0;
    a.burstBlocks.store(blocks);
    xTaskNotifyGive(a.audioTask);
    xSemaphoreTake(a.burstDone, portMAX_DELAY);
    printStats(label, a.stats, a.budgetCycles);
    std::printf("  %-28s worst of the first %u blocks (switch window) = %u cycles (%.1f%% of budget)\n", "", static_cast<unsigned>(kSwitchWindow),
                static_cast<unsigned>(a.switchPeak), 100.0 * static_cast<double>(a.switchPeak) / static_cast<double>(a.budgetCycles));
}

void startPacing() {
    App& a = *app;
    a.stats.reset();
    a.lateBlocks.store(0);
    a.pacedBlock.store(0);
    a.pacedStartUs.store(static_cast<uint64_t>(esp_timer_get_time()));
    a.pacing.store(true);
    esp_timer_start_once(a.pacer, kBlock * 1000000ull / kRate);
}

void stopPacing() {
    app->pacing.store(false);
    esp_timer_stop(app->pacer);
    vTaskDelay(pdMS_TO_TICKS(10));
}

const char* status(CommandStatus s) { return domain::commandStatusName(s); }

bool command(const char* what, const Command& c, CommandStatus expected = CommandStatus::Ok) {
    const CommandStatus s = app->controller->submit(c);
    const bool ok = s == expected;
    std::printf("  %-26s -> %s%s\n", what, status(s), ok ? "" : "   <-- UNEXPECTED");
    return ok;
}

// Dotted quad of a host-order IPv4 address
std::string ipText(uint32_t ip) {
    char text[16];
    std::snprintf(text, sizeof(text), "%u.%u.%u.%u", static_cast<unsigned>(ip >> 24), static_cast<unsigned>((ip >> 16) & 0xFF),
                  static_cast<unsigned>((ip >> 8) & 0xFF), static_cast<unsigned>(ip & 0xFF));
    return text;
}

// Guitar mode in a room of three remote peers, with real UDP datagrams crossing the emulated EMAC to processes on the host
bool networkPhase() {
    App& a = *app;
    constexpr uint16_t kLocalPort = 9000;
    constexpr uint32_t kExpectedPeers = 3;
    constexpr uint32_t kSeconds = 12;

    esp::EthernetInfo eth;
    const int64_t t0 = esp_timer_get_time();
    const bool up = esp::startEthernet(20000, eth);
    std::printf("  ethernet: link %s, address %s (gateway %s) after %.0f ms, mac %02x:%02x:%02x:%02x:%02x:%02x\n",
                eth.linkUp ? "up" : "down", eth.hasAddress ? ipText(eth.ipv4).c_str() : "none", ipText(eth.gateway).c_str(),
                static_cast<double>(esp_timer_get_time() - t0) / 1000.0, eth.mac[0], eth.mac[1], eth.mac[2], eth.mac[3], eth.mac[4],
                eth.mac[5]);
    if (!up) return false;

    std::string error;
    if (!a.transport.open(kLocalPort, &error)) {
        std::printf("  udp socket: %s\n", error.c_str());
        return false;
    }
    std::printf("  udp socket bound on port %u\n", static_cast<unsigned>(a.transport.port()));

    bool pass = command("select_room net", Command::selectRoom(0));
    pass &= command("change_mode guitar", Command::changeMode(DeviceMode::Guitar));
    a.output.resetPeak();
    startPacing();
    uint32_t bestStreams = 0;
    for (uint32_t second = 1; second <= kSeconds; ++second) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        const auto s = a.host.current()->node->session().stats();
        bestStreams = std::max(bestStreams, s.activeStreams);
        std::printf("  t=%2us  udp sent %6u received %6u | aoo peers %u streams %u, jitter fill %.2f, dropped %u, underruns %u\n", static_cast<unsigned>(second),
                    static_cast<unsigned>(a.transport.sent()), static_cast<unsigned>(a.transport.received()), static_cast<unsigned>(s.activePeers),
                    static_cast<unsigned>(s.activeStreams), s.jitterBufferFill, static_cast<unsigned>(s.blocksDropped), static_cast<unsigned>(s.bufferUnderruns));
    }
    stopPacing();

    const auto s = a.host.current()->node->session().stats();
    printStats("jam with 3 remote peers", a.stats, a.budgetCycles);
    std::printf("  datagrams: sent %u (%u refused by the stack), received %u, malformed %u; late wake-ups %u\n",
                static_cast<unsigned>(a.transport.sent()), static_cast<unsigned>(a.transport.dropped()),
                static_cast<unsigned>(a.transport.received()), static_cast<unsigned>(s.malformedPackets),
                static_cast<unsigned>(a.lateBlocks.load()));
    std::printf("  aoo: %u peers, %u streams (best %u), blocks dropped %u resent %u, underruns %u, rx queue underruns %u, output peak %.3f\n",
                static_cast<unsigned>(s.activePeers), static_cast<unsigned>(s.activeStreams), static_cast<unsigned>(bestStreams),
                static_cast<unsigned>(s.blocksDropped), static_cast<unsigned>(s.blocksResent),
                static_cast<unsigned>(s.bufferUnderruns), static_cast<unsigned>(s.rxQueueUnderruns), a.output.peak());
    const uint32_t sourceCount = a.sourceCount.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < sourceCount; ++i) {
        std::printf("  datagram source %s: %u datagrams\n", a.sources[i].toString().c_str(),
                    static_cast<unsigned>(a.sourceDatagrams[i].load()));
    }
    pass &= a.transport.received() > 1000 && bestStreams >= kExpectedPeers && a.stats.over() == 0 && s.malformedPackets == 0;
    return pass;
}

// Decoder service: its own task that keeps the track ring filled and publishes the player state every few milliseconds
void playerTaskMain(void*) {
    App& a = *app;
    const TickType_t period = std::max<TickType_t>(1, pdMS_TO_TICKS(kPlayerPeriodMs));
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        const uint32_t t0 = esp_cpu_get_cycle_count();
        a.controller->service();  // the track player's decoder and the tuner's analysis
        const uint32_t cycles = esp_cpu_get_cycle_count() - t0;
        if (cycles > a.playerMaxCycles.load(std::memory_order_relaxed)) a.playerMaxCycles.store(cycles, std::memory_order_relaxed);
        a.playerCalls.fetch_add(1, std::memory_order_relaxed);
        vTaskDelayUntil(&wake, period);
        if (xTaskGetTickCount() - wake > period) a.playerLate.fetch_add(1, std::memory_order_relaxed);
    }
}

// Recording writer: drains the recorder's ring to the card every 20 ms (the card's own waits happen here)
void recorderTaskMain(void*) {
    App& a = *app;
    for (;;) {
        const int64_t t0 = esp_timer_get_time();
        a.controller->serviceRecorder();
        const uint32_t us = static_cast<uint32_t>(esp_timer_get_time() - t0);
        if (us > a.recorderMaxUs.load(std::memory_order_relaxed)) a.recorderMaxUs.store(us, std::memory_order_relaxed);
        vTaskDelay(pdMS_TO_TICKS(kRecorderPeriodMs));
    }
}

// Nearest-rank percentile of cycle counts
uint32_t percentileOf(std::vector<uint32_t> values, double p) {
    if (values.empty()) return 0;
    std::sort(values.begin(), values.end());
    return values[std::min(values.size() - 1, static_cast<size_t>(p * static_cast<double>(values.size())))];
}

// Decode and resample cost of one MP3 file frame by frame, on the control core with the audio task idle
bool probeTrack(const char* path, uint32_t cpuHz) {
    esp::PosixFileSource source("/package");
    player::Mp3Stream stream;
    std::string error;
    if (!stream.open(source, path, &error)) {
        std::printf("  %s: %s\n", path, error.c_str());
        return false;
    }
    const player::Mp3Info& info = stream.info();
    player::Resampler resampler;
    if (!resampler.configure(info.sampleRate, kRate, info.channels, player::kMp3MaxFrameSamples)) return false;
    std::vector<int16_t> pcm(player::kMp3MaxFrameSamples * 2);
    std::vector<int16_t> out((resampler.maxOutFrames(player::kMp3MaxFrameSamples) + 40) * 2);
    std::vector<uint32_t> decode;
    std::vector<uint32_t> resample;
    uint64_t samples = 0;
    for (;;) {
        const uint32_t t0 = esp_cpu_get_cycle_count();
        const uint32_t n = stream.decode(pcm.data());
        const uint32_t t1 = esp_cpu_get_cycle_count();
        if (n == 0) break;
        resampler.process(pcm.data(), n, out.data());
        const uint32_t t2 = esp_cpu_get_cycle_count();
        decode.push_back(t1 - t0);
        resample.push_back(t2 - t1);
        samples += n;
    }
    uint64_t decodeSum = 0;
    uint64_t resampleSum = 0;
    for (uint32_t c : decode) decodeSum += c;
    for (uint32_t c : resample) resampleSum += c;
    const double frames = static_cast<double>(decode.size());
    // Real time: cycles available while the same audio plays
    const double realTimeCycles = static_cast<double>(samples) / info.sampleRate * cpuHz;
    std::printf("  %-22s %u Hz x%u, %u frames, %.2f s: decode mean %.0f p99 %u max %u | resample mean %.0f p99 %u cycles per MP3 frame\n", path,
                static_cast<unsigned>(info.sampleRate), static_cast<unsigned>(info.channels), static_cast<unsigned>(decode.size()),
                static_cast<double>(samples) / info.sampleRate, static_cast<double>(decodeSum) / frames, static_cast<unsigned>(percentileOf(decode, 0.99)),
                static_cast<unsigned>(percentileOf(decode, 1.0)), static_cast<double>(resampleSum) / frames,
                static_cast<unsigned>(percentileOf(resample, 0.99)));
    std::printf("  %-22s average load %.1f%% of one core (decode %.1f%%, resample %.1f%%), worst frame %.1f%% of its own duration\n", "",
                100.0 * static_cast<double>(decodeSum + resampleSum) / realTimeCycles, 100.0 * static_cast<double>(decodeSum) / realTimeCycles,
                100.0 * static_cast<double>(resampleSum) / realTimeCycles,
                100.0 * static_cast<double>(percentileOf(decode, 1.0) + percentileOf(resample, 1.0)) /
                    (static_cast<double>(info.sampleRate < 32000 ? 576 : 1152) / info.sampleRate * cpuHz));
    return !decode.empty();
}

// MP3 tracks from the card: cost of the decoder alone, then a track played through the node while the audio task is paced
bool playerPhase(uint32_t cpuHz) {
    App& a = *app;
    const auto tracks = a.host.current()->node->device().snapshot()->tracks;
    std::printf("  %u tracks on the card\n", static_cast<unsigned>(tracks.size()));
    bool pass = tracks.size() == 2;
    for (const auto& t : tracks) pass &= probeTrack(t.id.c_str(), cpuHz);
    if (!pass) return false;

    // The decoder runs in its own task (playerTaskMain); this task only issues commands and watches the state
    auto playerState = [&] { return a.host.current()->node->device().snapshot()->player; };
    a.playerMaxCycles.store(0);
    a.playerCalls.store(0);
    a.playerLate.store(0);
    // Started for this phase only: a task that wakes every 5 ms slows the emulator down a lot in the other phases
    xTaskCreatePinnedToCore(playerTaskMain, "player", kPlayerStackBytes, nullptr, kPlayerPriority, &a.playerTask, kControlCore);
    // Opening a track builds its resampling filter on the calling thread: that is the tap-to-sound delay before the audio fades in
    const uint32_t playStart = esp_cpu_get_cycle_count();
    pass &= command("play_track 1", Command::playTrack(1));
    const uint32_t playCycles = esp_cpu_get_cycle_count() - playStart;
    std::printf("  play_track took %u cycles (%.0f ms at %u MHz: open, parse, filter design for 44.1 -> 48 kHz)\n", static_cast<unsigned>(playCycles),
                1000.0 * playCycles / cpuHz, static_cast<unsigned>(cpuHz / 1000000));
    a.output.resetPeak();
    startPacing();
    const int64_t started = esp_timer_get_time();
    bool finished = false;
    bool jumped = false;
    uint32_t jumpedTo = 0;
    int64_t jumpAt = 0;
    while (esp_timer_get_time() - started < 20000000) {
        vTaskDelay(pdMS_TO_TICKS(20));
        const auto player = playerState();
        if (!jumped && player.positionMs >= 1000) {
            // Jump from the first second to the last second of the track (4.05 s)
            jumpAt = esp_timer_get_time();
            pass &= command("seek_track 3000 ms", Command::seekTrack(3000));
            jumped = true;
            jumpedTo = playerState().positionMs;
        }
        if (player.state == domain::PlaybackState::Finished) {
            finished = true;
            break;
        }
    }
    stopPacing();
    const auto player = playerState();
    printStats("paced, track playing", a.stats, a.budgetCycles);
    const double total = static_cast<double>(esp_timer_get_time() - started) / 1e6;
    std::printf("  track %s after %.2f s: position %u ms of %u ms, underruns %u, output peak %.3f\n", finished ? "finished" : "NOT finished", total,
                static_cast<unsigned>(player.positionMs), static_cast<unsigned>(player.durationMs), static_cast<unsigned>(player.underruns),
                a.output.peak());
    std::printf("  seek: bar moved to %u ms at once, the rest (%.2f s) played after the jump\n", static_cast<unsigned>(jumpedTo),
                static_cast<double>(esp_timer_get_time() - jumpAt) / 1e6);
    // Slowest service call (a seek reopens the stream and decodes two frames) and wake-ups that came late
    const uint32_t maxCycles = a.playerMaxCycles.load();
    std::printf("  player task: %u calls, slowest %u cycles (%.2f ms at %u MHz), %u late wake-ups, stack free %u bytes\n",
                static_cast<unsigned>(a.playerCalls.load()), static_cast<unsigned>(maxCycles), 1000.0 * maxCycles / cpuHz,
                static_cast<unsigned>(cpuHz / 1000000), static_cast<unsigned>(a.playerLate.load()),
                static_cast<unsigned>(uxTaskGetStackHighWaterMark(a.playerTask)));
    pass &= jumped && jumpedTo >= 3000 && finished && player.underruns == 0 && a.stats.over() == 0 && a.output.peak() > 0.05f;
    // Played in full this track takes 4 s; with the jump at 1 s it ends about 2 s sooner
    pass &= total < 3.4;
    pass &= command("stop_track", Command::stopTrack());
    const uint32_t stackFree = uxTaskGetStackHighWaterMark(a.playerTask);
    vTaskDelete(a.playerTask);
    a.playerTask = nullptr;
    std::printf("  player task stopped, it used %u of %u bytes of stack\n", static_cast<unsigned>(kPlayerStackBytes - stackFree),
                static_cast<unsigned>(kPlayerStackBytes));
    return pass;
}

#if CONFIG_JAMZERO_PAIR_ROLE
// Offset of the other board's clock (ours minus theirs, us) from the ping with the shortest round trip near `at`, and that round trip
bool clockOffset(const App& a, int64_t at, int64_t& offset, int64_t& rtt) {
    const uint32_t n = a.pingCount.load(std::memory_order_acquire);
    rtt = INT64_MAX;
    for (uint32_t i = 0; i < n; ++i) {
        const PingSample& p = a.pings[i];
        if (p.t3 < at - 1000000 || p.t3 > at + 1000000 || p.t3 - p.t1 >= rtt) continue;
        rtt = p.t3 - p.t1;
        offset = (p.t1 + p.t3) / 2 - p.t2;
    }
    return rtt != INT64_MAX;
}

// Prints min, median, p95 and max of microsecond values
void printSpread(const char* what, std::vector<int64_t> v) {
    if (v.empty()) {
        std::printf("  %-44s no value\n", what);
        return;
    }
    std::sort(v.begin(), v.end());
    std::printf("  %-44s n=%3u  min %6.2f  median %6.2f  p95 %6.2f  max %6.2f ms\n", what, static_cast<unsigned>(v.size()), v.front() / 1000.0,
                v[v.size() / 2] / 1000.0, v[std::min(v.size() - 1, v.size() * 95 / 100)] / 1000.0, v.back() / 1000.0);
}

// Latency: both boards send clicks on their clock's 200 ms grid; with our input muted, each click heard on our output is the
// other board's, converted to its clock with the ping offset; the distance to the grid is the latency from its input to our output.
// A last phase hears only our own clicks: the same measure without the network (processing and the timing points).
bool latencyPhase() {
    App& a = *app;
    std::printf("\n== Latency (clicks every %lld ms on each board's clock; times from the block read to the block write, no codec)\n",
                static_cast<long long>(kClickGridUs / 1000));
    a.input.setClicks(true);
    a.output.enableOnsets(0.05f, kRate / 20, kRate);
    vTaskDelay(pdMS_TO_TICKS(300));  // the end of the tone already on its way is not a click
    const uint32_t remoteFrom = a.output.onsetCount();
    vTaskDelay(pdMS_TO_TICKS(10000));
    const uint32_t remoteTo = a.output.onsetCount();
    bool pass = command("unmute own input", Command::setStreamMute(node::kLocalInputId, false));
    pass &= command("mute the other board", Command::setStreamMute(node::kFirstPeerInputId, true));
    vTaskDelay(pdMS_TO_TICKS(300));
    const uint32_t localFrom = a.output.onsetCount();
    vTaskDelay(pdMS_TO_TICKS(3000));
    const uint32_t localTo = a.output.onsetCount();

    std::vector<int64_t> remote, local, rtts;
    uint32_t noClock = 0;
    for (uint32_t i = remoteFrom; i < remoteTo; ++i) {
        int64_t offset = 0, rtt = 0;
        const int64_t t = a.output.onsetUs(i);
        if (!clockOffset(a, t, offset, rtt)) {
            ++noClock;
            continue;
        }
        const int64_t theirs = t - offset;
        remote.push_back(((theirs % kClickGridUs) + kClickGridUs) % kClickGridUs);
        rtts.push_back(rtt);
    }
    for (uint32_t i = localFrom; i < localTo; ++i) local.push_back(a.output.onsetUs(i) % kClickGridUs);
    printSpread("other board's input -> our output", remote);
    printSpread("our input -> our output (no network)", local);
    printSpread("ping round trip used for the clock offset", rtts);
    const auto ns = a.host.current()->node->session().stats();
    std::printf("  jitter buffer at the end: %.2f ms after %u changes, underruns %llu\n", ns.sinkLatencySeconds * 1000.0,
                static_cast<unsigned>(ns.latencyChanges), static_cast<unsigned long long>(ns.bufferUnderruns));
    std::printf("  pings answered: %u, clicks without a clock offset: %u\n", static_cast<unsigned>(a.pingCount.load()), static_cast<unsigned>(noClock));
    pass &= remote.size() >= 30 && noClock == 0;
    return pass;
}

// Two-board test: both join the room "lan", whose peer has an "auto" address; each board gets its address from DHCP or, on a
// direct cable, AutoIP (169.254.x.x), and they find each other through local-network announces. Guitar mode, statistics every second.
// Halfway both boards mute their own input, so the tone measured on the output is the other board's (220 Hz from A, 330 Hz from B).
bool pairPhase() {
    App& a = *app;
    constexpr int kRole = CONFIG_JAMZERO_PAIR_ROLE;
    constexpr uint16_t kPort = 9000;
    constexpr uint32_t kSeconds = 30;
    constexpr uint32_t kMuteAt = 15;
    const float otherHz = kRole == 1 ? 330.0f : 220.0f;
    std::printf("\n== Two-board test: board %c, the other board sends %.0f Hz\n", kRole == 1 ? 'A' : 'B', otherHz);

    esp::EthernetInfo eth;
    const int64_t t0 = esp_timer_get_time();
    const bool up = esp::startEthernet(60000, eth);
    std::printf("  ethernet: link %s, address %s after %.0f ms, mac %02x:%02x:%02x:%02x:%02x:%02x\n", eth.linkUp ? "up" : "down",
                eth.hasAddress ? ipText(eth.ipv4).c_str() : "none", static_cast<double>(esp_timer_get_time() - t0) / 1000.0, eth.mac[0],
                eth.mac[1], eth.mac[2], eth.mac[3], eth.mac[4], eth.mac[5]);
    if (!up) return false;
    std::string error;
    if (!a.transport.open(kPort, &error)) {
        std::printf("  udp socket: %s\n", error.c_str());
        return false;
    }

    const int64_t roomUs = esp_timer_get_time();
    bool pass = command("select_room lan", Command::selectRoom(1));
    const int64_t modeUs = esp_timer_get_time();
    pass &= command("change_mode guitar", Command::changeMode(DeviceMode::Guitar));
    // The stream from the other board starts once it has heard our announce (and we its): wait for it, at most 20 s
    startPacing();
    const int64_t findUs = esp_timer_get_time();
    while (a.host.current()->node->session().stats().activeStreams == 0 && esp_timer_get_time() - findUs < 20000000) vTaskDelay(pdMS_TO_TICKS(10));
    std::printf("  other board's stream active after %.0f ms\n", (esp_timer_get_time() - findUs) / 1000.0);
    a.statsResetRequest.store(true, std::memory_order_release);  // the blocks of the mode change are not counted
    vTaskDelay(pdMS_TO_TICKS(5));
    const int64_t startUs = esp_timer_get_time();
    int64_t muteUs = 0;
    uint64_t lastCrossings = a.output.crossings();
    uint64_t lastFrames = a.output.frames();
    float mutedHz[kSeconds] = {};
    uint32_t mutedCount = 0;
    uint32_t bestStreams = 0;
    for (uint32_t second = 1; second <= kSeconds; ++second) {
        if (second == kMuteAt + 1) {
            muteUs = esp_timer_get_time();
            pass &= command("mute own input", Command::setStreamMute(node::kLocalInputId, true));
        }
        a.output.resetPeak();
        vTaskDelay(pdMS_TO_TICKS(1000));
        const uint64_t crossings = a.output.crossings(), frames = a.output.frames();
        const float hz = frames > lastFrames ? static_cast<float>(crossings - lastCrossings) * kRate / static_cast<float>(frames - lastFrames) : 0.0f;
        lastCrossings = crossings;
        lastFrames = frames;
        // The boards do not start together: the last seconds may already miss the other board, which stops first
        if (second > kMuteAt + 1 && second + 2 <= kSeconds) mutedHz[mutedCount++] = hz;
        const auto s = a.host.current()->node->session().stats();
        bestStreams = std::max(bestStreams, s.activeStreams);
        std::printf("  t=%2us%s udp sent %6u recv %6u | streams %u, jitter buffer %.2f ms fill %.2f, dropped %u, resent %u, underruns %u, rx starved %u | out peak %.3f, %.0f Hz\n",
                    static_cast<unsigned>(second), second > kMuteAt ? "*" : " ", static_cast<unsigned>(a.transport.sent()),
                    static_cast<unsigned>(a.transport.received()), static_cast<unsigned>(s.activeStreams), s.sinkLatencySeconds * 1000.0, s.jitterBufferFill,
                    static_cast<unsigned>(s.blocksDropped), static_cast<unsigned>(s.blocksResent), static_cast<unsigned>(s.bufferUnderruns),
                    static_cast<unsigned>(s.rxQueueUnderruns), a.output.peak(), hz);
    }
    // Audio keeps running into the latency phase; only the statistics stop while printed
    a.statsFrozen.store(true, std::memory_order_release);
    vTaskDelay(pdMS_TO_TICKS(5));
    const auto s = a.host.current()->node->session().stats();
    printStats("jam with the other board", a.stats, a.budgetCycles);
    std::printf("  (* = own input muted: the output is the other board's stream)\n");
    std::printf("  times from the start of pacing: select_room %.1f ms, change_mode %.1f ms, mute %.1f ms\n", (roomUs - startUs) / 1000.0,
                (modeUs - startUs) / 1000.0, (muteUs - startUs) / 1000.0);
    const uint32_t overs = std::min(a.overCount.load(std::memory_order_acquire), App::kMaxOver);
    for (uint32_t i = 0; i < overs; ++i) {
        std::printf("  over budget: block at %.1f ms, %u cycles (%.0f%%)\n", (a.overAtUs[i] - startUs) / 1000.0, static_cast<unsigned>(a.overCycles[i]),
                    100.0 * a.overCycles[i] / a.budgetCycles);
    }
    std::printf("  aoo: streams best %u, packets sent %llu received %llu, blocks dropped %llu resent %llu, underruns %llu, malformed %llu, drift %.1f ppm, reported loss %.3f\n",
                static_cast<unsigned>(bestStreams), static_cast<unsigned long long>(s.packetsSent), static_cast<unsigned long long>(s.packetsReceived),
                static_cast<unsigned long long>(s.blocksDropped), static_cast<unsigned long long>(s.blocksResent),
                static_cast<unsigned long long>(s.bufferUnderruns), static_cast<unsigned long long>(s.malformedPackets), s.driftPpm, s.reportedPacketLoss);
    std::sort(mutedHz, mutedHz + mutedCount);
    const float heardHz = mutedCount ? mutedHz[mutedCount / 2] : 0.0f;
    const bool heard = std::fabs(heardHz - otherHz) < 0.05f * otherHz;
    std::printf("  heard %.0f Hz with own input muted (median of %u s, expected %.0f): %s\n", heardHz, static_cast<unsigned>(mutedCount), otherHz, heard ? "the other board's stream" : "NOT the other board");
    pass &= bestStreams >= 1 && heard && a.stats.over() == 0 && s.malformedPackets == 0;
    a.statsFrozen.store(false, std::memory_order_release);
    pass &= latencyPhase();
    stopPacing();
    return pass;
}
#endif

#if CONFIG_JAMZERO_SERVER_TEST
// Internet rooms test: DHCP, then AoO's client connects to the server, joins the test room and prints its events for a minute
const char* aooErr(AooError e) { return e == kAooOk ? "ok" : aoo_strerror(e); }

std::string addressText(const AooSockAddr& a) {
    char text[64] = "?";
    if (a.data && a.size >= sizeof(sockaddr_in) && static_cast<const sockaddr*>(a.data)->sa_family == AF_INET) {
        const auto* in = static_cast<const sockaddr_in*>(a.data);
        std::snprintf(text, sizeof(text), "%s:%u", ipText(ntohl(in->sin_addr.s_addr)).c_str(), static_cast<unsigned>(ntohs(in->sin_port)));
    }
    return text;
}

void onClientEvent(void*, const AooEvent* e, AooThreadLevel) {
    const int64_t ms = esp_timer_get_time() / 1000;
    switch (e->type) {
        case kAooEventPeerHandshake:
            std::printf("  [%lld ms] peer %s handshake started (%s)\n", static_cast<long long>(ms), e->peerHandshake.userName,
                        addressText(e->peerHandshake.address).c_str());
            break;
        case kAooEventPeerJoin:
            std::printf("  [%lld ms] PEER JOINED: %s, direct path at %s\n", static_cast<long long>(ms), e->peerJoin.userName,
                        addressText(e->peerJoin.address).c_str());
            break;
        case kAooEventPeerTimeout:
            std::printf("  [%lld ms] peer %s: handshake timed out (no direct path)\n", static_cast<long long>(ms), e->peerTimeout.userName);
            break;
        case kAooEventPeerLeave:
            std::printf("  [%lld ms] peer %s left\n", static_cast<long long>(ms), e->peerLeave.userName);
            break;
        case kAooEventDisconnect:
            std::printf("  [%lld ms] DISCONNECTED from the server: %s\n", static_cast<long long>(ms), e->disconnect.errorMessage);
            break;
        default:
            break;
    }
    std::fflush(stdout);
}

bool serverTestPhase() {
    std::printf("\n== Internet room test: server %s:%d, room %s\n", CONFIG_JAMZERO_SERVER_HOST, CONFIG_JAMZERO_SERVER_PORT, CONFIG_JAMZERO_SERVER_ROOM);
    esp::EthernetInfo eth;
    int64_t t0 = esp_timer_get_time();
    const bool up = esp::startEthernet(60000, eth);
    std::printf("  ethernet: link %s, address %s (gateway %s) after %.0f ms\n", eth.linkUp ? "up" : "down",
                eth.hasAddress ? ipText(eth.ipv4).c_str() : "none", ipText(eth.gateway).c_str(), (esp_timer_get_time() - t0) / 1000.0);
    if (!up) return false;
    // A 169.254 address (AutoIP) has no route to the Internet; DHCP keeps trying behind it and takes over when it gets a lease
    if ((eth.ipv4 >> 16) == 0xA9FE) {
        std::printf("  link-local address for now: waiting for a DHCP lease from the router (60 s at most)\n");
        std::fflush(stdout);
        for (int i = 0; i < 600 && (eth.ipv4 >> 16) == 0xA9FE; ++i) {
            vTaskDelay(pdMS_TO_TICKS(100));
            esp::refreshEthernetAddress(eth);
        }
        std::printf("  address %s (gateway %s) after %.0f ms\n", ipText(eth.ipv4).c_str(), ipText(eth.gateway).c_str(),
                    (esp_timer_get_time() - t0) / 1000.0);
        if ((eth.ipv4 >> 16) == 0xA9FE) {
            std::printf("  no DHCP lease: is this board plugged into the router (not into the other board)?\n");
            return false;
        }
    }

    t0 = esp_timer_get_time();
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* res = nullptr;
    const int gai = getaddrinfo(CONFIG_JAMZERO_SERVER_HOST, nullptr, &hints, &res);
    if (gai != 0 || res == nullptr) {
        std::printf("  DNS: cannot resolve %s (error %d)\n", CONFIG_JAMZERO_SERVER_HOST, gai);
        return false;
    }
    std::printf("  DNS: %s is %s (%.0f ms)\n", CONFIG_JAMZERO_SERVER_HOST,
                ipText(ntohl(reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr)).c_str(), (esp_timer_get_time() - t0) / 1000.0);
    freeaddrinfo(res);

    // AoO's threads put 4 KB packet buffers on their stacks; ESP-IDF's default std::thread stack is 3 KB. Core 0: never the audio core.
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.stack_size = 16384;
    cfg.prio = 6;
    cfg.pin_to_core = kControlCore;
    cfg.thread_name = "aoo";
    esp_pthread_set_cfg(&cfg);

    aoo_initialize(nullptr);
    AooClient::Ptr client = AooClient::create();
    if (!client) {
        std::printf("  AooClient::create failed\n");
        return false;
    }
    client->setEventHandler(onClientEvent, nullptr, kAooEventModeCallback);
    AooClientSettings settings;
    settings.portNumber = 0;
    const AooError setupErr = client->setup(settings);
    std::printf("  AoO client: UDP port %u, setup %s\n", static_cast<unsigned>(settings.portNumber), aooErr(setupErr));
    if (setupErr != kAooOk) return false;
    std::thread sendThread([&] { client->send(kAooInfinite); });
    std::thread receiveThread([&] { client->receive(kAooInfinite); });
    std::thread runThread([&] { client->run(kAooInfinite); });

    static std::atomic<int> connected{-1}, joined{-1};
    static char user[32];
    std::snprintf(user, sizeof(user), "p4-%02x%02x%02x", eth.mac[3], eth.mac[4], eth.mac[5]);
    static AooClient* self = nullptr;
    self = client.get();
    t0 = esp_timer_get_time();
    static int64_t connectStart = 0;
    connectStart = t0;
    AooClientConnect args;
    args.hostName = CONFIG_JAMZERO_SERVER_HOST;
    args.port = CONFIG_JAMZERO_SERVER_PORT;
    client->connect(args, [](void*, const AooRequest*, AooError result, const AooResponse* response) {
        std::printf("  connect: %s after %.0f ms", aooErr(result), (esp_timer_get_time() - connectStart) / 1000.0);
        if (result == kAooOk) std::printf(" (client id %d, server %s)", static_cast<int>(response->connect.clientId), response->connect.version);
        std::printf("\n");
        std::fflush(stdout);
        connected = result == kAooOk ? 1 : 0;
        if (result != kAooOk) return;
        AooClientJoinGroup join;
        join.groupName = CONFIG_JAMZERO_SERVER_ROOM;
        join.userName = user;
        self->joinGroup(join, [](void*, const AooRequest*, AooError r, const AooResponse* resp) {
            std::printf("  join room %s as %s: %s", CONFIG_JAMZERO_SERVER_ROOM, user, aooErr(r));
            if (r == kAooOk) std::printf(" (room id %d, user id %d)", static_cast<int>(resp->groupJoin.groupId), static_cast<int>(resp->groupJoin.userId));
            std::printf("\n");
            std::fflush(stdout);
            joined = r == kAooOk ? 1 : 0;
        }, nullptr);
    }, nullptr);

    for (int i = 0; i < 300 && joined < 0 && connected != 0; ++i) vTaskDelay(pdMS_TO_TICKS(100));
    if (connected < 0) std::printf("  connect: no answer after 30 s (is TCP %d reachable?)\n", CONFIG_JAMZERO_SERVER_PORT);
    const bool ok = connected == 1 && joined == 1;
    if (ok) {
        std::printf("  in the room: other members joining %s appear below for 60 s\n", CONFIG_JAMZERO_SERVER_ROOM);
        std::fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(60000));
    }
    client->stop();
    sendThread.join();
    receiveThread.join();
    runThread.join();
    return ok;
}
#endif

#if CONFIG_JAMZERO_SD_TEST
// Files under `dir` (recursive, hidden entries skipped): count, bytes, and the largest one
void scanFiles(const std::string& dir, size_t& files, uint64_t& bytes, std::string& largest, uint64_t& largestBytes) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        const std::string path = dir + "/" + e->d_name;
        struct stat st {};
        if (stat(path.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            scanFiles(path, files, bytes, largest, largestBytes);
        } else {
            ++files;
            bytes += static_cast<uint64_t>(st.st_size);
            if (static_cast<uint64_t>(st.st_size) > largestBytes) {
                largestBytes = static_cast<uint64_t>(st.st_size);
                largest = path;
            }
        }
    }
    closedir(d);
}

// The microSD card: mount, contents of /JamZero, read and write speed, the write-then-rename a preset save uses
bool sdTestPhase(const char* root) {
    std::printf("\n== microSD card\n");
    esp::SdCardInfo card;
    std::string error;
    int64_t t0 = esp_timer_get_time();
    if (!esp::mountSdCard("/sdcard", card, &error)) {
        std::printf("  mount failed: %s\n", error.c_str());
        return false;
    }
    std::printf("  mounted in %.0f ms: \"%s\", %.1f GB, %u-bit bus at %u kHz\n", (esp_timer_get_time() - t0) / 1000.0, card.name.c_str(),
                card.bytes / 1e9, static_cast<unsigned>(card.busWidth), static_cast<unsigned>(card.clockKhz));

    DIR* d = opendir(root);
    if (!d) {
        std::printf("  no %s folder on the card\n", root);
        return false;
    }
    std::printf("  %s:", root);
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] != '.') std::printf(" %s", e->d_name);
    }
    closedir(d);
    size_t files = 0;
    uint64_t bytes = 0, largestBytes = 0;
    std::string largest;
    scanFiles(root, files, bytes, largest, largestBytes);
    std::printf("\n  %u files, %.1f MB\n", static_cast<unsigned>(files), bytes / 1e6);

    // Read speed: the largest file, 32 KB at a time
    static uint8_t buf[32768];
    if (!largest.empty()) {
        t0 = esp_timer_get_time();
        FILE* f = std::fopen(largest.c_str(), "rb");
        uint64_t read = 0;
        while (f) {
            const size_t n = std::fread(buf, 1, sizeof(buf), f);
            if (n == 0) break;
            read += n;
        }
        if (f) std::fclose(f);
        const double s = (esp_timer_get_time() - t0) / 1e6;
        std::printf("  read %s: %.1f MB in %.0f ms, %.2f MB/s\n", largest.c_str() + std::strlen(root) + 1, read / 1e6, s * 1000.0, read / 1e6 / s);
    }

    // Write 1 MB, rename it (how a preset save replaces a file), read it back, delete it
    const std::string tmp = std::string(root) + "/.sdtest.tmp", moved = std::string(root) + "/.sdtest2.tmp";
    for (size_t i = 0; i < sizeof(buf); ++i) buf[i] = static_cast<uint8_t>(i * 7 + 3);
    t0 = esp_timer_get_time();
    FILE* w = std::fopen(tmp.c_str(), "wb");
    bool ok = w != nullptr;
    for (int i = 0; ok && i < 32; ++i) ok = std::fwrite(buf, 1, sizeof(buf), w) == sizeof(buf);
    if (w) ok &= std::fclose(w) == 0;
    const double ws = (esp_timer_get_time() - t0) / 1e6;
    ok &= std::rename(tmp.c_str(), moved.c_str()) == 0;
    uint64_t back = 0;
    bool same = ok;
    if (FILE* r = std::fopen(moved.c_str(), "rb")) {
        static uint8_t chk[32768];
        while (const size_t n = std::fread(chk, 1, sizeof(chk), r)) {
            same &= std::memcmp(chk, buf, n) == 0;
            back += n;
        }
        std::fclose(r);
    }
    std::remove(moved.c_str());
    std::remove(tmp.c_str());
    std::printf("  write 1 MB: %s, %.2f MB/s; rename %s; read back %s\n", ok ? "ok" : "FAILED", 1.048576 / ws, ok ? "ok" : "FAILED",
                same && back == 32 * sizeof(buf) ? "identical" : "DIFFERENT");
    struct stat st {};
    const bool hasConfig = stat((std::string(root) + "/config.json").c_str(), &st) == 0;
    std::printf("  %s/config.json %s\n", root, hasConfig ? "found: the package is read from the card" : "missing");
    return ok && same && hasConfig;
}
#endif

#if CONFIG_JAMZERO_REAL_I2S
// Live mode: what the network bring-up needs once it has an address
struct LiveNetwork {
    control::Api* api;
    control::SessionConfig config;
    config::ControlSettings settings;
};

// Brings Ethernet up behind the audio (up to 60 s), then opens the room's socket and the TCP control
// Control task, at each live status: a firmware just updated is kept once it played for two status periods; a reset before that
// makes the bootloader go back to the slot that ran before
void confirmFirmware(uint32_t blocks) {
    static uint32_t playing = 0;
    static bool done = false;
    if (done || blocks == 0 || ++playing < 2) return;
    done = true;
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) != ESP_OK || state != ESP_OTA_IMG_PENDING_VERIFY) return;
    const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    std::printf("  firmware: the update plays, kept (%s)\n", esp_err_to_name(err));
}

void liveNetworkTaskMain(void* arg) {
    std::unique_ptr<LiveNetwork> n(static_cast<LiveNetwork*>(arg));
    App& a = *app;
    static esp::EthernetInfo eth;  // the Ethernet events keep writing to it after this task ends
    const int64_t t0 = esp_timer_get_time();
    bool up = esp::startEthernet(60000, eth);
    if (!up) {
        // No cable (or no answer) yet: the driver keeps running, so wait for one as long as it takes
        std::printf("  ethernet: no address after %.0f ms (link %s), still waiting\n", (esp_timer_get_time() - t0) / 1000.0,
                    eth.linkUp ? "up" : "down");
        while (!up) up = esp::waitEthernetAddress(5000, eth);
    }
    std::printf("  ethernet: link %s, address %s after %.0f ms\n", eth.linkUp ? "up" : "down", eth.hasAddress ? ipText(eth.ipv4).c_str() : "none",
                (esp_timer_get_time() - t0) / 1000.0);
    std::string socketError;
    if (up && a.transport.open(9000, &socketError)) std::printf("  udp socket on port 9000: the room is open\n");
    else std::printf("  no network (%s): playing alone\n", socketError.empty() ? "no address" : socketError.c_str());
    std::string controlError;
    if (up && n->settings.port != 0) {
        if (esp::startTcpControl(*n->api, n->config, n->settings.port, &controlError)) {
            std::printf("  control: TCP %s:%u, %s\n", ipText(eth.ipv4).c_str(), static_cast<unsigned>(n->settings.port),
                        n->config.password.empty() ? "open to the local network" : "password required");
        } else {
            std::printf("  control: no TCP server (%s)\n", controlError.c_str());
        }
    }
    n.reset();
    vTaskDelete(nullptr);
}
#endif

// What a stage costs here, as a fraction of a 64-frame block at 400 MHz: measured on the board (rev v3.2, code from PSRAM)
// after a FIR amp profile (Marshall 1959), the guitar at rest, the cost of its slot in the chain. The pitch shifters cost
// more while notes are played (a jump per period): they take the emulator's two-voice and the board's sequencer figures
// with a signal (about 15%) instead of the 6-7% measured at rest
float stageLoad(dsp::StageType type) {
    switch (type) {
        case dsp::StageType::None: return 0.0f;
        case dsp::StageType::Pitch: return 0.16f;
        case dsp::StageType::PitchSequencer: return 0.15f;
        case dsp::StageType::DelaySingle: return 0.10f;  // with some width (two lines); 0.07 in the middle
        case dsp::StageType::DelayDual: return 0.105f;
        case dsp::StageType::DelayTwoTap: return 0.07f;
        case dsp::StageType::DelaySerial: return 0.085f;
        case dsp::StageType::DelayRhythm: return 0.08f;
        case dsp::StageType::DelayCrystal: return 0.15f;
        case dsp::StageType::Reverb: return 0.12f;
        case dsp::StageType::Ambience: return 0.19f;
        case dsp::StageType::Spring: return 0.18f;
        case dsp::StageType::Compressor: return 0.03f;
        case dsp::StageType::TrebleBooster: return 0.09f;  // measured 0.074, worst block 0.080
        case dsp::StageType::Phaser90: return 0.095f;  // four divisions a stage and sample
        case dsp::StageType::Chorus: return 0.04f;
        case dsp::StageType::Tremolo: return 0.015f;
        case dsp::StageType::Spread: return 0.05f;  // ASSUMED: 0.036 predicted by tools/p4_cost.py, not measured on the board
        case dsp::StageType::Centaur: return 0.08f;
        case dsp::StageType::Equalizer: return 0.035f;
        case dsp::StageType::Screamer:
        case dsp::StageType::SuperDrive: return 0.07f;
        case dsp::StageType::BigFuzz: return 0.18f;
        case dsp::StageType::RoundFuzz: return 0.17f;  // at worst: it takes more steps on a loud signal
        case dsp::StageType::RemyDrive: return 0.10f;
        case dsp::StageType::MorningDrive: return 0.10f;  // ASSUMED: 0.082 predicted by tools/p4_cost.py, not measured on the board
        case dsp::StageType::Metal2: return 0.12f;  // ASSUMED: 0.091 predicted by tools/p4_cost.py, not measured on the board
        case dsp::StageType::SynthSequencer: return 0.18f;  // with notes played
        case dsp::StageType::FuzzMaker: return 0.45f;  // the light engine: 37 to 54% in the emulator with a guitar (UNVERIFIED on the board: set low enough to test it behind an amp)
        case dsp::StageType::Count: break;
    }
    return 1.0f;
}

// Tasks above their own priority, and the mutexes this task holds (none expected): a mutex counted as held for good keeps a task at
// an inherited priority, above the network task (StaticTask_t mirrors the kernel's TCB: base priority, mutexes held)
[[maybe_unused]] void printInheritedPriorities() {
    static constexpr const char* kNames[] = {"net", "ui", "touch", "control", "ctl-serial", "ctl-tcp", "player", "recorder", "room-sec", "room-srv"};
    const auto* self = reinterpret_cast<const StaticTask_t*>(xTaskGetCurrentTaskHandle());
    std::printf("  priorities: control holds %u mutexes; inherited:", static_cast<unsigned>(self->uxDummy12[1]));
    bool any = false;
    for (const char* name : kNames) {
        TaskHandle_t h = xTaskGetHandle(name);
        if (!h) continue;
        const unsigned now = static_cast<unsigned>(uxTaskPriorityGet(h));
        const unsigned base = static_cast<unsigned>(reinterpret_cast<const StaticTask_t*>(h)->uxDummy12[0]);
        if (now == base) continue;
        std::printf(" %s %u (its own %u)", name, now, base);
        any = true;
    }
    std::printf("%s\n", any ? "" : " none");
}

void controlTaskMain(void*) {
    App& a = *app;
    bool pass = true;
    const uint32_t cpuHz = [] {
        uint32_t hz = 0;
        esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_CPU, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &hz);
        return hz;
    }();
    a.budgetCycles = static_cast<uint32_t>(static_cast<uint64_t>(cpuHz) * kBlock / kRate);
    std::printf("\n== JamZero on ESP32-P4: cpu %u MHz, block %u frames, budget %u cycles (%.3f ms)\n",
                static_cast<unsigned>(cpuHz / 1000000), static_cast<unsigned>(kBlock), static_cast<unsigned>(a.budgetCycles),
                1000.0 * kBlock / kRate);

#if CONFIG_JAMZERO_SERVER_TEST
    {
        const bool ok = serverTestPhase();
        std::printf("\nJAMZERO_SERVER_RESULT %s\n", ok ? "PASS" : "FAIL");
        vTaskDelete(nullptr);
    }
#endif

    std::printf("\n== Audio shield (ES8388 over I2C)\n");
    pass &= shieldPhase();

    // Package in flash, or on the microSD card in the SD test
    const char* packageRoot = "/package";
#if CONFIG_JAMZERO_SD_TEST
    const bool sdOk = sdTestPhase("/sdcard/JamZero");
    if (sdOk) packageRoot = "/sdcard/JamZero";
    pass &= sdOk;
#endif
    esp_vfs_fat_mount_config_t mount{};
    mount.max_files = 4;
    // Each firmware slot has its own package: the one written with the firmware that runs
    const esp_partition_t* slot = esp_ota_get_running_partition();
    const bool secondSlot = slot && slot->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1;
    const esp_err_t err = esp_vfs_fat_spiflash_mount_ro("/package", secondSlot ? "package_1" : "package", &mount);
    if (err != ESP_OK) {
        std::printf("package mount failed: %d\n", static_cast<int>(err));
        std::printf("JAMZERO_P4_RESULT FAIL\n");
        vTaskDelete(nullptr);
    }

    network::initAooRuntime(1u << 20, aooPsramAlloc);
    node::ControllerSettings settings;
    settings.costUnit = "cycles";
    settings.instanceId = esp_random();  // tells this board's announces from the other boards' (local-network discovery)
    settings.deadlineTicks = a.budgetCycles;
    settings.random = [] { return static_cast<uint32_t>(esp_random()); };  // codes of the rooms made on this board
    settings.linkUp = esp::ethernetLinkUp;  // a room shows "Cable unplugged" instead of connecting
    settings.roomServer = CONFIG_JAMZERO_ROOM_SERVER;  // rooms also meet across networks
    // Room encryption: the handshakes (X25519, ML-KEM-768) run on a thread of their own, never on the network task
    settings.securityThread = true;
    network::setSecureRoomThreadHook([] {
        esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
        // ML-KEM-768 keeps its matrix and vectors on the stack: 32 KB left 133 bytes unused on a coordinator (live log, "room-sec
        // stack unused"), so 48 KB, in PSRAM
        cfg.stack_size = 49152;
        cfg.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;  // never touches the flash: a PSRAM stack is safe
        cfg.prio = 3;
        cfg.pin_to_core = kControlCore;
        cfg.thread_name = "room-sec";
        esp_pthread_set_cfg(&cfg);
    });
    // The room server client's thread (DNS, TCP to the server): core 0, below the network task; AoO puts 4 KB buffers on its stack.
    // It starts once the network is up: a 16 KB internal stack then failed when the cable came minutes after boot (internal RAM
    // fragmented, "pthread: Failed to create task", abort); it never touches the flash, so its stack is in PSRAM
    network::setRoomServerThreadHook([] {
        esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
        cfg.stack_size = 16384;
        cfg.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        cfg.prio = 4;
        cfg.pin_to_core = kControlCore;
        cfg.thread_name = "room-srv";
        esp_pthread_set_cfg(&cfg);
    });
    network::setRoomServerLocalAddress([]() -> std::string {
        esp::EthernetInfo info;
        if (!esp::refreshEthernetAddress(info) || !info.hasAddress) return {};
        return network::Endpoint{info.ipv4, 0}.toString().substr(0, network::Endpoint{info.ipv4, 0}.toString().rfind(':'));
    });
#if CONFIG_JAMZERO_REAL_I2S && !CONFIG_JAMZERO_PAIR_ROLE
    // Live mode remembers the mode, preset, room, player name and rooms across resets (the benchmarks do not touch it)
    settings.store = std::make_shared<esp::NvsSettingsStore>();
    // The screen can be shown the other way up (a case holding the panel turned), a choice saved with the others
    settings.onScreenTurned = [](bool turned) { esp::setScreenTurned(turned); };
    // Stage guard: a stage that would take the audio past 80% of a block is refused
    settings.audioLoad = [] { return app->liveLoad.load(std::memory_order_relaxed); };
    settings.stageLoad = stageLoad;
#endif
    // The shield's input follows the active mode: Hi-Z instrument for Guitar, line for Audio and Monitor (I2C, control thread)
    // A node is built while the previous one still runs: only its smallest blocks take internal RAM. With the usual limit
    // (1024 bytes) leaving a room left none for a FreeRTOS mutex, and the board reset
    settings.onNodeBuild = [](bool building) { heap_caps_malloc_extmem_enable(building ? 64 : CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL); };
    settings.onModeActive = [](DeviceMode mode) {
        App& app_ = *app;
        if (!app_.shield) return;
        const auto wanted = node::instrumentInput(mode) ? device::InputMode::Instrument : device::InputMode::Line;
        if (app_.shield->inputMode() == wanted) return;
        const bool ok = app_.shield->setInputMode(wanted);
        std::printf("  shield input: %s%s\n", wanted == device::InputMode::Instrument ? "instrument (Hi-Z, 1 Mohm)" : "line (12 kohm, -16 dB)",
                    ok ? "" : " (shield not running: not applied)");
    };
#if CONFIG_JAMZERO_REAL_I2S
    // Audio files and recordings live in the JamZero folder of the microSD card when one is fitted; without it, none
    {
#if CONFIG_JAMZERO_SD_TEST
        const bool mounted = sdOk;  // mounted by the SD test
#else
        esp::SdCardInfo card;
        std::string sdError;
        const bool mounted = esp::mountSdCard("/sdcard", card, &sdError);
        if (mounted) {
            std::printf("  microSD: %s, %.1f GB, %u-bit at %u kHz: presets, models, audio files and recordings in /JamZero\n", card.name.c_str(),
                        static_cast<double>(card.bytes) / 1e9, static_cast<unsigned>(card.busWidth), static_cast<unsigned>(card.clockKhz));
        } else {
            std::printf("  microSD: %s (the firmware's presets only, no audio files, no recording)\n", sdError.c_str());
        }
#endif
        settings.cardMissing = !mounted;
        if (mounted) {
            // The folders a user fills from a computer, ready on a new card: audio files go in tracks (or any folder), recordings
            // come here, presets, models and impulse responses join the firmware's
            for (const char* dir : {"/sdcard/JamZero", "/sdcard/JamZero/tracks", "/sdcard/JamZero/recordings", "/sdcard/JamZero/presets",
                                    "/sdcard/JamZero/models", "/sdcard/JamZero/impulses", "/sdcard/JamZero/sequences"}) {
                ::mkdir(dir, 0775);
            }
            a.media = std::make_shared<esp::PosixFileSource>("/sdcard/JamZero", true);
            settings.media = a.media;
            settings.recorderThread = true;
            // 10.9 s of ring (4 MiB of PSRAM): covers ESP-IDF's 5 s wait for a card that stopped answering, plus the remount
            settings.recorderRingFrames = 524288;
            // A write error leaves the card out of step with the host until it is initialized again: remount it, and the
            // recording goes on in its file (runs on the recorder task, inside the write that failed)
            settings.recoverMedia = [] {
                App& a_ = *app;
                esp::SdCardInfo info;
                std::string why;
                const int64_t r0 = esp_timer_get_time();
                const bool ok = a_.media->remount([&] { return esp::remountSdCard(info, &why); });
                std::printf("  microSD: remounted after a write error in %.0f ms%s%s\n", (esp_timer_get_time() - r0) / 1000.0,
                            ok ? ", the recording goes on" : ", failed: ", ok ? "" : why.c_str());
                if (!ok) esp::dumpCardTrace("the remount failed");
                return ok;
            };
        }
    }
#endif
    a.controller = std::make_unique<node::NodeController>(a.host, *a.audioIn, a.transport, a.clock, settings);

    // The network task runs as soon as the audio task has taken or queued its blocks
#if CONFIG_JAMZERO_RAW_UDP
    a.transport.setWake(countWake, nullptr);
#else
    if (xTaskCreatePinnedToCore(netWakeTaskMain, "net-wake", 3072, nullptr, kNetworkPriority + 1, &a.netWakeTask, kControlCore) == pdPASS) {
        a.transport.setWake(wakeNetwork, a.netWakeTask);
    } else {
        std::printf("network wake unavailable: the network task polls every millisecond\n");
    }
#endif
    xTaskCreatePinnedToCore(audioTaskMain, "audio", 12288, nullptr, kAudioPriority, &a.audioTask, kAudioCore);
    // 16 KB: with AoO's network client built in, AoO keeps larger packet buffers on the stack when it sends (8 KB overflowed in send_ping)
    TaskHandle_t netTask = nullptr;
    xTaskCreatePinnedToCore(networkTaskMain, "net", 16384, nullptr, kNetworkPriority, &netTask, kControlCore);
#if CONFIG_JAMZERO_RAW_UDP
    a.transport.setReceiver(netTask);
#endif

    const int64_t importStart = esp_timer_get_time();
    std::string error;
    // The card's presets, models and impulse responses over the firmware's package: listed at import, read when chosen, saves
    // go to the card (the configuration stays the firmware's)
    std::shared_ptr<config::IFileSource> package = std::make_shared<esp::PosixFileSource>(packageRoot);
    const bool overCard = a.media && std::strcmp(packageRoot, "/package") == 0;
    if (overCard) {
        const size_t moved = config::keepEditedFactoryPresets(*package, *a.media, config::PackageLimits{});
        if (moved > 0) std::printf("%u edited factory presets of the card kept as presets of their own\n", static_cast<unsigned>(moved));
    }
    if (overCard) package = std::make_shared<config::OverlayFileSource>(package, a.media);
    std::printf("\n== Package from %s%s\n", packageRoot, overCard ? " and the microSD card" : "");
    if (!a.controller->importPackage(package, &error)) {
        std::printf("import failed: %s\n", error.c_str());
        std::printf("JAMZERO_P4_RESULT FAIL\n");
        vTaskDelete(nullptr);
    }
    std::printf("package imported in %.1f ms (validation of every file and preset)\n",
                static_cast<double>(esp_timer_get_time() - importStart) / 1000.0);
    const auto& report = a.controller->report();
    for (const auto& p : report.presets) {
        const double estimated = CycleModel{}.cyclesPerBlock(p.cost, kBlock);
        std::printf("  preset %-8s estimate: %.0f cycles/block (%.1f%% at the assumed 360 MHz), %u KiB\n", p.id.c_str(), estimated,
                    p.budgetFraction * 100.0, static_cast<unsigned>(p.cost.totalBytes() / 1024));
    }
    std::printf("  switch needs %u KiB peak\n", static_cast<unsigned>(report.peakBytes / 1024));
    std::printf("  heap after import: internal %u KiB free, psram %u KiB free\n",
                static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));

#if CONFIG_JAMZERO_PAIR_ROLE
    {
        const bool ok = pairPhase();
        std::printf("\nJAMZERO_PAIR_RESULT %s\n", ok ? "PASS" : "FAIL");
        vTaskDelete(nullptr);
    }
#endif

#if CONFIG_JAMZERO_REAL_I2S
    // Live audio: the benchmark phases drive the audio task with synthetic pacing, so on the board it just runs and reports
    // Remote control: on the USB cable from now on, and on TCP once the network is up
    // Every command from now on (screen, cable, TCP) runs on this task, between its status lines
    esp::startCommandTask(*a.controller);
    std::printf("  firmware %s, update from the screen: %s\n", esp_app_get_description()->version, esp::startUpdater() ? "on" : "off");
    auto* controlTarget = new esp::QueuedTarget(*new control::NodeTarget(a.host, *a.controller));
    auto* controlApi = new control::Api(*controlTarget);
    control::SessionConfig controlConfig;
    const config::ControlSettings controlSettings = a.controller->controlSettings();
    controlConfig.password = controlSettings.password;
    controlConfig.device = "JamZero";
    controlConfig.firmware = "ESP32-P4";
    esp::startSerialControl(*controlApi, controlConfig);
    if (a.display.frameBuffer) {
        const bool ui = esp::startUi(a.display, a.i2c, a.host, *a.controller);
        std::printf("  ui: %s\n", ui ? "touchscreen started (landscape 640x480)" : "could not start its task");
    }
    std::printf("  control: on the USB serial console (%u baud)\n", static_cast<unsigned>(CONFIG_ESP_CONSOLE_UART_BAUDRATE));
    command("set_volume 0 dB", Command::setVolume(0.0f));
    xTaskNotifyGive(a.audioTask);
    // The service task: backing tracks and the tuner (its analysis runs here, never on the audio core)
    xTaskCreatePinnedToCore(playerTaskMain, "player", kPlayerStackBytes, nullptr, kPlayerPriority, &a.playerTask, kControlCore);
    if (settings.recorderThread) xTaskCreatePinnedToCore(recorderTaskMain, "recorder", 12288, nullptr, kRecorderPriority, nullptr, kControlCore);
    // The network comes up from a task of its own (DHCP, else AutoIP on a direct cable), since a room can be made or joined at any
    // time: the audio plays at once, alone until then, and for good without a cable
    xTaskCreatePinnedToCore(liveNetworkTaskMain, "net-up", 12288, new LiveNetwork{controlApi, controlConfig, controlSettings}, 3, nullptr,
                            kControlCore);
    std::printf("\n== Live audio through the shield (status every 5 s)\n");
    uint64_t lastOverruns = a.i2sPort.stats().rxOverruns, lastTimeouts = a.i2sPort.stats().txTimeouts,
             lastUnderruns = a.i2sPort.stats().txUnderruns;
    std::printf("  rx overruns before the audio started (the DMA ran during the import): %llu\n", static_cast<unsigned long long>(lastOverruns));
    uint32_t liveWindows = 0;
    std::string lastRecorderError;
    size_t livePreset = 0;
#if CONFIG_JAMZERO_LIVE_CYCLE
    const bool cycle = true;
#else
    const bool cycle = false;
#endif
    {
        // The package's preset, or the first one whose name contains CONFIG_JAMZERO_LIVE_PRESET
        const auto state = a.host.current()->node->device().snapshot();
        livePreset = state->presetIndex >= 0 ? static_cast<size_t>(state->presetIndex) : 0;
#ifdef CONFIG_JAMZERO_LIVE_PRESET
        const std::string wanted = CONFIG_JAMZERO_LIVE_PRESET;
#else
        const std::string wanted;
#endif
        for (size_t i = 0; !wanted.empty() && i < state->presets.size(); ++i) {
            if (state->presets[i].name.find(wanted) == std::string::npos) continue;
            livePreset = i;
            command(("select_preset " + state->presets[i].name).c_str(), Command::selectPreset(static_cast<int32_t>(i)));
            break;
        }
        if (livePreset < state->presets.size()) {
            std::printf("  now playing: %s%s\n", state->presets[livePreset].name.c_str(), cycle ? " (the presets change every 20 s)" : "");
        }
    }
    for (;;) {
        esp::serviceCommands(pdMS_TO_TICKS(5000));
        a.host.collectRetired();  // the instance a mode or preset change left behind, once the audio task moved on
        confirmFirmware(a.liveBlocks.load());
        printInheritedPriorities();
        const auto in = a.inputMeter->takeWindow();
        const auto dbfs = [](float v) { return 20.0 * std::log10(std::fmax(v, 1e-9f)); };
        const uint32_t maxCycles = a.liveMaxCycles.exchange(0), over = a.liveOver.exchange(0), blocks = a.liveBlocks.exchange(0);
        const uint64_t sum = a.liveSum.exchange(0);
        std::printf("  input: peak L %.1f R %.1f dBFS, RMS L %.1f dBFS | processing per block: mean %.1f%%, worst %.1f%% of budget, %u over\n",
                    dbfs(in.peak[0]), dbfs(in.peak[1]), dbfs(in.rms), blocks ? 100.0 * sum / blocks / a.budgetCycles : 0.0,
                    100.0 * maxCycles / a.budgetCycles, static_cast<unsigned>(over));
        {
            const uint32_t overUi = a.liveOverUi.exchange(0), blocksUi = a.liveBlocksUi.exchange(0);
            std::printf("  late blocks while the screen draws: %u of %u (the screen draws during %.1f%% of the blocks)\n",
                        static_cast<unsigned>(overUi), static_cast<unsigned>(over), blocks ? 100.0 * blocksUi / blocks : 0.0);
        }
        const auto io = a.i2sPort.stats();
        const auto conv = a.i2sDevice->conversionStats();
        std::printf("  i2s: %llu in / %llu out frames, rx overruns +%llu, tx timeouts +%llu, tx underruns +%llu, clipped %llu, read/write failures %llu/%llu, out peak %.1f dBFS\n",
                    static_cast<unsigned long long>(io.framesRead), static_cast<unsigned long long>(io.framesWritten),
                    static_cast<unsigned long long>(io.rxOverruns - lastOverruns), static_cast<unsigned long long>(io.txTimeouts - lastTimeouts),
                    static_cast<unsigned long long>(io.txUnderruns - lastUnderruns),
                    static_cast<unsigned long long>(conv.clippedSamples), static_cast<unsigned long long>(conv.readFailures),
                    static_cast<unsigned long long>(conv.writeFailures), 20.0 * std::log10(std::fmax(a.output.peak(), 1e-9f)));
        lastOverruns = io.rxOverruns;
        lastTimeouts = io.txTimeouts;
        lastUnderruns = io.txUnderruns;
        std::printf("  heap: internal %u KiB free (minimum %u, largest block %u), psram %u KiB free, %u FreeRTOS objects made there\n",
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                    static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), static_cast<unsigned>(esp::rtosObjectsInPsram()));
        {
            // Where core 0's time went since the last status, per task (FreeRTOS run-time statistics, microseconds): the screen
            // (priority 2) gets what the network, control, player and security tasks leave
            // Never uxTaskGetSystemState: it scans every task's unused stack while it holds the kernel lock (3.4-4 ms with
            // the tasks of a room), and the audio task, waking the network task, waited for that lock: a block at 220-260%
            // of the budget at every status line. Each task is looked up by name (a short walk of the lists), its run time
            // read without a stack scan, and its stack scanned outside the lock. The status runs on the control task, which
            // also runs every command, so no node (and none of its threads) is torn down meanwhile.
            static constexpr const char* kTaskNames[] = {"IDLE0", "IDLE1", "audio", "net", "net-wake", "ui", "touch", "control",
                                                         "ctl-serial", "ctl-tcp", "player", "recorder", "room-sec", "room-srv",
                                                         "update", "emac_rx", "tiT", "sys_evt", "esp_timer", "Tmr Svc", "ipc0", "ipc1", "main"};
            static constexpr size_t kTaskCount = sizeof(kTaskNames) / sizeof(kTaskNames[0]);
            static uint32_t lastRun[kTaskCount] = {};
            static uint32_t lastTotal = 0;
            const uint32_t total = static_cast<uint32_t>(portGET_RUN_TIME_COUNTER_VALUE());
            const uint32_t window = total - lastTotal;  // one core's time (the counter runs once for all)
            std::vector<std::pair<uint32_t, std::string>> core0;
            uint32_t core0Listed = 0;
            std::printf("  stacks under 2 KB unused:");
            for (size_t i = 0; i < kTaskCount; ++i) {
                TaskHandle_t h = xTaskGetHandle(kTaskNames[i]);
                if (!h) continue;
                TaskStatus_t t{};
                vTaskGetInfo(h, &t, pdFALSE, eRunning);  // no stack scan, no state query
                const uint32_t run = static_cast<uint32_t>(t.ulRunTimeCounter);
                const BaseType_t core = xTaskGetCoreID(h);
                if (core == 0 || core == tskNO_AFFINITY) {  // core 0's tasks, and the unpinned ones (marked *)
                    core0.emplace_back(run - lastRun[i], std::string(kTaskNames[i]) + (core == tskNO_AFFINITY ? "*" : ""));
                    core0Listed += run - lastRun[i];
                }
                lastRun[i] = run;
                const unsigned spare = static_cast<unsigned>(uxTaskGetStackHighWaterMark(h));
                if (spare < 2048) std::printf(" %s(%d) %u", kTaskNames[i], static_cast<int>(core), spare);
            }
            std::printf("\n");
            if (lastTotal != 0 && window > 0) {
                std::sort(core0.begin(), core0.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
                std::printf("  core 0:");
                for (const auto& [run, name] : core0) {
                    if (run * 1000ull / window < 2) break;  // under 0.2%
                    std::printf(" %s %.1f%%", name.c_str(), run * 100.0 / window);
                }
                // Tasks not in the list (a new one: add its name)
                if (window > core0Listed && (window - core0Listed) * 1000ull / window >= 2) std::printf(" unlisted %.1f%%", (window - core0Listed) * 100.0 / window);
                std::printf("\n");
            }
            lastTotal = total;
            // Inside the sends: datagrams and time in sendto, and the room encryption's seals and opens (deltas over the window)
            {
                static uint64_t lastSent = 0, lastSendNs = 0, lastSealNs = 0, lastSealed = 0, lastOpenNs = 0, lastOpened = 0;
                const uint64_t sent = a.transport.sent(), sendNs = a.transport.sendNs();
                network::SecureRoomStatus sec;
                const bool secure = a.host.current() && a.host.current()->node->securityStatus(sec);
                const uint64_t dSent = sent - lastSent;
                std::printf("  sends: %llu datagrams, sendto %.1f us each", static_cast<unsigned long long>(dSent),
                            dSent ? (sendNs - lastSendNs) / 1000.0 / dSent : 0.0);
#if CONFIG_JAMZERO_RAW_UDP
                {
                    static uint64_t lastIn = 0, lastInNs = 0;
                    const uint64_t in = a.transport.received(), inNs = a.transport.inputNs();
                    std::printf("; raw input %.1f us each (lwIP's task), ring full %llu", in > lastIn ? (inNs - lastInNs) / 1000.0 / (in - lastIn) : 0.0,
                                static_cast<unsigned long long>(a.transport.ringFull()));
                    lastIn = in;
                    lastInNs = inNs;
                }
#endif
                if (secure) {
                    const uint64_t dSealed = sec.sealed - lastSealed, dOpened = sec.security.memberId ? sec.openedCount - lastOpened : 0;
                    std::printf("; sealed %llu, %.1f us each; opened %llu, %.1f us each (time per opened, all attempts)",
                                static_cast<unsigned long long>(dSealed), dSealed ? (sec.sealNs - lastSealNs) / 1000.0 / dSealed : 0.0,
                                static_cast<unsigned long long>(dOpened), dOpened ? (sec.openNs - lastOpenNs) / 1000.0 / dOpened : 0.0);
                    lastSealed = sec.sealed;
                    lastSealNs = sec.sealNs;
                    lastOpened = sec.openedCount;
                    lastOpenNs = sec.openNs;
                }
                std::printf("\n");
                lastSent = sent;
                lastSendNs = sendNs;
            }
            // Inside AoO: calls and mean time per kind over the window
            if (network::profiling() && a.host.current() && a.host.current()->node->hasSession()) {
                static network::AooSessionProfile last;
                const auto prof = a.host.current()->node->session().profile();
                static const char* const kNames[] = {"sink heard", "sink idle", "source", "source send", "sink send heard",
                                                     "sink send idle", "source msg", "sink msg", "recenter", "events", "session pump"};
                {
                    // The parts of the network pump (us per pump, mean over the window)
                    static jamzero::node::AudioNode::PumpProfile lastPump;
                    const auto pp = a.host.current()->node->pumpProfile();
                    static const char* const kPump[] = {"clock", "session", "security", "room server", "discovery"};
                    const uint64_t calls = pp.calls - lastPump.calls;
                    std::printf("  pump parts (us per pump):");
                    for (uint32_t i = 0; i < jamzero::node::AudioNode::kPumpParts; ++i) {
                        std::printf(" %s %.1f;", kPump[i], calls ? (pp.ns[i] - lastPump.ns[i]) / 1000.0 / calls : 0.0);
                    }
                    std::printf("\n");
                    lastPump = pp;
                }
                std::printf("  aoo:");
                for (uint32_t i = 0; i < network::AooSessionProfile::kParts; ++i) {
                    const uint64_t n = prof.calls[i] - last.calls[i];
                    if (n) std::printf(" %s %llu x %.1f us;", kNames[i], static_cast<unsigned long long>(n), (prof.ns[i] - last.ns[i]) / 1000.0 / n);
                }
                std::printf("\n");
                last = prof;
            }
            const uint32_t pumps = a.netPumps.exchange(0);
            std::printf("  net task: %u passes, %u datagrams, %u pumps in the window; pump %.0f us, send %.0f us mean\n",
                        static_cast<unsigned>(a.netPasses.exchange(0)), static_cast<unsigned>(a.netDatagrams.exchange(0)),
                        static_cast<unsigned>(pumps), pumps ? a.netPumpUs.exchange(0) / static_cast<double>(pumps) : 0.0,
                        pumps ? a.netSendUs.exchange(0) / static_cast<double>(pumps) : 0.0);
        }
        {
            // Bytes never used by each control-side stack since boot
            const auto spare = [](const char* name) {
                const TaskHandle_t t = xTaskGetHandle(name);
                return t ? static_cast<int>(uxTaskGetStackHighWaterMark(t)) : -1;
            };
            {
                const control::ControlServer::LoopStats t = esp::tcpControlStats();
                std::printf("  control tcp loop: %llu passes, poll errors %llu, listening socket errors %llu, accept errors %llu\n",
                            static_cast<unsigned long long>(t.passes), static_cast<unsigned long long>(t.pollErrors),
                            static_cast<unsigned long long>(t.listenErrors), static_cast<unsigned long long>(t.acceptErrors));
            }
            std::printf("  stacks unused (bytes): control %u, ctl-serial %d, ctl-tcp %d, ui %d, player %d, recorder %d\n",
                        static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)), spare("ctl-serial"), spare("ctl-tcp"), spare("ui"),
                        spare("player"), spare("recorder"));
        }
        {
            const auto rec = a.host.current()->node->device().snapshot()->recorder;
            const uint32_t slowest = a.recorderMaxUs.exchange(0);
            if (rec.recording) {
                std::printf("  recording %s: %u s, %u ms lost, slowest card write %.1f ms\n", rec.path.c_str(), static_cast<unsigned>(rec.elapsedMs / 1000),
                            static_cast<unsigned>(rec.droppedMs), slowest / 1000.0);
            } else if (!rec.error.empty() && rec.error != lastRecorderError) {
                std::printf("  recorder: %s\n", rec.error.c_str());  // once per new error
            }
            lastRecorderError = rec.error;
        }
        if (a.transport.isOpen()) {
            const auto ns = a.host.current()->node->session().stats();
            std::printf("  room: streams %u, jitter buffer %.2f ms fill %.2f ms min %.2f depth %.2f (recentering %+.0f ppm), packets in %llu out %llu, dropped %llu, resent %llu, underruns %llu, overruns %llu, starts %llu, xrun blocks %llu, sink silent %llu\n",
                        static_cast<unsigned>(ns.activeStreams), ns.sinkLatencySeconds * 1000.0, ns.jitterBufferFillSeconds * 1000.0, ns.jitterBufferFillMinSeconds * 1000.0, ns.activeLatencySeconds * 1000.0, ns.recenterPpm,
                        static_cast<unsigned long long>(ns.packetsReceived), static_cast<unsigned long long>(ns.packetsSent),
                        static_cast<unsigned long long>(ns.blocksDropped), static_cast<unsigned long long>(ns.blocksResent),
                        static_cast<unsigned long long>(ns.bufferUnderruns), static_cast<unsigned long long>(ns.bufferOverruns),
                        static_cast<unsigned long long>(ns.streamStarts), static_cast<unsigned long long>(ns.blocksXRun),
                        static_cast<unsigned long long>(ns.sinkSilentBlocks));
            std::printf("  handoff: tx mean %.0f us max %.0f us, rx mean %.0f us max %.0f us, rx queue underruns %llu trimmed %llu, "
                        "jitter buffer overruns %llu, network task longest pause %.1f ms\n",
                        ns.txHandoffMeanUs, ns.txHandoffMaxUs, ns.rxHandoffMeanUs, ns.rxHandoffMaxUs,
                        static_cast<unsigned long long>(ns.rxQueueUnderruns), static_cast<unsigned long long>(ns.rxQueueTrimmed),
                        static_cast<unsigned long long>(ns.bufferOverruns), a.netPauseMaxUs.exchange(0) * 1e-3);
            const network::ClockSyncStatus cs = a.host.current()->node->clockStatus();
            if (cs.peers > 0) {
                std::printf("  clock: %s %08x, %s, %.2f ppm, round trip %.2f ms, %u nodes\n", cs.isReference ? "reference (us)" : "following",
                            static_cast<unsigned>(cs.reference), cs.locked ? "locked" : (cs.isReference ? "-" : "measuring"), cs.ppm,
                            static_cast<double>(cs.rttUs) * 1e-3, static_cast<unsigned>(cs.peers));
            }
            network::SecureRoomStatus sec;
            if (a.host.current()->node->securityStatus(sec)) {
                std::printf("  security: member %016llx, coordinator %016llx%s, %u members, key %08x epoch %u, handshakes ok %llu failed %llu "
                            "timed out %llu refused %llu, rotations %llu; envelopes sealed %llu opened %llu, not sent %llu, forged %llu, "
                            "replayed %llu, unknown key %llu, plain dropped %llu; shared %llu (%llu sends, %llu not for us); slowest seal %.1f us open %.1f us; room-sec stack unused %d\n",
                            static_cast<unsigned long long>(sec.security.memberId), static_cast<unsigned long long>(sec.security.coordinator),
                            sec.security.isCoordinator ? " (us)" : "", static_cast<unsigned>(sec.security.members),
                            static_cast<unsigned>(sec.sendKey), static_cast<unsigned>(sec.security.epoch),
                            static_cast<unsigned long long>(sec.security.handshakesOk), static_cast<unsigned long long>(sec.security.handshakesFailed),
                            static_cast<unsigned long long>(sec.security.handshakesTimedOut), static_cast<unsigned long long>(sec.security.admissionRefused),
                            static_cast<unsigned long long>(sec.security.rotations), static_cast<unsigned long long>(sec.sealed),
                            static_cast<unsigned long long>(sec.open.opened), static_cast<unsigned long long>(sec.unsealed),
                            static_cast<unsigned long long>(sec.open.forged), static_cast<unsigned long long>(sec.open.replayed),
                            static_cast<unsigned long long>(sec.open.unknownKey), static_cast<unsigned long long>(sec.plaintextDropped),
                            static_cast<unsigned long long>(sec.shared), static_cast<unsigned long long>(sec.sharedSends),
                            static_cast<unsigned long long>(sec.sharedNotForUs), sec.sealMaxUs, sec.openMaxUs, [] {
                                const TaskHandle_t t = xTaskGetHandle("room-sec");
                                return t ? static_cast<int>(uxTaskGetStackHighWaterMark(t)) : -1;
                            }());
            }
            const network::RoomServerStatus rs = a.host.current()->node->roomServerStatus();
            if (rs.state != network::RoomServerStatus::State::Off) {
                std::printf("  room server: %s, %u members reached, %u unreachable, %u attempts, datagrams in %llu from members %llu from the server, out %llu, local address %s%s%s\n",
                            network::roomServerStateName(rs.state), static_cast<unsigned>(rs.members), static_cast<unsigned>(rs.unreachable),
                            static_cast<unsigned>(rs.attempts), static_cast<unsigned long long>(rs.peerIn), static_cast<unsigned long long>(rs.serverIn),
                            static_cast<unsigned long long>(rs.sent), rs.localAddress.empty() ? "none" : rs.localAddress.c_str(), rs.lastError.empty() ? "" : ", last error: ", rs.lastError.c_str());
            }
            // IPv6: the interface's global addresses, the public one the room server saw, and each member's paths
            {
                uint8_t v6[3][16];
                const size_t n6 = esp::ethernetGlobalIpv6(v6, 3);
                std::string ifs;
                for (size_t i = 0; i < n6; ++i) ifs += (i ? " " : "") + network::Endpoint::fromV6(v6[i], 0).addressString();
                std::printf("  ipv6: interface %s, public %s\n", n6 ? ifs.c_str() : "none", rs.publicIpv6.empty() ? "none" : rs.publicIpv6.c_str());
                for (const auto& m : a.host.current()->node->pathStatus()) {
                    std::string line;
                    for (size_t p = 0; p < m.paths; ++p) {
                        char part[96];
                        std::snprintf(part, sizeof(part), "%s%s %s rtt %.2f ms%s", p ? " | " : "", p == m.active ? "*" : "",
                                      m.path[p].address.toString().c_str(), m.path[p].rttUs / 1000.0, m.path[p].alive ? "" : " dead");
                        line += part;
                    }
                    std::printf("  paths %s: %s, %u switches\n", m.identity.toString().c_str(), line.c_str(), static_cast<unsigned>(m.switches));
                }
            }
        }
        // No buttons on the board yet: walk through the presets (found ones included), 20 s each
        a.output.resetPeak();
        if (cycle && ++liveWindows % 4 == 0) {
            const auto presets = a.host.current()->node->device().snapshot()->presets;
            if (presets.size() > 1) {
                livePreset = (livePreset + 1) % presets.size();
                const auto& p = presets[livePreset];
                command(("now playing: " + (p.folder.empty() ? p.name : p.folder + "/" + p.name)).c_str(),
                        Command::selectPreset(static_cast<int32_t>(livePreset)));
            }
        }
    }
#endif

    std::printf("\n== Calibration: cycle counter on known code\n");
    calibration();

    // 1. Cost of each preset, free-running (preset 0 is active after the import)
    std::printf("\n== Cost per block, free-running (cycles)\n");
    const size_t presetCount = report.presets.size();
    for (size_t i = 0; i < presetCount; ++i) {
        if (i > 0) pass &= command(("select_preset " + report.presets[i].id).c_str(), Command::selectPreset(static_cast<int32_t>(i)));
        vTaskDelay(pdMS_TO_TICKS(50));
        runBurst(400, report.presets[i].id.c_str());
    }
#if CONFIG_JAMZERO_SD_TEST
    // The presets found in presets/ (not listed in config.json) are prepared when chosen: measure them too
    {
        const auto presets = a.host.current()->node->device().snapshot()->presets;
        for (size_t i = presetCount; i < presets.size(); ++i) {
            const std::string label = presets[i].folder.empty() ? presets[i].id : presets[i].folder + "/" + presets[i].id;
            if (!command(("select_preset " + label).c_str(), Command::selectPreset(static_cast<int32_t>(i)))) continue;
            vTaskDelay(pdMS_TO_TICKS(50));
            runBurst(400, label.c_str());
        }
    }
    std::printf("\nJAMZERO_SD_RESULT DONE\n");
    vTaskDelete(nullptr);
#endif
    pass &= command("change_mode guitar", Command::changeMode(DeviceMode::Guitar));
    vTaskDelay(pdMS_TO_TICKS(50));
    runBurst(400, "jam (last preset)");
    pass &= command("change_mode audio", Command::changeMode(DeviceMode::Audio));
    vTaskDelay(pdMS_TO_TICKS(50));
    runBurst(400, "audio (no neural chain)");
    pass &= command("change_mode guitar", Command::changeMode(DeviceMode::Guitar));
    pass &= command("select_preset fir-crunch", Command::selectPreset(0));
    vTaskDelay(pdMS_TO_TICKS(50));

    // 2. Paced run with changes while audio is flowing
    std::printf("\n== Paced run (timer-driven, 6 s) with live changes\n");
    a.output.resetPeak();
    startPacing();
    vTaskDelay(pdMS_TO_TICKS(1000));
    pass &= command("select_preset fir-lead", Command::selectPreset(1));
    vTaskDelay(pdMS_TO_TICKS(1000));
    pass &= command("set_volume -12 dB", Command::setVolume(-12.0f));
    vTaskDelay(pdMS_TO_TICKS(1000));
    pass &= command("change_mode guitar", Command::changeMode(DeviceMode::Guitar));
    vTaskDelay(pdMS_TO_TICKS(1000));
    pass &= command("select_preset 999 (invalid)", Command::selectPreset(999), CommandStatus::InvalidArgument);
    pass &= command("change_mode guitar", Command::changeMode(DeviceMode::Guitar));
    pass &= command("select_preset fir-crunch", Command::selectPreset(0));
    vTaskDelay(pdMS_TO_TICKS(2000));
    stopPacing();
    printStats("paced (fir-crunch)", a.stats, a.budgetCycles);
    const uint64_t late = a.lateBlocks.load();
    std::printf("  blocks played: %u frames, wake-ups with a backlog: %u, peak %.3f, datagrams sent: %u\n",
                static_cast<unsigned>(a.output.frames()), static_cast<unsigned>(late), a.output.peak(),
                static_cast<unsigned>(a.transport.sent()));
    pass &= a.output.peak() > 0.01f && a.output.peak() <= 1.0f;
    const auto stats = a.controller->stats();
    pass &= stats.failedCommands == 0;

    std::printf("\n== Track player (MP3 from the card, decoded on the control core)\n");
    pass &= playerPhase(cpuHz);

    std::printf("\n== Network (emulated EMAC, lwIP, real UDP; peers are host processes)\n");
    pass &= networkPhase();

    std::printf("\n== Resources\n");
    std::printf("  internal heap: %u KiB free, minimum ever %u KiB; psram: %u KiB free\n",
                static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
                static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    std::printf("  stack high water (bytes free): audio %u, control %u\n",
                static_cast<unsigned>(uxTaskGetStackHighWaterMark(a.audioTask)),
                static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    std::printf("  controller: %u mode changes, %u preset changes, %u failed\n", static_cast<unsigned>(stats.modeChanges),
                static_cast<unsigned>(stats.presetChanges), static_cast<unsigned>(stats.failedCommands));
    std::printf("\nJAMZERO_P4_RESULT %s\n", pass ? "PASS" : "FAIL");
    vTaskDelete(nullptr);
}

}  // namespace

// The control task runs every command of the live node (esp_commands.hpp): preparing presets and effects, as the benchmark does
// (25 KB used at most over mode and preset changes, live log)
constexpr uint32_t kControlStackBytes = 40960;

// Internal RAM for the history of the NAM model that plays (all of an A2-Lite's, 61.4 KiB).
// In PSRAM it went through the L2 cache, which every redraw of the screen empties: a block then took 125-150% of its time
constexpr size_t kFastMemoryBytes = 62 * 1024;

extern "C" void app_main(void) {
    if (void* fast = heap_caps_aligned_alloc(64, kFastMemoryBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) {
        jamzero::setFastMemory(fast, kFastMemoryBytes);
    }
    jamzero::guitar::registerWaveNetInt16Pie();  // before any model is built
    jamzero::esp::registerFirAmpStageP4();
#if CONFIG_JAMZERO_NET_PROFILE
    jamzero::network::setProfiling(true);
#else
    jamzero::network::setProfiling(false);  // the network thread's clock reads and 64-bit atomics cost about 6% of core 0
#endif
    jamzero::esp::registerResamplePie();         // before any track is opened
    // The JSON documents (thousands of small blocks) go to PSRAM: in internal RAM a remote window's describe and state took it
    // to 0 bytes free, and a NAM model file 28 KiB
    jamzero::setJsonHeap({[](std::size_t n) -> void* {
                                       void* p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
                                       return p ? p : heap_caps_malloc(n, MALLOC_CAP_8BIT);
                                   },
                                   [](void* p) { heap_caps_free(p); }});
    app = new App();
    app->burstDone = xSemaphoreCreateBinary();
    const esp_timer_create_args_t args = {.callback = pacerCallback, .arg = nullptr, .dispatch_method = ESP_TIMER_TASK,
                                          .name = "pacer", .skip_unhandled_events = false};
    esp_timer_create(&args, &app->pacer);
    xTaskCreatePinnedToCore(controlTaskMain, "control", kControlStackBytes, nullptr, kControlPriority, nullptr, kControlCore);
}
