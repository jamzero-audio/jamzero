#pragma once

#include <cstdint>
#include <vector>

namespace jamzero::audiobus {

// Packet loss concealment of one network input (audio thread). A missing block is replaced by the last period of what was
// heard, repeated from where the sound stopped (the period is the lag whose past best matches the last 5 ms) and scaled at each
// repetition by the level change over that period (a decaying note keeps decaying, a rising one is held); the step between
// the last sample heard and the first repeated one is spread over the first 0.67 ms. Held at full
// level for 10 ms then faded out over 10 ms (ASSUMED figures, set by ear on no recording: a gap of one or two blocks is the
// case that matters). The next real block starts with a 1 ms crossfade from that continuation (from silence after a long gap).
// prepare() allocates; the rest never allocates.
class Concealer {
public:
    // Sizes the history for the rate (periods 2.5 to 25 ms) and blocks up to maxBlock frames
    void prepare(uint32_t sampleRate, uint32_t channels, uint32_t maxBlock);
    void reset() noexcept;

    // A real block: crossfaded in place from the concealment if one ran, its samples kept as history
    void onReal(float* const* channels, uint32_t frames) noexcept;
    // A missing block: writes the concealment; false when there is nothing to play (no history, or faded out)
    bool conceal(float* const* channels, uint32_t frames) noexcept;

    bool concealing() const noexcept { return concealing_; }
    uint32_t period() const noexcept { return period_; }       // lag of the last concealment, in samples
    float match() const noexcept { return match_; }            // its normalized correlation (1 = periodic)
    uint64_t concealments() const noexcept { return count_; }  // gaps concealed since prepare()

private:
    float gainAt(uint64_t t) const noexcept;
    float repeatGain(uint64_t t) const noexcept;
    float synth(uint32_t c, uint64_t t) const noexcept;
    void findPeriod() noexcept;

    uint32_t channels_ = 0;
    uint32_t mask_ = 0;
    uint32_t write_ = 0;   // next history slot
    uint32_t filled_ = 0;  // history samples written (up to its size)
    std::vector<float> history_[2];
    std::vector<float> mono_;     // scratch: the analysed stretch, channels averaged
    std::vector<float> coarse_;   // scratch: the same, decimated

    uint32_t minLag_ = 0, maxLag_ = 0, window_ = 0, decimation_ = 1;
    uint32_t hold_ = 0, fade_ = 0, crossfade_ = 0;

    bool concealing_ = false;
    bool faded_ = false;
    uint32_t base_ = 0;    // history slot the repeated period starts at
    uint32_t period_ = 0;
    uint64_t t_ = 0;       // samples concealed in this gap
    float match_ = 0.0f;
    float decay_ = 1.0f;                // level ratio over one period, at most 1
    float junction_[2] = {0.0f, 0.0f};  // per channel: the step at the gap start, faded out over junctionLen_
    uint32_t junctionLen_ = 0;
    mutable uint64_t cachedRepeat_ = 0;  // repeatGain's last repetition and its gain
    mutable float cachedGain_ = 1.0f;
    uint64_t count_ = 0;
};

}  // namespace jamzero::audiobus
