#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "audionode/tuner/pitch_detector.hpp"

namespace audionode::tuner {

// What the tuner screen shows: the nearest note and how far the string is from it
struct TunerReading {
    bool voiced = false;
    int note = 0;              // 0..11, C = 0
    int octave = 0;            // scientific pitch notation, A4 = 440 Hz
    float cents = 0.0f;        // -50..50, negative = flat
    float frequencyHz = 0.0f;  // frequency of the note itself with the detune applied

    bool operator==(const TunerReading& o) const noexcept {
        return voiced == o.voiced && note == o.note && octave == o.octave && cents == o.cents && frequencyHz == o.frequencyHz;
    }
    bool operator!=(const TunerReading& o) const noexcept { return !(*this == o); }
};

// Fractional MIDI note of a frequency (69 = A4)
float frequencyToMidi(float frequencyHz, float referenceHz) noexcept;

// Guitar tuner: the audio thread hands over captured samples, the service thread finds the pitch and turns it into a note.
//   audio thread:   push()                     (a ring write, only while the tuner is on)
//   control thread: setActive(), service()
class TunerEngine {
public:
    // Allocates the ring and the detector; false for an unsupported sample rate
    bool prepare(uint32_t sampleRate, float referenceHz = 440.0f);

    // Control thread: starts or stops listening; starting forgets earlier audio and readings
    void setActive(bool active);
    bool active() const noexcept { return active_.load(std::memory_order_acquire); }

    // Audio thread: no allocation, no lock; samples are dropped when the service thread falls behind
    void push(const float* samples, uint32_t count) noexcept;

    // Control thread: analyses what was pushed; true when `reading` changed
    bool service(TunerReading& reading);

    uint64_t overruns() const noexcept { return overruns_.load(std::memory_order_relaxed); }
    float referenceHz() const noexcept { return referenceHz_; }

private:
    // Feeds one analysis into the note logic; true when the reading changed
    bool update(const PitchResult& result);
    void resetReading();

    PitchDetector detector_;
    float referenceHz_ = 440.0f;

    std::vector<float> ring_;
    uint32_t mask_ = 0;
    std::atomic<uint32_t> writeIndex_{0};
    std::atomic<uint32_t> readIndex_{0};
    std::atomic<bool> active_{false};
    std::atomic<bool> resetRequested_{false};
    std::atomic<bool> overrun_{false};
    std::atomic<uint64_t> overruns_{0};

    // Note logic (control thread only)
    TunerReading reading_;
    float recent_[3] = {};
    int recentCount_ = 0;
    int misses_ = 0;
    int stickyNote_ = 0;
    bool hasNote_ = false;
    float smoothCents_ = 0.0f;
};

}  // namespace audionode::tuner
