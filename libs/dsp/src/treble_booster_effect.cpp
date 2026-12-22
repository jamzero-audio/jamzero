#include "jamzero/dsp/treble_booster_effect.hpp"

#include <algorithm>
#include <cmath>

#include "jamzero/dsp/db.hpp"

namespace jamzero::dsp {

namespace {

// Parts, named as in reference.py (tests/fixtures/treble_booster); the pickup is a single coil, ASSUMED
constexpr float kPickupR = 7e3f, kPickupL = 2.5f;
constexpr float kR1 = 470e3f, kR2 = 68e3f, kRe = 3.9e3f, kBoostPot = 10e3f, kLoad = 1e6f;
constexpr float kC1 = 5e-9f, kCe = 47e-6f, kC2 = 10e-9f;
constexpr float kSupply = 9.0f, kVt = 0.025865f;  // the battery (V); 27 C

constexpr float kToneStep = 0.36f;                      // C1 is divided by e^(step) per unit: 30 to 0.8 nF
constexpr float kBiasDown = 0.08f, kBiasUp = 0.2f;     // R2 is multiplied by it: 46 to 185 kohm (under 40 a silicon transistor is off)
constexpr float kForwardVolts = 0.25f, kDriveVolts = 8.0f;  // ranges of the tables
constexpr int kMostSteps = 8;         // of the equation: one or two on average
constexpr float kMostRise = 0.05f;    // the most a step goes up: the current grows e times every 26 mV
constexpr float kClose = 5e-4f;       // a step this small is the last one (V)

}  // namespace

// OC44 as a real pedal's captures fit it; a 2N3904 or the like (its capacitance did not show in them)
const TrebleBoosterEffect::Model TrebleBoosterEffect::kModels[2] = {{1e-6f, 100.0f, 10.0f, 36e-12f, -1.0f}, {1e-14f, 200.0f, 2.0f, 0.0f, 1.0f}};

float TrebleBoosterEffect::inputFarads(float tone) noexcept { return kC1 * std::exp((5.0f - std::clamp(tone, 0.0f, 10.0f)) * kToneStep); }

float TrebleBoosterEffect::biasOhms(float bias) noexcept {
    const float from = std::clamp(bias, 0.0f, 10.0f) - 5.0f;
    return kR2 * std::exp(from * (from < 0.0f ? kBiasDown : kBiasUp));
}

// The usual audio taper, two straight lines that meet at half a turn (16%), as a real pedal's marks measure
float TrebleBoosterEffect::boostTrack(float boost) noexcept {
    constexpr float kHalf = 0.16f;
    const float turn = std::clamp(boost, 0.0f, 10.0f) * 0.1f;
    return turn < 0.5f ? 2.0f * kHalf * turn : kHalf + (1.0f - kHalf) * (2.0f * turn - 1.0f);
}

void TrebleBoosterEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    const float four = 4.0f * sampleRate_;  // 2/T at twice the node's rate
    pickup_ = four * kPickupL;
    emitterStep_ = 0.5f / (sampleRate_ * kCe);
    emitterLeak_ = 1.0f / kRe;
    outStep_ = 1.0f / (kC2 * kLoad * sampleRate_);
    forward_.fill(kForwardVolts, [](float v) {
        const float e = std::exp(v / kVt);
        return Table::Point{v == 0.0f ? 0.0f : e - 1.0f, e / kVt};
    });
    for (size_t kind = 0; kind < transistors_.size(); ++kind) {
        const Model& m = kModels[kind];
        Transistor& q = transistors_[kind];
        q.miller = four * m.miller;
        const float a = 1.0f + kBoostPot * q.miller;
        q.across = 1.0f / a;
        q.perBetaF = 1.0f / m.betaF;
        q.perBetaR = 1.0f / m.betaR;
        q.back = kBoostPot * (1.0f + q.perBetaR);
        // a y + back Is e^(y / Vt) = drive, y the base-collector voltage
        q.reverse.fill(kDriveVolts, [&](float drive) {
            float lo = -kSupply, hi = 1.5f;
            for (int i = 0; i < 40; ++i) {
                const float y = 0.5f * (lo + hi);
                (a * y + q.back * m.is * std::exp(y / kVt) < drive ? lo : hi) = y;
            }
            const float amps = m.is * std::exp(0.5f * (lo + hi) / kVt), slope = amps / kVt;
            return Table::Point{amps, slope / (a + q.back * slope)};
        });
    }
    glide_ = std::min(1.0f, kGroup / (0.020f * sampleRate_));
    levelGlide_ = std::min(1.0f, 1.0f / (0.010f * sampleRate_));
    reset();
}

void TrebleBoosterEffect::rest() noexcept {
    x_ = v_ = z1_ = kick_ = held_ = z2_ = 0.0f;
    up_.reset();
    down_.reset();
}

void TrebleBoosterEffect::reset() noexcept {
    rest();
    left_ = 0;
    first_ = true;
}

void TrebleBoosterEffect::setTone(float tone) noexcept {
    const float z = 1.0f / (4.0f * sampleRate_ * inputFarads(tone));
    step1_ = 2.0f * z;
    inputG_ = 1.0f / (kPickupR + pickup_ + z);
}

// The quiescent point: the only thing the bias changes, besides what the base's resistors take from the signal
void TrebleBoosterEffect::setBias(float bias) noexcept {
    const Model& m = kModels[kind_];
    const Transistor& q = transistors_[kind_];
    const float r2 = biasOhms(bias), base = kR1 * r2 / (kR1 + r2), open = kSupply * r2 / (kR1 + r2);
    const float sum = open - kRe * m.is + base * m.is * q.perBetaR, scale = 1.0f / (kRe * (1.0f + q.perBetaF) + base * q.perBetaF);
    float v = kVt * std::log(sum * scale / m.is), amps = 0.0f;
    for (int i = 0; i < 4; ++i) {  // each pass divides the error by ten or more
        amps = (sum - v) * scale;
        v = kVt * std::log(amps / m.is + 1.0f);
    }
    const float collector = kSupply - kBoostPot * (amps + m.is * (1.0f + q.perBetaR));
    baseG_ = 1.0f / base;
    amps_ = amps + m.is;
    drive0_ = (v + kRe * (amps * (1.0f + q.perBetaF) + m.is) - collector) / q.across;
    reverse0_ = q.reverse.at(drive0_).y;
}

inline float TrebleBoosterEffect::tick(const Transistor& q, float volts) noexcept {
    const float push = volts - z1_ + kick_, inputG = inputG_, sum = inputG + baseG_, miller = q.miller, v = v_;
    // What reaches the base less what its resistors take, at x = 0; the collector junction is driven by the base's voltage plus the drop the forward
    // current would make in the load, which its own current then shortens
    const float sent = push * inputG - v * sum + held_, lifted = v + kBoostPot * held_;
    float x = x_, forward = 0.0f, reverse = 0.0f, across = 0.0f;
    for (int k = 0; k < kMostSteps; ++k) {
        const Table::Point e = forward_.at(x);
        forward = amps_ * e.y;
        const float forwardG = amps_ * e.slope, drive = x + lifted + kBoostPot * forward, driveG = 1.0f + kBoostPot * forwardG;
        const Table::Point r = q.reverse.at(drive0_ + drive);
        reverse = r.y - reverse0_;
        across = (drive - q.back * reverse) * q.across;
        const float acrossG = driveG * (1.0f - q.back * r.slope) * q.across, reverseG = r.slope * driveG;
        const float left = sent - x * sum - forward * q.perBetaF - reverse * q.perBetaR - miller * across;
        const float move = std::min(left / (sum + forwardG * q.perBetaF + reverseG * q.perBetaR + miller * acrossG), kMostRise);
        x += move;
        if (std::fabs(move) < kClose) {
            forward += forwardG * move;
            reverse += reverseG * move;
            across += acrossG * move;
            break;
        }
    }
    x_ = x;
    const float base = x + v, amps = (push - base) * inputG;
    z1_ += step1_ * amps;
    kick_ = 2.0f * pickup_ * amps - kick_;
    held_ = 2.0f * miller * across - held_;
    v_ += emitterStep_ * (forward * (1.0f + q.perBetaF) - reverse - v * emitterLeak_);
    return base - across;
}

void TrebleBoosterEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float tone = std::clamp(params[kTone], 0.0f, 10.0f), bias = std::clamp(params[kBias], 0.0f, 10.0f);
    const float wanted = boostTrack(params[kBoost]) * dbToLinear(params[kVolume]) / kVoltsFullScale;
    const size_t kind = params[kTransistors] >= 0.5f ? 1 : 0;
    if (first_) {
        tone_ = tone;
        bias_ = bias;
        level_ = wanted;
        kind_ = kind;
        setTone(tone_);
        setBias(bias_);
        first_ = false;
    }

    const float* in = input.channels[0];
    float* out = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        if (left_ == 0) {
            if (tone_ != tone) {
                tone_ = std::fabs(tone - tone_) < 1e-2f ? tone : tone_ + glide_ * (tone - tone_);
                setTone(tone_);
            }
            if (bias_ != bias) {
                bias_ = std::fabs(bias - bias_) < 1e-2f ? bias : bias_ + glide_ * (bias - bias_);
                setBias(bias_);
            }
            if (kind_ != kind && level_ < 1e-3f) {  // the other transistor comes in once the sound is down
                kind_ = kind;
                rest();
                setBias(bias_);
            }
            left_ = kGroup;
        }
        --left_;
        level_ += levelGlide_ * ((kind_ == kind ? wanted : 0.0f) - level_);
        const Transistor& q = transistors_[kind_];
        const float polarity = kModels[kind_].polarity;
        float first, second;
        up_.up(in[i] * (kVoltsFullScale * polarity), first, second);
        first = tick(q, first);
        second = tick(q, second);
        const float collector = polarity * down_.down(first, second) - z2_;
        z2_ += outStep_ * collector;
        out[i] = collector * level_;
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate TrebleBoosterEffect::estimateCost() const {
    CostEstimate c;
    c.name = "treble_booster";
    c.macsPerSample = 2.0 * 45.0 + 12.0;  // the equation twice, the half-bands
    c.otherOpsPerSample = 90.0;           // ASSUMED: the tables, a division per step and the states
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
