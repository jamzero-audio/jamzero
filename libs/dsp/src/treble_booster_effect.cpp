#include "jamzero/dsp/treble_booster_effect.hpp"

#include <algorithm>
#include <cmath>

#include "jamzero/dsp/db.hpp"

namespace jamzero::dsp {

namespace {

constexpr float kMaxBoostDb = 30.0f;
constexpr float kLowestCornerHz = 150.0f, kCornerRange = 20.0f;  // 150 Hz (nearly full range) to 3 kHz (treble only)
constexpr float kFizzHz = 9000.0f;
constexpr float kDcHz = 15.0f;

// Cubic soft clip, flat from 1.5 on, around a bias: one side saturates before the other, which gives the even harmonics
constexpr float cubic(float x) noexcept { return x - (4.0f / 27.0f) * x * x * x; }
constexpr float kBias = 0.35f;
constexpr float kRest = cubic(kBias);
constexpr float kPeak = 1.0f + kRest;                                  // largest output, on the side that saturates last
constexpr float kSlope = 1.0f - (4.0f / 9.0f) * kBias * kBias;         // small-signal gain of the curve
constexpr float kDrive = kPeak / kSlope;                               // brings the small-signal gain back to one
float germanium(float x) noexcept { return (cubic(std::clamp(kBias - x, -1.5f, 1.5f)) - kRest) * (-1.0f / kPeak); }

float onePole(float hz, float sampleRate) noexcept { return 1.0f - std::exp(-6.2831853f * hz / sampleRate); }

}  // namespace

float TrebleBoosterEffect::boostDb(float knob) noexcept { return kMaxBoostDb * 0.1f * std::clamp(knob, 0.0f, 10.0f); }

float TrebleBoosterEffect::cornerHz(float knob) noexcept { return kLowestCornerHz * std::pow(kCornerRange, std::clamp(knob, 0.0f, 10.0f) * 0.1f); }

void TrebleBoosterEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    for (SmoothedValue* v : {&gain_, &volume_, &cut_}) v->prepare(sampleRate, 0.010);
    fizzStep_ = onePole(kFizzHz, sampleRate_);
    dcStep_ = onePole(kDcHz, sampleRate_);
    reset();
}

void TrebleBoosterEffect::reset() noexcept {
    low_ = fizz_ = dc_ = 0.0f;
    outerUp_.reset();
    outerDown_.reset();
    innerUp_.reset();
    innerDown_.reset();
    first_ = true;
}

void TrebleBoosterEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float gain = dbToLinear(boostDb(params[kBoost])) * kDrive;
    const float volume = dbToLinear(params[kVolume]);
    const float cut = onePole(cornerHz(params[kTone]), sampleRate_);
    if (first_) {
        gain_.setCurrentAndTarget(gain);
        volume_.setCurrentAndTarget(volume);
        cut_.setCurrentAndTarget(cut);
        first_ = false;
    }
    gain_.setTarget(gain);
    volume_.setTarget(volume);
    cut_.setTarget(cut);

    const float* in = input.channels[0];
    float* out = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        low_ += cut_.next() * (in[i] - low_);
        const float x = (in[i] - low_) * gain_.next();

        // Up to twice the rate, then each of the two samples through the curve at four times the rate
        float two[2];
        outerUp_.up(x, two[0], two[1]);
        for (float& s : two) {
            float a, b;
            innerUp_.up(s, a, b);
            s = innerDown_.down(germanium(a), germanium(b));
        }
        const float y = outerDown_.down(two[0], two[1]);

        fizz_ += fizzStep_ * (y - fizz_);
        dc_ += dcStep_ * (fizz_ - dc_);
        out[i] = (fizz_ - dc_) * volume_.next();
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate TrebleBoosterEffect::estimateCost() const {
    CostEstimate c;
    c.name = "treble_booster";
    c.macsPerSample = 18.0 + 4.0 * 4.0 + 6.0;  // the half-band sections, the curve four times, the filters and gains
    c.otherOpsPerSample = 70.0;                // ASSUMED: their states and the clamps
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
