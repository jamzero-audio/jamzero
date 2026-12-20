#include "jamzero/dsp/noise_reducer.hpp"

#include <cmath>
#include <cstring>

#include "jamzero/dsp/min_max.hpp"

namespace jamzero::dsp {

namespace {

constexpr double kLaw[2] = {32.0 / 3.0, 0.011462};  // sensitivity = 2^(1 + 32/3 (0.011462 - knob)), knob 0..1
constexpr uint32_t kBlock = 64;                     // the hum detector is limited once per block of 64 samples at 44.1 kHz

size_t periodOf(double mainsHz, uint32_t sampleRate) { return static_cast<size_t>(std::lround(sampleRate / std::max(mainsHz, 1.0))); }

}  // namespace

NoiseReducerCore::Settings NoiseReducerCore::settingsFor(double sensitivity, uint32_t sampleRate) noexcept {
    const double ratio = 44100.0 / sampleRate;
    Settings s;
    s.level = static_cast<float>(512.0 * sensitivity);
    s.diff = static_cast<float>(256.0 * sensitivity);
    s.rate = static_cast<float>(ratio);
    s.block = static_cast<uint32_t>(std::lround(kBlock / ratio));
    return s;
}

void NoiseReducerCore::allocate(size_t capacity, size_t periodSamples) {
    hum_.assign(std::max<size_t>(capacity, 1), 0.0f);
    setPeriod(periodSamples);
}

void NoiseReducerCore::setPeriod(size_t periodSamples) noexcept {
    period_ = std::clamp<size_t>(periodSamples, 1, hum_.size());
    clear();
}

void NoiseReducerCore::clear() noexcept {
    std::fill(hum_.begin(), hum_.end(), 0.0f);
    pos_ = 0;
    count_ = 0;
    detector_ = held_ = prev_ = low1_ = low2_ = 0.0f;
    coef_ = kFloor;  // starts closed
}

void NoiseReducerCore::process(const Settings& s, const float* in, float* out, uint32_t n) noexcept {
    constexpr uint32_t kChunk = 64;
    float m[kChunk], c[kChunk];  // the signal after the hum canceller, the coefficient of the low-pass
    const float levelRate = s.rate * 0.25f, leakRate = s.rate * (1.0f / 512.0f), fall = s.rate * (1.0f / 64.0f), warp = 1.0f - s.rate;
    while (n > 0) {
        const uint32_t chunk = std::min(n, kChunk);
        for (uint32_t i = 0; i < chunk;) {
            // Up to the next limit of the hum detector or the end of the hum memory
            if (count_ == 0) detector_ = held_;
            const uint32_t run = std::min({chunk - i, s.block - count_, static_cast<uint32_t>(period_ - pos_)});
            float* const past = hum_.data() + pos_;
            float detector = detector_, held = held_;
            for (uint32_t k = 0; k < run; ++k) {
                // Hum canceller: while the level is low the signal is replaced by (signal - signal one period earlier) / 2
                const float x = in[i + k], earlier = past[k];
                past[k] = x;
                held = lower(detector, kOne);
                const float level = lower(upper(std::fabs(s.level * x) - kDead, 0.0f), kOne);
                detector += levelRate * level - leakRate * held;
                const float open = lower(2.0f * detector, kOne);
                m[i + k] = 0.5f * ((x - earlier) + open * (x + earlier));
            }
            detector_ = detector;
            held_ = held;
            count_ = count_ + run >= s.block ? 0 : count_ + run;
            pos_ = pos_ + run == period_ ? 0 : pos_ + run;
            i += run;
        }

        // The coefficient of the low-pass rises with the sample-to-sample difference and falls as 1 / time. Each step has a
        // loop of its own: only what depends on the sample before is left waiting for the FPU
        c[0] = 1.0f + 64.0f * lower(std::fabs(s.diff * (m[0] - prev_)), kOne);
#pragma GCC unroll 4
        for (uint32_t i = 1; i < chunk; ++i) c[i] = 1.0f + 64.0f * lower(std::fabs(s.diff * (m[i] - m[i - 1])), kOne);
        prev_ = m[chunk - 1];
        float coef = coef_;
        for (uint32_t i = 0; i < chunk; ++i) {
            coef = lower(upper(coef * (c[i] - fall * coef), kFloor), kOne);
            c[i] = coef;
        }
        coef_ = coef;

        // The same corner at this sample rate: rate coef / (1 - warp coef). Up to 48 kHz warp coef is under 0.082 and five
        // terms of the series are within 4e-6 of the division, which the P4's FPU takes one at a time
        if (std::fabs(warp) < 0.082f) {
#pragma GCC unroll 4
            for (uint32_t i = 0; i < chunk; ++i) {
                const float q = warp * c[i], q2 = q * q;
                c[i] = s.rate * c[i] * ((1.0f + q) + q2 * ((1.0f + q) + q2));
            }
        } else {
            for (uint32_t i = 0; i < chunk; ++i) c[i] = s.rate * c[i] / (1.0f - warp * c[i]);
        }

        // Sliding low-pass: two one-poles in series
        float low1 = low1_, low2 = low2_;
#pragma GCC unroll 4
        for (uint32_t i = 0; i < chunk; ++i) {
            low1 += c[i] * (m[i] - low1);
            low2 += c[i] * (low1 - low2);
            out[i] = low2;
        }
        low1_ = low1;
        low2_ = low2;
        in += chunk;
        out += chunk;
        n -= chunk;
    }
}

double NoiseReducer::sensitivity(float reduction, float followingGainDb) noexcept {
    const double knob = std::clamp(static_cast<double>(reduction), 0.0, 10.0) / 10.0;
    const double follow = std::clamp(static_cast<double>(followingGainDb) - kReferenceGainDb, -static_cast<double>(kMaxFollowDb),
                                     static_cast<double>(kMaxFollowDb));
    // A higher threshold is a lower sensitivity: kGainFollow dB of threshold per dB of gain
    return std::pow(2.0, 1.0 + kLaw[0] * (kLaw[1] - knob)) * std::pow(10.0, -kGainFollow * follow / 20.0);
}

void NoiseReducer::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = sampleRate;
    core_.allocate(periodOf(50.0, sampleRate), periodOf(mainsHz_.load(std::memory_order_relaxed), sampleRate));  // 50 Hz is the longest
    appliedMains_ = mainsHz_.load(std::memory_order_relaxed);
    appliedReduction_ = -1.0f;
    update();
}

void NoiseReducer::reset() noexcept { core_.clear(); }

void NoiseReducer::setParams(const NoiseReducerParams& params) noexcept {
    reduction_.store(std::clamp(params.reduction, 0.0f, 10.0f), std::memory_order_relaxed);
    mainsHz_.store(params.mainsHz >= 55.0f ? 60.0f : 50.0f, std::memory_order_relaxed);
}

void NoiseReducer::update() noexcept {
    const float reduction = reduction_.load(std::memory_order_relaxed);
    const float mains = mainsHz_.load(std::memory_order_relaxed);
    if (mains != appliedMains_) {
        core_.setPeriod(periodOf(mains, sampleRate_));
        appliedMains_ = mains;
    }
    // The following gain moves slowly: settings are worked out again only when it moved by a quarter of a dB
    if (reduction == appliedReduction_ && std::fabs(followingDb_ - appliedFollowing_) < 0.25f) return;
    appliedReduction_ = reduction;
    appliedFollowing_ = followingDb_;
    s_ = NoiseReducerCore::settingsFor(sensitivity(reduction, followingDb_), sampleRate_);
}

void NoiseReducer::process(const ConstAudioBlock& input, AudioBlock& output) noexcept {
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    const uint32_t frames = std::min(input.frames, output.frames);
    if (channels == 0) return;
    update();
    const float* in = input.channels[0];
    float* out = output.channels[0];
    core_.process(s_, in, out, frames);
    for (uint32_t c = 1; c < channels; ++c) {
        if (output.channels[c] != out) std::memcpy(output.channels[c], out, frames * sizeof(float));
    }
}

}  // namespace jamzero::dsp
