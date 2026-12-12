#include "jamzero/dsp/noise_reducer.hpp"

#include <cmath>
#include <cstring>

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
    for (uint32_t i = 0; i < frames; ++i) out[i] = core_.run(s_, in[i]);
    for (uint32_t c = 1; c < channels; ++c) {
        if (output.channels[c] != out) std::memcpy(output.channels[c], out, frames * sizeof(float));
    }
}

}  // namespace jamzero::dsp
