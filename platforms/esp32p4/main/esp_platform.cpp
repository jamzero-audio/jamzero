#include "esp_platform.hpp"

#include <sys/stat.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#include "audionode/config/paths.hpp"
#include "esp_cpu.h"
#include "esp_timer.h"

namespace audionode::esp {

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
    std::string full;
    if (!resolve(path, full, nullptr)) return false;
    struct stat st;
    if (::stat(full.c_str(), &st) != 0) return false;
    size = static_cast<uint64_t>(st.st_size);
    return true;
}

bool PosixFileSource::read(const std::string& path, uint64_t maxBytes, std::vector<uint8_t>& out, std::string* error) {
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
    peak_.store(peak, std::memory_order_relaxed);
    hash_.store(h, std::memory_order_relaxed);
    frames_.fetch_add(in.frames, std::memory_order_relaxed);
}

}  // namespace audionode::esp
