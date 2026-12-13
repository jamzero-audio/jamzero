#include "jamzero/dsp/equalizer_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kLowShelfHz = 150.0f, kHighShelfHz = 3000.0f;
constexpr float kShelfK = 1.41421356f;  // 1 / Q of the shelves and the cuts: no bump
constexpr float kBellQ = 0.8f;          // about 1.7 octaves wide
constexpr float kGlideSeconds = 0.008f;
constexpr float kVolumeSeconds = 0.020f;

float dbToGain(float db) noexcept { return std::pow(10.0f, db * 0.05f); }

// Moves a share of the way to a target, then lands on it; true when it moved
bool approach(float& now, float target, float share, float close) noexcept {
    if (now == target) return false;
    now += share * (target - now);
    if (std::fabs(target - now) < close) now = target;
    return true;
}

template <typename Coeffs>
bool flat(const Coeffs& c) noexcept { return c.m0 == 1.0f && c.m1 == 0.0f && c.m2 == 0.0f; }

}  // namespace

void EqualizerEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    rate_ = 1.0f - std::exp(-kGroup / (kGlideSeconds * sampleRate_));
    volume_.prepare(sampleRate, kVolumeSeconds);
    reset();
}

void EqualizerEffect::reset() noexcept {
    for (auto& band : state_) band.fill(State{});
    sides_ = 1;
    left_ = 0;
    first_ = true;
}

bool EqualizerEffect::design(Band band) noexcept {
    Coeffs& c = target_[band];
    const auto set = [&c](float g, float k) {
        c.a1 = 1.0f / (1.0f + g * (g + k));
        c.a2 = g * c.a1;
        c.a3 = g * c.a2;
    };
    const auto warp = [this](float hz) { return std::tan(kPi * std::min(hz, 0.45f * sampleRate_) / sampleRate_); };
    switch (band) {
        case kLowShelf: {
            const float a = dbToGain(0.5f * now_[kLow]);
            set(warp(kLowShelfHz) / std::sqrt(a), kShelfK);
            c.m0 = 1.0f;
            c.m1 = kShelfK * (a - 1.0f);
            c.m2 = a * a - 1.0f;
            return now_[kLow] != 0.0f;
        }
        case kBell: {
            const float a = dbToGain(0.5f * now_[kMid]);
            const float k = 1.0f / (kBellQ * a);
            set(warp(std::exp2(now_[kMidFreq])), k);
            c.m0 = 1.0f;
            c.m1 = k * (a * a - 1.0f);
            c.m2 = 0.0f;
            return now_[kMid] != 0.0f;
        }
        case kHighShelf: {
            const float a = dbToGain(0.5f * now_[kHigh]);
            set(warp(kHighShelfHz) * std::sqrt(a), kShelfK);
            c.m0 = a * a;
            c.m1 = kShelfK * (1.0f - a) * a;
            c.m2 = 1.0f - a * a;
            return now_[kHigh] != 0.0f;
        }
        // A cut fades in from the plain signal: its filter starts from an empty state
        case kHighPass: {
            const float mix = cutMix_[0];
            set(warp(std::exp2(now_[kLowCut])), kShelfK);
            c.m0 = 1.0f;
            c.m1 = -kShelfK * mix;
            c.m2 = -mix;
            return mix != 0.0f;
        }
        case kLowPass: {
            const float mix = cutMix_[1];
            set(warp(std::exp2(now_[kHighCut])), kShelfK);
            c.m0 = 1.0f - mix;
            c.m1 = 0.0f;
            c.m2 = mix;
            return mix != 0.0f;
        }
        default: return false;
    }
}

void EqualizerEffect::glide(const StageParams& target) noexcept {
    const float share = first_ ? 1.0f : rate_;
    const float lowCutMix = target[kLowCut] > kLowCutOff ? 1.0f : 0.0f, highCutMix = target[kHighCut] < kHighCutOff ? 1.0f : 0.0f;
    const auto octaves = [](float hz) { return std::log2(std::clamp(hz, 10.0f, 22000.0f)); };
    const bool low = approach(now_[kLow], target[kLow], share, 0.01f);
    const bool mid = approach(now_[kMid], target[kMid], share, 0.01f);
    const bool midFreq = approach(now_[kMidFreq], octaves(target[kMidFreq]), share, 0.001f);
    const bool high = approach(now_[kHigh], target[kHigh], share, 0.01f);
    const bool lowCut = approach(now_[kLowCut], octaves(target[kLowCut]), share, 0.001f);
    const bool lowMix = approach(cutMix_[0], lowCutMix, share, 0.001f);
    const bool highCut = approach(now_[kHighCut], octaves(target[kHighCut]), share, 0.001f);
    const bool highMix = approach(cutMix_[1], highCutMix, share, 0.001f);
    const bool moved[kBands] = {low, mid || midFreq, high, lowCut || lowMix, highCut || highMix};
    for (size_t b = 0; b < kBands; ++b) {
        Coeffs& c = coeffs_[b];
        if (moves_[b]) c = target_[b];
        moves_[b] = false;
        if (!first_ && !moved[b]) {
            runs_[b] = runs_[b] && !flat(c);
            continue;
        }
        const bool wanted = design(static_cast<Band>(b));
        if (!runs_[b]) state_[b].fill(State{});
        if (first_) {
            c = target_[b];
            runs_[b] = wanted;
            continue;
        }
        runs_[b] = moves_[b] = true;
        const Coeffs& t = target_[b];
        ramps_[b] = {(t.m0 - c.m0) * (1.0f / kGroup), (t.m1 - c.m1) * (1.0f / kGroup), (t.m2 - c.m2) * (1.0f / kGroup)};
        c.a1 = t.a1;
        c.a2 = t.a2;
        c.a3 = t.a3;
    }
    first_ = false;
}

void EqualizerEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const uint32_t sides = std::min(channels, kSides);
    // A side that comes in continues from what the one channel played
    if (sides > sides_) {
        for (auto& band : state_) band[1] = band[0];
    }
    sides_ = sides;
    const float volume = dbToGain(params[kVolume]);
    if (first_) volume_.setCurrentAndTarget(volume);
    volume_.setTarget(volume);

    for (uint32_t c = 0; c < sides; ++c) {
        if (output.channels[c] != input.channels[c]) std::copy(input.channels[c], input.channels[c] + frames, output.channels[c]);
    }
    for (uint32_t at = 0; at < frames;) {
        if (left_ == 0) {
            glide(params);
            left_ = kGroup;
        }
        const uint32_t n = std::min(frames - at, static_cast<uint32_t>(left_));
        for (size_t b = 0; b < kBands; ++b) {
            if (!runs_[b]) continue;
            const Ramp ramp = moves_[b] ? ramps_[b] : Ramp{};
            Coeffs k;
            for (uint32_t c = 0; c < sides; ++c) {
                float* x = output.channels[c] + at;
                State s = state_[b][c];
                k = coeffs_[b];
                for (uint32_t i = 0; i < n; ++i) {
                    const float v3 = x[i] - s.s2;
                    const float band = k.a1 * s.s1 + k.a2 * v3;
                    const float low = s.s2 + k.a2 * s.s1 + k.a3 * v3;
                    s.s1 = 2.0f * band - s.s1;
                    s.s2 = 2.0f * low - s.s2;
                    k.m0 += ramp.m0;
                    k.m1 += ramp.m1;
                    k.m2 += ramp.m2;
                    x[i] = k.m0 * x[i] + k.m1 * band + k.m2 * low;
                }
                state_[b][c] = s;
            }
            coeffs_[b] = k;
        }
        for (uint32_t i = 0; i < n; ++i) {
            const float gain = volume_.next();
            for (uint32_t c = 0; c < sides; ++c) output.channels[c][at + i] *= gain;
        }
        at += n;
        left_ -= static_cast<int>(n);
    }
    for (uint32_t c = sides; c < channels; ++c) std::copy(output.channels[0], output.channels[0] + frames, output.channels[c]);
}

CostEstimate EqualizerEffect::estimateCost() const {
    CostEstimate c;
    c.name = "equalizer";
    c.macsPerSample = 30.0;
    c.otherOpsPerSample = 30.0;  // ASSUMED: the five filters on one channel
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
