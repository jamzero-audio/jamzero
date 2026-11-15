#include "audionode/tuner/tuner_engine.hpp"

#include <algorithm>
#include <cmath>

namespace audionode::tuner {

namespace {

constexpr uint32_t kRingFrames = 8192;     // 170 ms at 48 kHz: the service thread runs every few ms
constexpr int kHoldAnalyses = 10;          // a note stays on screen for about 0.4 s after the sound stops
constexpr float kNoteHysteresis = 0.58f;   // semitones: the displayed note changes only past this distance from it
constexpr float kCentsSmoothing = 0.6f;    // weight of the newest analysis

float median3(float a, float b, float c) { return std::max(std::min(a, b), std::min(std::max(a, b), c)); }

}  // namespace

float frequencyToMidi(float frequencyHz, float referenceHz) noexcept {
    return 69.0f + 12.0f * std::log2(frequencyHz / referenceHz);
}

bool TunerEngine::prepare(uint32_t sampleRate, float referenceHz) {
    PitchConfig config;
    config.sampleRate = sampleRate;
    if (!detector_.prepare(config) || !(referenceHz > 100.0f)) return false;
    referenceHz_ = referenceHz;
    ring_.assign(kRingFrames, 0.0f);
    mask_ = kRingFrames - 1;
    writeIndex_.store(0);
    readIndex_.store(0);
    resetReading();
    return true;
}

void TunerEngine::setActive(bool active) {
    if (active) resetRequested_.store(true, std::memory_order_release);
    active_.store(active, std::memory_order_release);
}

void TunerEngine::push(const float* samples, uint32_t count) noexcept {
    if (!active_.load(std::memory_order_acquire) || ring_.empty()) return;
    const uint32_t w = writeIndex_.load(std::memory_order_relaxed);
    const uint32_t r = readIndex_.load(std::memory_order_acquire);
    if (w - r + count > kRingFrames) {
        overrun_.store(true, std::memory_order_relaxed);
        overruns_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    for (uint32_t i = 0; i < count; ++i) ring_[(w + i) & mask_] = samples[i];
    writeIndex_.store(w + count, std::memory_order_release);
}

void TunerEngine::resetReading() {
    reading_ = {};
    recentCount_ = 0;
    misses_ = 0;
    hasNote_ = false;
    smoothCents_ = 0.0f;
}

bool TunerEngine::service(TunerReading& reading) {
    if (ring_.empty()) return false;
    bool changed = false;
    if (resetRequested_.exchange(false, std::memory_order_acq_rel) || overrun_.exchange(false, std::memory_order_relaxed)) {
        detector_.reset();
        changed = reading_.voiced;
        resetReading();
    }
    if (!active_.load(std::memory_order_acquire)) {
        readIndex_.store(writeIndex_.load(std::memory_order_acquire), std::memory_order_release);
        reading = reading_;
        return changed;
    }

    float chunk[256];
    for (;;) {
        const uint32_t r = readIndex_.load(std::memory_order_relaxed);
        const uint32_t available = writeIndex_.load(std::memory_order_acquire) - r;
        if (available == 0) break;
        const uint32_t n = std::min<uint32_t>(available, 256);
        for (uint32_t i = 0; i < n; ++i) chunk[i] = ring_[(r + i) & mask_];
        readIndex_.store(r + n, std::memory_order_release);
        size_t offset = 0;
        while (offset < n) {
            bool ready = false;
            offset += detector_.push(chunk + offset, n - offset, ready);
            if (ready && update(detector_.result())) changed = true;
        }
    }
    reading = reading_;
    return changed;
}

bool TunerEngine::update(const PitchResult& result) {
    const TunerReading before = reading_;
    if (!result.voiced) {
        // Short gaps (a decaying note, a pick noise) keep the last reading; a long one clears it
        if (++misses_ >= kHoldAnalyses) {
            recentCount_ = 0;
            hasNote_ = false;
            reading_.voiced = false;
        }
        return reading_ != before;
    }
    misses_ = 0;

    // The median of three analyses rejects a single wrong one (pick attack, octave slip)
    const float midi = frequencyToMidi(result.frequencyHz, referenceHz_);
    recent_[recentCount_ % 3] = midi;
    ++recentCount_;
    if (recentCount_ < 2) return false;  // wait for a second analysis before showing anything
    const float m = recentCount_ >= 3 ? median3(recent_[0], recent_[1], recent_[2]) : 0.5f * (recent_[0] + recent_[1]);

    // The note sticks until the pitch is clearly closer to its neighbour, so the display does not flicker between two notes
    int note = static_cast<int>(std::lround(m));
    if (hasNote_ && std::fabs(m - static_cast<float>(stickyNote_)) < kNoteHysteresis) note = stickyNote_;
    const float cents = (m - static_cast<float>(note)) * 100.0f;
    smoothCents_ = hasNote_ && note == stickyNote_ && before.voiced ? smoothCents_ + kCentsSmoothing * (cents - smoothCents_) : cents;
    stickyNote_ = note;
    hasNote_ = true;

    const float shown = std::clamp(std::round(smoothCents_ * 10.0f) / 10.0f, -50.0f, 50.0f);
    reading_.voiced = true;
    reading_.note = ((note % 12) + 12) % 12;
    reading_.octave = static_cast<int>(std::floor(static_cast<float>(note) / 12.0f)) - 1;
    reading_.cents = shown;
    reading_.frequencyHz = referenceHz_ * std::exp2((static_cast<float>(note) + shown / 100.0f - 69.0f) / 12.0f);
    return reading_ != before;
}

}  // namespace audionode::tuner
