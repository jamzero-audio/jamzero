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

// Elliptic polyphase half-bands (Valenzuela and Constantinides): 63 dB from 0.29 of the higher rate, 44 dB from 0.4
constexpr float kOuter[5] = {0.091568949f, 0.309729602f, 0.550548128f, 0.754282163f, 0.920493704f};
constexpr float kInner[2] = {0.190465904f, 0.660093643f};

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
    outerUp_ = outerDown_ = {};
    innerUp_ = innerDown_ = {};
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
        two[0] = outerUp_[4].run(kOuter[4], outerUp_[2].run(kOuter[2], outerUp_[0].run(kOuter[0], x)));
        two[1] = outerUp_[3].run(kOuter[3], outerUp_[1].run(kOuter[1], x));
        for (float& s : two) {
            const float a = germanium(innerUp_[0].run(kInner[0], s));
            const float b = germanium(innerUp_[1].run(kInner[1], s));
            s = 0.5f * (innerDown_[0].run(kInner[0], b) + innerDown_[1].run(kInner[1], a));
        }
        const float y = 0.5f * (outerDown_[4].run(kOuter[4], outerDown_[2].run(kOuter[2], outerDown_[0].run(kOuter[0], two[1]))) +
                                outerDown_[3].run(kOuter[3], outerDown_[1].run(kOuter[1], two[0])));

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
