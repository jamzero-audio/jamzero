#include "esp_platform.hpp"

#include <arpa/inet.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "jamzero/config/paths.hpp"
#include "esp_cpu.h"
#include "driver/sdmmc_host.h"
#include "esp_vfs_fat.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdmmc_cmd.h"
#include "hal/cache_ll.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

// ESP32-P4 cache arbiter livelock (all revisions, confirmed by Espressif in esp-idf#19369, no fix in IDF 6.1): with the L1
// D-cache preload in "arbitrary" mode, one core spinning on a cached address while the other misses can livelock, which surfaces
// as a store/load access fault at a valid address. At boot CPU1 spins waiting for the scheduler while CPU0 fills the first task
// stacks: measured on two v3.2 boards, 28 of 60 resets panicked in ROM memset (prvInitialiseNewTask). cache_hal_init() sets
// "arbitrary" for every cache; Espressif's recommended setting is round-robin (UNTIL_FETCH_DONE) for the L1 D-cache, the L2 cache
// unchanged. Runs as a constructor: before the scheduler and the first task stacks.
__attribute__((constructor(101))) static void useRoundRobinL1DcacheArbitration() {
    cache_ll_preload_set_strategy(1, CACHE_TYPE_DATA, CACHE_LL_ID_ALL, CACHE_LL_PRELOAD_UNTIL_FETCH_DONE);
}

// FreeRTOS takes its objects from internal RAM only, and a std::mutex whose semaphore could not be made is locked through a
// wild pointer (the board reset when a mode, room or preset change came while internal RAM was short). Under kReserve bytes
// free the small ones (mutexes, semaphores, short queues; never a task's control block, which must be internal) go to PSRAM:
// the cache stays on during flash writes (CONFIG_SPIRAM_XIP_FROM_PSRAM), so nothing uses them without it
static std::atomic<uint32_t> gObjectsInPsram{0};

extern "C" void* __real_pvPortMalloc(size_t bytes);

extern "C" void* __wrap_pvPortMalloc(size_t bytes) {
    constexpr size_t kReserve = 24 * 1024, kSmall = 96;
    static_assert(sizeof(StaticSemaphore_t) <= kSmall && kSmall < sizeof(StaticTask_t));
    if (bytes <= kSmall && heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < kReserve) {
        if (void* p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) {
            gObjectsInPsram.fetch_add(1, std::memory_order_relaxed);
            return p;
        }
    }
    return __real_pvPortMalloc(bytes);
}

namespace jamzero::esp {

uint32_t rtosObjectsInPsram() noexcept { return gObjectsInPsram.load(std::memory_order_relaxed); }

uint64_t EspClock::nowNs() const noexcept { return static_cast<uint64_t>(esp_timer_get_time()) * 1000ull; }

uint64_t EspClock::cycles() const noexcept {
    // Extend the 32-bit counter: a wrap is detected when the low word goes backwards
    const uint32_t low = esp_cpu_get_cycle_count();
    uint64_t last = lastCycles_.load(std::memory_order_relaxed);
    for (;;) {
        uint64_t high = last & ~0xFFFFFFFFull;
        if (low < static_cast<uint32_t>(last)) high += 1ull << 32;
        const uint64_t next = high | low;
        if (next < last) return last;  // another core's counter is behind this one
        if (lastCycles_.compare_exchange_weak(last, next, std::memory_order_relaxed)) return next;
    }
}

namespace {

// The last accesses to the card, printed when it fails: which task did what just before
struct CardOp {
    int64_t startUs = 0;
    uint32_t durationUs = 0;
    uint64_t offset = 0;
    uint32_t bytes = 0;
    bool ok = true;
    char task[12] = {};
    char op[10] = {};
    char path[40] = {};
};
constexpr uint32_t kCardTraceSize = 64;
// 6 KB, so in PSRAM (above CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL)
std::vector<CardOp>& cardTrace() {
    static std::vector<CardOp> trace(kCardTraceSize);
    return trace;
}
uint32_t gCardTraceNext = 0;
portMUX_TYPE gCardTraceLock = portMUX_INITIALIZER_UNLOCKED;

// Times one access from its construction to its destruction; `ok` is set by the caller when it fails
struct CardScope {
    CardScope(const char* op, const std::string& path, uint64_t offset = 0, uint32_t bytes = 0)
        : op_(op), path_(path), offset_(offset), bytes_(bytes), start_(esp_timer_get_time()) {}
    ~CardScope() {
        CardOp e;
        e.startUs = start_;
        e.durationUs = static_cast<uint32_t>(esp_timer_get_time() - start_);
        e.offset = offset_;
        e.bytes = bytes_;
        e.ok = ok;
        std::snprintf(e.task, sizeof(e.task), "%s", pcTaskGetName(nullptr));
        std::snprintf(e.op, sizeof(e.op), "%s", op_);
        const size_t skip = path_.size() > sizeof(e.path) - 1 ? path_.size() - (sizeof(e.path) - 1) : 0;  // keep the file name
        std::snprintf(e.path, sizeof(e.path), "%s", path_.c_str() + skip);
        std::vector<CardOp>& trace = cardTrace();
        portENTER_CRITICAL(&gCardTraceLock);
        trace[gCardTraceNext++ % kCardTraceSize] = e;
        portEXIT_CRITICAL(&gCardTraceLock);
    }
    bool ok = true;

private:
    const char* op_;
    const std::string& path_;
    uint64_t offset_;
    uint32_t bytes_;
    int64_t start_;
};

// A recording's file, written one sector at a time; every write, flush and close goes into the trace, and the first failure
// prints it
class TracedWriter final : public config::IFileWriter {
public:
    TracedWriter(std::FILE* file, std::string path)
        : inner_(file, [](std::FILE* f) { return ::fsync(fileno(f)) == 0; }), path_(std::move(path)) {}
    bool append(const uint8_t* data, size_t size) override {
        return traced("append", 0, size, [&] { return inner_.append(data, size); });
    }
    bool overwrite(uint64_t offset, const uint8_t* data, size_t size) override {
        return traced("write", offset, size, [&] {
            for (size_t done = 0; done < size; done += kPieceBytes) {
                if (!inner_.overwrite(offset + done, data + done, std::min(kPieceBytes, size - done))) return false;
            }
            return true;
        });
    }
    bool flush() override {
        return traced("fsync", 0, 0, [&] { return inner_.flush(); });
    }
    bool close() override {
        return traced("close", 0, 0, [&] { return inner_.close(); });
    }

private:
    template <class F>
    bool traced(const char* op, uint64_t offset, size_t size, F&& run) {
        bool ok = false;
        {
            CardScope t(op, path_, offset, static_cast<uint32_t>(size));
            ok = run();
            t.ok = ok;
        }
        if (!ok && !dumped_) {
            dumped_ = true;
            dumpCardTrace("a write to the recording failed");
        }
        return ok;
    }

    // One sector per write (single-block writes, no stop command): cheap cards stopped answering after multi-block writes on
    // this board, possibly a power limitation of the card supply (ASSUMED, not measured); slower, up to 2 s per 96 KiB chunk
    static constexpr size_t kPieceBytes = 512;
    config::StdioFileWriter inner_;
    std::string path_;
    bool dumped_ = false;
};

}  // namespace

void dumpCardTrace(const char* why) {
    std::vector<CardOp>& trace = cardTrace();
    std::vector<CardOp> copy(kCardTraceSize);  // off the caller's stack
    uint32_t next = 0;
    portENTER_CRITICAL(&gCardTraceLock);
    std::copy(trace.begin(), trace.end(), copy.begin());
    next = gCardTraceNext;
    portEXIT_CRITICAL(&gCardTraceLock);
    const uint32_t count = std::min(next, kCardTraceSize);
    std::printf("  card trace (%s): the last %u accesses, oldest first; time since boot, duration\n", why, static_cast<unsigned>(count));
    for (uint32_t i = next - count; i < next; ++i) {
        const CardOp& e = copy[i % kCardTraceSize];
        std::printf("    %9.3f s %8.1f ms  %-11s %-9s %-39s off %-9llu %6u B %s\n", e.startUs / 1e6, e.durationUs / 1000.0, e.task, e.op,
                    e.path, static_cast<unsigned long long>(e.offset), static_cast<unsigned>(e.bytes), e.ok ? "" : "FAILED");
    }
}

bool PosixFileSource::resolve(const std::string& path, std::string& full, std::string* error) const {
    std::string why;
    if (!config::validatePackagePath(path, 128, &why)) {
        if (error) *error = path + ": " + why;
        return false;
    }
    full = root_ + "/" + path;
    struct stat st;
    if (::stat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        if (error) *error = path + ": not a regular file";
        return false;
    }
    return true;
}

bool PosixFileSource::fileSize(const std::string& path, uint64_t& size) {
    std::lock_guard<std::recursive_mutex> card(cardMutex_);  // never while the card is remounted
    CardScope t("size", path);
    std::string full;
    if (!resolve(path, full, nullptr)) return false;
    struct stat st;
    if (::stat(full.c_str(), &st) != 0) return false;
    size = static_cast<uint64_t>(st.st_size);
    return true;
}

bool PosixFileSource::read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) {
    std::lock_guard<std::recursive_mutex> card(cardMutex_);  // never while the card is remounted
    CardScope t("read", path, 0, static_cast<uint32_t>(maxBytes));
    std::string full;
    if (!resolve(path, full, error)) return false;
    struct stat st;
    if (::stat(full.c_str(), &st) != 0) return false;
    const uint64_t size = static_cast<uint64_t>(st.st_size);
    if (size > maxBytes) {
        if (error) *error = path + ": larger than " + std::to_string(maxBytes) + " bytes";
        return false;
    }
    std::FILE* file = std::fopen(full.c_str(), "rb");
    if (!file) {
        if (error) *error = path + ": cannot open";
        return false;
    }
    out.resize(static_cast<size_t>(size));
    const size_t got = size > 0 ? std::fread(out.data(), 1, out.size(), file) : 0;
    std::fclose(file);
    if (got != out.size()) {
        if (error) *error = path + ": short read";
        return false;
    }
    return true;
}

PosixFileSource::~PosixFileSource() { closeStream(); }

void PosixFileSource::closeStream() {
    if (stream_) std::fclose(stream_);
    stream_ = nullptr;
    streamPath_.clear();
    streamPos_ = 0;
}

bool PosixFileSource::readRange(const std::string& path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string* error) {
    std::lock_guard<std::recursive_mutex> card(cardMutex_);  // never while the card is remounted
    CardScope t("readRange", path, offset, size);
    std::lock_guard<std::mutex> lock(streamMutex_);
    if (!stream_ || streamPath_ != path) {
        closeStream();
        std::string full;
        if (!resolve(path, full, error)) return false;
        stream_ = std::fopen(full.c_str(), "rb");
        if (!stream_) {
            if (error) *error = path + ": cannot open";
            return false;
        }
        streamPath_ = path;
        streamPos_ = 0;
    }
    if (offset != streamPos_) {
        if (std::fseek(stream_, static_cast<long>(offset), SEEK_SET) != 0) {
            closeStream();
            if (error) *error = path + ": cannot seek";
            return false;
        }
        streamPos_ = offset;
    }
    out.resize(size);
    const size_t got = size > 0 ? std::fread(out.data(), 1, size, stream_) : 0;
    out.resize(got);
    streamPos_ += got;
    return true;
}

bool PosixFileSource::resolveForWrite(const std::string& path, std::string& full, std::string* error) const {
    std::string why = "this card is read-only";
    if (!writable_ || !config::validatePackagePath(path, 128, &why)) {
        if (error) *error = path + ": " + why;
        return false;
    }
    // Every folder on the way must be a folder, created when missing
    full = root_;
    ::mkdir(full.c_str(), 0775);
    size_t start = 0;
    for (size_t slash = path.find('/'); slash != std::string::npos; slash = path.find('/', start)) {
        full += "/" + path.substr(start, slash - start);
        struct stat st;
        if (::stat(full.c_str(), &st) != 0 ? ::mkdir(full.c_str(), 0775) != 0 : !S_ISDIR(st.st_mode)) {
            if (error) *error = path + ": cannot create folder";
            return false;
        }
        start = slash + 1;
    }
    full = root_ + "/" + path;
    return true;
}

void PosixFileSource::releaseStream(const std::string& path) {
    std::lock_guard<std::mutex> lock(streamMutex_);
    if (stream_ && streamPath_ == path) closeStream();
}

bool PosixFileSource::write(const std::string& path, const std::vector<uint8_t>& data, std::string* error) {
    std::lock_guard<std::recursive_mutex> card(cardMutex_);  // never while the card is remounted
    CardScope t("save", path, 0, static_cast<uint32_t>(data.size()));
    std::string full;
    if (!resolveForWrite(path, full, error)) return false;
    // Temp file then rename: an interrupted save leaves the old file (FAT renames over nothing, so the old one goes first)
    const std::string temp = full + ".tmp";
    std::FILE* f = std::fopen(temp.c_str(), "wb");
    bool ok = f != nullptr;
    if (ok && !data.empty()) ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    if (f) {
        ok = std::fflush(f) == 0 && ok;
        ok = ::fsync(fileno(f)) == 0 && ok;
        ok = std::fclose(f) == 0 && ok;
    }
    if (ok) {
        releaseStream(path);
        ::unlink(full.c_str());
        ok = ::rename(temp.c_str(), full.c_str()) == 0;
    }
    if (!ok) {
        ::unlink(temp.c_str());
        if (error) *error = path + ": write error";
    }
    return ok;
}

std::unique_ptr<config::IFileWriter> PosixFileSource::create(const std::string& path, std::string* error) {
    std::lock_guard<std::recursive_mutex> card(cardMutex_);  // never while the card is remounted
    CardScope t("create", path);
    std::string full;
    if (!resolveForWrite(path, full, error)) return nullptr;
    struct stat st;
    if (::stat(full.c_str(), &st) == 0) {
        if (error) *error = path + ": file exists";
        return nullptr;
    }
    std::FILE* f = std::fopen(full.c_str(), "wb");
    if (!f) {
        if (error) *error = path + ": cannot create";
        return nullptr;
    }
    std::setvbuf(f, nullptr, _IONBF, 0);  // the recorder writes whole 4 KiB blocks: no copy through a small stdio buffer
    return std::make_unique<TracedWriter>(f, path);
}

std::unique_ptr<config::IFileWriter> PosixFileSource::reopen(const std::string& path, std::string* error) {
    std::lock_guard<std::recursive_mutex> card(cardMutex_);  // never while the card is remounted
    CardScope t("reopen", path);
    std::string full;
    if (!writable_) {
        if (error) *error = path + ": this card is read-only";
        return nullptr;
    }
    if (!resolve(path, full, error)) return nullptr;
    std::FILE* f = std::fopen(full.c_str(), "r+b");
    if (!f) {
        if (error) *error = path + ": cannot open";
        return nullptr;
    }
    std::setvbuf(f, nullptr, _IONBF, 0);  // the recorder writes whole 4 KiB blocks: no copy through a small stdio buffer
    return std::make_unique<TracedWriter>(f, path);
}

bool PosixFileSource::remove(const std::string& path, std::string* error) {
    std::lock_guard<std::recursive_mutex> card(cardMutex_);  // never while the card is remounted
    CardScope t("delete", path);
    std::string full;
    if (!writable_) {
        if (error) *error = path + ": this card is read-only";
        return false;
    }
    if (!resolve(path, full, error)) return false;
    releaseStream(path);
    if (::unlink(full.c_str()) != 0) {
        if (error) *error = path + ": cannot delete";
        return false;
    }
    return true;
}

bool PosixFileSource::rename(const std::string& from, const std::string& to, std::string* error) {
    std::lock_guard<std::recursive_mutex> card(cardMutex_);  // never while the card is remounted
    CardScope t("rename", from);
    std::string source;
    std::string target;
    if (!resolve(from, source, error) || !resolveForWrite(to, target, error)) return false;
    struct stat st;
    if (::stat(target.c_str(), &st) == 0) {
        if (error) *error = to + ": file exists";
        return false;
    }
    releaseStream(from);
    if (::rename(source.c_str(), target.c_str()) != 0) {
        if (error) *error = from + ": cannot rename";
        return false;
    }
    return true;
}

bool PosixFileSource::list(const std::string& dir, std::vector<std::string>& names, std::string* error) {
    return listEntries(dir, false, names, error);
}

bool PosixFileSource::listFolders(const std::string& dir, std::vector<std::string>& names, std::string* error) {
    return listEntries(dir, true, names, error);
}

bool PosixFileSource::listEntries(const std::string& dir, bool folders, std::vector<std::string>& names, std::string* error) {
    std::lock_guard<std::recursive_mutex> card(cardMutex_);  // never while the card is remounted
    CardScope t(folders ? "folders" : "list", dir);
    names.clear();
    std::string why;
    if (!dir.empty() && !config::validatePackagePath(dir, 128, &why)) {
        if (error) *error = dir + ": " + why;
        return false;
    }
    const std::string base = dir.empty() ? root_ : root_ + "/" + dir;
    DIR* d = ::opendir(base.c_str());
    if (!d) {
        if (error) *error = dir + ": folder not found";
        return false;
    }
    while (const dirent* entry = ::readdir(d)) {
        const std::string name = entry->d_name;
        const std::string relative = dir.empty() ? name : dir + "/" + name;
        struct stat st;
        if (::stat((root_ + "/" + relative).c_str(), &st) != 0 || (folders ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode))) continue;
        if (name.empty() || name.front() == '.') continue;
        if (config::validatePackagePath(relative, 128, nullptr)) names.push_back(name);
    }
    ::closedir(d);
    std::sort(names.begin(), names.end());
    return true;
}

SineInput::SineInput(uint32_t channels, float frequencyHz, float amplitude, uint32_t sampleRate)
    : channels_(channels), step_(2.0f * 3.14159265f * frequencyHz / static_cast<float>(sampleRate)), amplitude_(amplitude) {}

void SineInput::read(AudioBlock& out) noexcept {
    for (uint32_t i = 0; i < out.frames; ++i) {
        const float v = amplitude_ * std::sin(phase_);
        phase_ += step_;
        if (phase_ > 6.28318531f) phase_ -= 6.28318531f;
        for (uint32_t c = 0; c < out.channelCount && c < channels_; ++c) out.channels[c][i] = v;
    }
}

void MeterInput::read(AudioBlock& out) noexcept {
    const uint32_t t0 = esp_cpu_get_cycle_count();
    inner_.read(out);
    lastReadCycles_ = esp_cpu_get_cycle_count() - t0;
    double sum = 0.0;
    for (uint32_t c = 0; c < out.channelCount && c < 2; ++c) {
        float peak = peak_[c].load(std::memory_order_relaxed);
        for (uint32_t i = 0; i < out.frames; ++i) {
            const float v = out.channels[c][i];
            peak = std::fmax(peak, std::fabs(v));
            if (c == 0) sum += static_cast<double>(v) * v;
        }
        peak_[c].store(peak, std::memory_order_relaxed);
    }
    sumSquares_.store(sumSquares_.load(std::memory_order_relaxed) + sum, std::memory_order_relaxed);
    frames_.fetch_add(out.frames, std::memory_order_release);
}

MeterInput::Window MeterInput::takeWindow() noexcept {
    Window w;
    w.frames = frames_.exchange(0, std::memory_order_acquire);
    const double sum = sumSquares_.exchange(0.0, std::memory_order_relaxed);
    for (int c = 0; c < 2; ++c) w.peak[c] = peak_[c].exchange(0.0f, std::memory_order_relaxed);
    w.rms = w.frames ? static_cast<float>(std::sqrt(sum / static_cast<double>(w.frames))) : 0.0f;
    return w;
}

void MeterOutput::enableOnsets(float threshold, uint32_t holdoffFrames, uint32_t sampleRate) noexcept {
    onsetHoldoff_ = holdoffFrames;
    onsetRate_ = sampleRate;
    onsetQuiet_ = 0;
    onsetThreshold_.store(threshold, std::memory_order_release);
}

void MeterOutput::write(const ConstAudioBlock& in) noexcept {
    float peak = peak_.load(std::memory_order_relaxed);
    uint64_t h = hash_.load(std::memory_order_relaxed);
    for (uint32_t c = 0; c < in.channelCount; ++c) {
        for (uint32_t i = 0; i < in.frames; ++i) {
            const float v = in.channels[c][i];
            peak = std::fmax(peak, std::fabs(v));
            uint32_t bits;
            std::memcpy(&bits, &v, sizeof(bits));
            h = (h ^ bits) * 1099511628211ull;
        }
    }
    uint64_t up = 0;
    if (in.channelCount > 0) {
        float last = last_;
        for (uint32_t i = 0; i < in.frames; ++i) {
            const float v = in.channels[0][i];
            if (last <= 0.0f && v > 0.0f) ++up;
            last = v;
        }
        last_ = last;
    }
    crossings_.fetch_add(up, std::memory_order_relaxed);
    const float threshold = onsetThreshold_.load(std::memory_order_relaxed);
    if (threshold > 0.0f && in.channelCount > 0) {
        const int64_t t0 = esp_timer_get_time();
        for (uint32_t i = 0; i < in.frames; ++i) {
            if (std::fabs(in.channels[0][i]) < threshold) {
                ++onsetQuiet_;
                continue;
            }
            const uint32_t n = onsetCount_.load(std::memory_order_relaxed);
            if (onsetQuiet_ >= onsetHoldoff_ && n < kMaxOnsets) {
                onsets_[n] = t0 + static_cast<int64_t>(i) * 1000000 / onsetRate_;
                onsetCount_.store(n + 1, std::memory_order_release);
            }
            onsetQuiet_ = 0;
        }
    }
    peak_.store(peak, std::memory_order_relaxed);
    hash_.store(h, std::memory_order_relaxed);
    frames_.fetch_add(in.frames, std::memory_order_relaxed);
    if (downstream_) {
        const uint32_t t0 = esp_cpu_get_cycle_count();
        downstream_->write(in);
        lastWriteCycles_ = esp_cpu_get_cycle_count() - t0;
    }
}

namespace {

constexpr EventBits_t kLinkBit = BIT0;
constexpr EventBits_t kAddressBit = BIT1;

struct EthState {
    EventGroupHandle_t events = nullptr;
    EthernetInfo* info = nullptr;
    esp_netif_t* netif = nullptr;
};
EthState gEth;
// 0: not known yet, 1: up, 2: down (written by the Ethernet events, read from the network thread)
std::atomic<int> gLinkState{0};
std::atomic<int64_t> gEthStartUs{0};

void ethEvent(void*, esp_event_base_t, int32_t id, void* data) {
    if (id == ETHERNET_EVENT_CONNECTED) {
        esp_eth_handle_t handle = *static_cast<esp_eth_handle_t*>(data);
        esp_eth_ioctl(handle, ETH_CMD_G_MAC_ADDR, gEth.info->mac);
        gEth.info->linkUp = true;
        gLinkState.store(1);
        // IPv6: the link-local address first, then SLAAC takes the routers' prefixes (CONFIG_LWIP_IPV6_AUTOCONFIG)
        if (gEth.netif) esp_netif_create_ip6_linklocal(gEth.netif);
        xEventGroupSetBits(gEth.events, kLinkBit);
    } else if (id == ETHERNET_EVENT_DISCONNECTED) {
        gEth.info->linkUp = false;
        gLinkState.store(2);
        xEventGroupClearBits(gEth.events, kLinkBit);
    }
}

void ipEvent(void*, esp_event_base_t, int32_t, void* data) {
    const auto* got = static_cast<ip_event_got_ip_t*>(data);
    gEth.info->ipv4 = ntohl(got->ip_info.ip.addr);
    gEth.info->gateway = ntohl(got->ip_info.gw.addr);
    gEth.info->hasAddress = true;
    xEventGroupSetBits(gEth.events, kAddressBit);
}

}  // namespace

namespace {
// The mounted card, for remountSdCard
std::string gSdMountPoint;
sdmmc_card_t* gSdCard = nullptr;
sd_pwr_ctrl_handle_t gSdPower = nullptr;
}  // namespace

bool PosixFileSource::remount(const std::function<bool()>& mount) {
    std::lock_guard<std::recursive_mutex> card(cardMutex_);
    static const std::string kWholeCard = "(whole card)";
    CardScope t("remount", kWholeCard);
    {
        std::lock_guard<std::mutex> lock(streamMutex_);
        closeStream();
    }
    return mount();
}

namespace {

// CLK, CMD, D0-D3 of the card slot
constexpr gpio_num_t kSdLines[] = {GPIO_NUM_43, GPIO_NUM_44, GPIO_NUM_39, GPIO_NUM_40, GPIO_NUM_41, GPIO_NUM_42};
// The card's supply: ESP_3V3 through a P-MOSFET (Q1) whose gate is GPIO45, pulled down (on) by 10 kohm
constexpr gpio_num_t kSdPowerPin = GPIO_NUM_45;

// Switches the card's supply on or off
void setSdCardPower(bool on) {
    gpio_set_direction(kSdPowerPin, GPIO_MODE_OUTPUT);
    gpio_set_level(kSdPowerPin, on ? 0 : 1);
}

// Runs a card mount or unmount on a task of its own and waits for it. ESP-IDF 6.1 deletes the SDMMC controller's mutex while it
// still holds it (sd_host_del_sdmmc_controller: every failed mount and every unmount). FreeRTOS then counts
// one mutex held by the calling task for good, and a task that holds one never gives an inherited priority back: the control task
// stayed at the network task's priority or above, and each status line cut the room's audio. Here the count dies with the task
bool runCardTask(const std::function<bool()>& work) {
    struct Job {
        const std::function<bool()>* work;
        SemaphoreHandle_t done;
        bool ok;
    };
    StaticSemaphore_t storage;
    Job job{&work, xSemaphoreCreateBinaryStatic(&storage), false};
    const auto body = [](void* arg) {
        auto* j = static_cast<Job*>(arg);
        j->ok = (*j->work)();
        xSemaphoreGive(j->done);
        vTaskDelete(nullptr);
    };
    if (xTaskCreatePinnedToCore(body, "sd-mount", 8192, &job, uxTaskPriorityGet(nullptr), nullptr, xPortGetCoreID()) != pdPASS) {
        std::printf("  microSD: no memory for the mount task, mounting on the calling one\n");
        job.ok = work();
    } else {
        xSemaphoreTake(job.done, portMAX_DELAY);
    }
    vSemaphoreDelete(job.done);
    return job.ok;
}

bool mountCardHere(const char* mountPoint, SdCardInfo& info, std::string* error);

bool remountCardHere(SdCardInfo& info, std::string* error) {
    if (!gSdCard) {
        if (error) *error = "no card mounted";
        return false;
    }
    esp_vfs_fat_sdcard_unmount(gSdMountPoint.c_str(), gSdCard);
    gSdCard = nullptr;
    if (gSdPower) sd_pwr_ctrl_del_on_chip_ldo(gSdPower);
    gSdPower = nullptr;
    // A card stuck in its receive state only comes back after a power cycle: switch its supply off, hold the lines low so
    // they do not feed it, then on again
    for (const gpio_num_t pin : kSdLines) {
        gpio_reset_pin(pin);
        gpio_set_direction(pin, GPIO_MODE_OUTPUT);
        gpio_set_level(pin, 0);
    }
    setSdCardPower(false);
    vTaskDelay(pdMS_TO_TICKS(300));  // ASSUMED long enough for the 10 uF on the card's supply to drain
    setSdCardPower(true);
    for (const gpio_num_t pin : kSdLines) gpio_reset_pin(pin);
    vTaskDelay(pdMS_TO_TICKS(50));
    const std::string mountPoint = gSdMountPoint;
    return mountCardHere(mountPoint.c_str(), info, error);
}

bool mountCardHere(const char* mountPoint, SdCardInfo& info, std::string* error) {
    const auto fail = [&](const char* what, esp_err_t err) {
        if (error) *error = std::string(what) + ": " + esp_err_to_name(err);
        return false;
    };
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();  // slot 0
    // 5 MHz, not the default 20: at 20 and 10 MHz cards lost a command response sooner (still seen at 5 MHz, cause not
    // found). Recording needs 0.3 MB/s, 4-bit at 5 MHz carries about 2.5 MB/s
    host.max_freq_khz = 5000;
    setSdCardPower(true);
    // A transfer from a buffer the SDMMC DMA cannot reach (the recorder's chunk is in PSRAM) goes through this buffer, allocated
    // once: otherwise the driver allocates internal DMA memory for every write, which failed once internal RAM ran low
    static void* dmaBuffer = heap_caps_aligned_alloc(64, 8192, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    host.dma_aligned_buffer = dmaBuffer;
    // The P4's LDO channel 4 powers the slot's IO bank and the board's 51 kohm pull-ups on CMD and D0-D3
    sd_pwr_ctrl_ldo_config_t ldo = {};
    ldo.ldo_chan_id = 4;
    sd_pwr_ctrl_handle_t power = nullptr;
    if (const esp_err_t err = sd_pwr_ctrl_new_on_chip_ldo(&ldo, &power); err != ESP_OK) return fail("SD power (LDO 4)", err);
    host.pwr_ctrl_handle = power;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = GPIO_NUM_43;
    slot.cmd = GPIO_NUM_44;
    slot.d0 = GPIO_NUM_39;
    slot.d1 = GPIO_NUM_40;
    slot.d2 = GPIO_NUM_41;
    slot.d3 = GPIO_NUM_42;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    esp_vfs_fat_sdmmc_mount_config_t mount = {};
    mount.format_if_mount_failed = false;  // the user's card: never erase it
    mount.max_files = 8;
    mount.allocation_unit_size = 16 * 1024;
    sdmmc_card_t* card = nullptr;
    if (const esp_err_t err = esp_vfs_fat_sdmmc_mount(mountPoint, &host, &slot, &mount, &card); err != ESP_OK) {
        sd_pwr_ctrl_del_on_chip_ldo(power);
        return fail(err == ESP_FAIL ? "SD mount (no FAT file system?)" : "SD card", err);
    }
    gSdMountPoint = mountPoint;
    gSdCard = card;
    gSdPower = power;
    info.name = card->cid.name;
    info.bytes = static_cast<uint64_t>(card->csd.capacity) * card->csd.sector_size;
    info.clockKhz = card->real_freq_khz;
    info.busWidth = card->log_bus_width == 2 ? 4 : (card->log_bus_width == 3 ? 8 : 1);
    return true;
}

}  // namespace

bool mountSdCard(const char* mountPoint, SdCardInfo& info, std::string* error) {
    return runCardTask([&] { return mountCardHere(mountPoint, info, error); });
}

bool remountSdCard(SdCardInfo& info, std::string* error) {
    return runCardTask([&] { return remountCardHere(info, error); });
}

bool ethernetLinkUp() {
    const int state = gLinkState.load();
    if (state != 0) return state == 1;
    // No event yet: a PHY with a cable negotiates within about 2 s (ASSUMED 3 s of margin)
    const int64_t start = gEthStartUs.load();
    return start == 0 || esp_timer_get_time() - start < 3000000;
}

bool waitEthernetAddress(uint32_t timeoutMs, EthernetInfo& info) {
    if (gEth.events == nullptr) return false;
    const int64_t end = esp_timer_get_time() + static_cast<int64_t>(timeoutMs) * 1000;
    while (esp_timer_get_time() < end) {
        if (xEventGroupWaitBits(gEth.events, kAddressBit, pdFALSE, pdTRUE, pdMS_TO_TICKS(100)) & kAddressBit) return true;
        if (refreshEthernetAddress(info)) return true;  // a link-local address raises no event
    }
    return false;
}

size_t ethernetGlobalIpv6(uint8_t out[][16], size_t max) {
    if (gEth.netif == nullptr) return 0;
    esp_ip6_addr_t all[LWIP_IPV6_NUM_ADDRESSES];
    const int n = esp_netif_get_all_ip6(gEth.netif, all);
    size_t k = 0;
    for (int i = 0; i < n && k < max; ++i) {
        if (esp_netif_ip6_get_addr_type(&all[i]) != ESP_IP6_ADDR_IS_GLOBAL) continue;
        std::memcpy(out[k++], all[i].addr, 16);
    }
    return k;
}

bool refreshEthernetAddress(EthernetInfo& info) {
    esp_netif_ip_info_t ip = {};
    if (gEth.netif == nullptr || esp_netif_get_ip_info(gEth.netif, &ip) != ESP_OK || ip.ip.addr == 0) return false;
    info.ipv4 = ntohl(ip.ip.addr);
    info.gateway = ntohl(ip.gw.addr);
    info.hasAddress = true;
    return true;
}

bool startEthernet(uint32_t timeoutMs, EthernetInfo& info, uint32_t staticIp) {
    gEth.events = xEventGroupCreate();
    gEth.info = &info;
    if (esp_netif_init() != ESP_OK) return false;
    if (esp_event_loop_create_default() != ESP_OK) return false;

    eth_mac_config_t macConfig = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phyConfig = ETH_PHY_DEFAULT_CONFIG();
    phyConfig.phy_addr = 1;
    phyConfig.reset_gpio_num = 51;

    eth_esp32_emac_config_t emac = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac.smi_gpio.mdc_num = 31;
    emac.smi_gpio.mdio_num = 52;
    emac.interface = EMAC_DATA_INTERFACE_RMII;
    emac.clock_config.rmii.clock_mode = EMAC_CLK_EXT_IN;
    emac.clock_config.rmii.clock_gpio = 50;
#if SOC_EMAC_USE_MULTI_IO_MUX
    emac.emac_dataif_gpio.rmii.tx_en_num = 49;
    emac.emac_dataif_gpio.rmii.txd0_num = 34;
    emac.emac_dataif_gpio.rmii.txd1_num = 35;
    emac.emac_dataif_gpio.rmii.crs_dv_num = 28;
    emac.emac_dataif_gpio.rmii.rxd0_num = 29;
    emac.emac_dataif_gpio.rmii.rxd1_num = 30;
#endif

    esp_eth_mac_t* mac = esp_eth_mac_new_esp32(&emac, &macConfig);
    esp_eth_phy_t* phy = esp_eth_phy_new_generic(&phyConfig);
    if (mac == nullptr || phy == nullptr) return false;
    esp_eth_handle_t handle = nullptr;
    esp_eth_config_t config = ETH_DEFAULT_CONFIG(mac, phy);
    if (esp_eth_driver_install(&config, &handle) != ESP_OK) return false;

    esp_netif_config_t netifConfig = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t* netif = esp_netif_new(&netifConfig);
    if (netif == nullptr) return false;
    gEth.netif = netif;
    if (esp_netif_attach(netif, esp_eth_new_netif_glue(handle)) != ESP_OK) return false;
    if (staticIp != 0) {
        esp_netif_dhcpc_stop(netif);
        esp_netif_ip_info_t ip = {};
        ip.ip.addr = htonl(staticIp);
        ip.netmask.addr = htonl(0xFFFFFF00u);
        if (esp_netif_set_ip_info(netif, &ip) != ESP_OK) return false;
    }
    if (esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &ethEvent, nullptr) != ESP_OK) return false;
    if (esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &ipEvent, nullptr) != ESP_OK) return false;
    if (esp_eth_start(handle) != ESP_OK) return false;
    gEthStartUs.store(esp_timer_get_time());

    if (staticIp != 0) {
        const EventBits_t bits = xEventGroupWaitBits(gEth.events, kLinkBit, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeoutMs));
        if ((bits & kLinkBit) == 0) return false;
        info.ipv4 = staticIp;
        info.hasAddress = true;
        return true;
    }
    // A DHCP lease raises the address event; a link-local (AutoIP) address may not, so the interface is also polled
    const int64_t end = esp_timer_get_time() + static_cast<int64_t>(timeoutMs) * 1000;
    while (esp_timer_get_time() < end) {
        if (xEventGroupWaitBits(gEth.events, kAddressBit, pdFALSE, pdTRUE, pdMS_TO_TICKS(100)) & kAddressBit) return true;
        esp_netif_ip_info_t ip = {};
        if (esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr != 0) {
            info.ipv4 = ntohl(ip.ip.addr);
            info.gateway = ntohl(ip.gw.addr);
            info.hasAddress = true;
            return true;
        }
    }
    return false;
}

namespace {
constexpr const char* kNvsNamespace = "jamzero";
constexpr const char* kNvsKey = "settings";
}  // namespace

NvsSettingsStore::NvsSettingsStore() {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // A partition written by another layout: start again empty (nothing else lives there)
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    ready_ = err == ESP_OK;
    if (!ready_) std::printf("  settings: NVS unavailable (%d), nothing will be remembered\n", static_cast<int>(err));
}

bool NvsSettingsStore::load(node::SavedSettings& out) {
    if (!ready_) return false;
    nvs_handle_t h;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &h) != ESP_OK) return false;
    size_t size = 0;
    bool ok = false;
    if (nvs_get_str(h, kNvsKey, nullptr, &size) == ESP_OK && size > 0 && size <= 16384) {
        std::string text(size, '\0');
        if (nvs_get_str(h, kNvsKey, text.data(), &size) == ESP_OK) {
            text.resize(size > 0 ? size - 1 : 0);  // the stored terminator
            ok = node::decodeSettings(text, out);
        }
    }
    nvs_close(h);
    return ok;
}

bool NvsSettingsStore::save(const node::SavedSettings& settings) {
    if (!ready_) return false;
    nvs_handle_t h;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
    const std::string text = node::encodeSettings(settings);
    const bool ok = nvs_set_str(h, kNvsKey, text.c_str()) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

}  // namespace jamzero::esp
