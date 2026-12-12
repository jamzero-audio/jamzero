#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

#include "jamzero/audio_processor.hpp"

namespace jamzero::dsp {

// Noise reduction that never turns the level down: while the signal is quiet it cancels mains hum (the signal minus itself
// one mains period earlier, so the hum and all its harmonics cancel) and a sliding low-pass takes the treble away; the
// low-pass opens at once on a fast change (a pick attack) and closes slowly. The algorithm of the FIR amp profiles'
// noise gate, which FirAmp runs through this class.
class NoiseReducerCore {
public:
    // Scales of what the two detectors see, and the constants per sample at 44.1 kHz
    struct Settings {
        float level = 0.0f;  // the hum canceller's level detector
        float diff = 0.0f;   // the low-pass's change detector
        float rate = 1.0f;   // 44100 / sample rate
        uint32_t block = 64; // samples between two limits of the hum detector (64 at 44.1 kHz)
    };

    static constexpr float kOne = 1.0f - 1.0f / 8388608.0f;  // largest value of the detectors
    static constexpr float kFloor = 1.0f / 2048.0f;          // lowest coefficient of the sliding low-pass (3.4 Hz)
    static constexpr float kDead = 1.0f / 1024.0f;           // level under which the hum detector sees nothing

    // Settings for a sensitivity (the scale of both detectors: larger opens more easily) at a sample rate
    static Settings settingsFor(double sensitivity, uint32_t sampleRate) noexcept;

    // Not real-time: a hum memory of `periodSamples`, at most `capacity` (so a later change of period does not allocate)
    void allocate(size_t capacity, size_t periodSamples);
    // Audio thread: a new mains period, at most the capacity; the memory is cleared
    void setPeriod(size_t periodSamples) noexcept;
    size_t period() const noexcept { return period_; }
    size_t capacity() const noexcept { return hum_.size(); }
    // Back to closed and empty
    void clear() noexcept;

    float run(const Settings& s, float x) noexcept {
        if (count_ == 0) detector_ = held_;
        count_ = count_ + 1 >= s.block ? 0 : count_ + 1;
        held_ = std::min(detector_, kOne);

        // Hum canceller: while the level is low the signal is replaced by (signal - signal one period earlier) / 2
        const float level = std::clamp(std::fabs(s.level * x) - kDead, 0.0f, kOne);
        detector_ += s.rate * (level * 0.25f - held_ * (1.0f / 512.0f));
        const float open = std::min(2.0f * detector_, kOne);
        const float earlier = hum_[pos_];
        hum_[pos_] = x;
        pos_ = pos_ + 1 == period_ ? 0 : pos_ + 1;
        const float m = 0.5f * (x * (1.0f + open) - earlier * (1.0f - open));

        // Sliding low-pass: two one-poles whose coefficient rises with the sample-to-sample difference and falls as 1 / time
        const float d = std::min(std::fabs(s.diff * (m - prev_)), kOne);
        prev_ = m;
        coef_ *= 1.0f - s.rate * coef_ * (1.0f / 64.0f) + 64.0f * d;
        coef_ = std::clamp(coef_, kFloor, kOne);
        const float c = s.rate * coef_ / (1.0f - (1.0f - s.rate) * coef_);  // the same corner at this sample rate
        low1_ += c * (m - low1_);
        low2_ += c * (low1_ - low2_);
        return low2_;
    }

private:
    std::vector<float> hum_;
    size_t period_ = 1;
    size_t pos_ = 0;
    uint32_t count_ = 0;
    float detector_ = 0.0f, held_ = 0.0f, prev_ = 0.0f, coef_ = kFloor, low1_ = 0.0f, low2_ = 0.0f;
};

struct NoiseReducerParams {
    float reduction = 6.0f;  // 0..10 (6: ASSUMED, to be set by ear): 0 = off, higher = a higher level counts as quiet
    float mainsHz = 50.0f;   // 50 or 60: the period of the hum cancelled
};

// The chain's noise reduction (in front of the effects and the amp). The level under which it acts follows the reduction
// knob and the gain of what comes after it (setFollowingGainDb): the more a quiet signal is amplified downstream, the more
// of it is treated as noise. Mono: the first channel, copied to the others.
class NoiseReducer final : public AudioProcessor {
public:
    // Knob 0..10 -> the FIR profiles' noise gate law; reference gain of the following stages, and dB of threshold per dB
    // of gain above it (ASSUMED: a guess, to be set by ear on the board)
    static constexpr float kReferenceGainDb = 24.0f;
    static constexpr float kGainFollow = 0.5f;
    static constexpr float kMaxFollowDb = 24.0f;

    void prepare(uint32_t sampleRate, uint32_t maxBlockSize) override;
    void process(const ConstAudioBlock& input, AudioBlock& output) noexcept override;
    void reset() noexcept override;

    // Control thread; taken at the next block
    void setParams(const NoiseReducerParams& params) noexcept;
    // Audio thread, between two blocks: the gain of the stages after the reducer for a quiet signal (dB)
    void setFollowingGainDb(float db) noexcept { followingDb_ = db; }

    // The detectors' sensitivity for a knob position and a following gain (1 = the FIR law's unit)
    static double sensitivity(float reduction, float followingGainDb) noexcept;

private:
    void update() noexcept;

    NoiseReducerCore core_;
    NoiseReducerCore::Settings s_;
    std::atomic<float> reduction_{6.0f};
    std::atomic<float> mainsHz_{50.0f};
    float appliedReduction_ = -1.0f, appliedMains_ = 0.0f, appliedFollowing_ = 1e9f;
    float followingDb_ = kReferenceGainDb;
    uint32_t sampleRate_ = 48000;
};

}  // namespace jamzero::dsp
