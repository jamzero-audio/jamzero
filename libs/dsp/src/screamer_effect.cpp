#include "jamzero/dsp/screamer_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

// Parts of the published schematic
constexpr float kR1 = 1000.0f, kR2 = 510e3f, kR4 = 10e3f, kR5 = 51e3f, kR6 = 4700.0f, kR8 = 1000.0f, kR9 = 10e3f, kR10 = 1000.0f, kR11 = 220.0f;
constexpr float kDrivePot = 500e3f, kTonePot = 20e3f, kLevelPot = 100e3f, kLevelFeed = 1000.0f;
constexpr float kC1 = 20e-9f, kC2 = 1e-6f, kC3 = 220e-9f, kC4 = 51e-12f, kC5 = 47e-9f, kC6 = 220e-9f;
constexpr float kEnd = 1.0f;  // what is left of a pot at the end of its track (ohm)

// Silicon pair: the 1N4148's usual model
constexpr float kIs = 2.52e-9f, kNVt = 1.752f * 0.02585f, kRs = 0.568f;

}  // namespace

void ScreamerEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    const float two = 2.0f * sampleRate_, four = 2.0f * two;  // 2/T at the node's rate and at twice that

    // A capacitor into a resistor: out = in_ (x - s), s the capacitor's voltage
    const auto highPass = [two](float c, float r, float series, float& gain, float& back) {
        const float z = 1.0f / (two * c);
        gain = r / (r + series + z);
        back = 2.0f * z / r;
    };
    highPass(kC1, kR2, kR1, in1_, back1_);
    highPass(kC2, kR4, 0.0f, in2_, back2_);
    legR_ = 1.0f / (two * kC5);
    legG_ = 1.0f / (kR6 + legR_);
    g4_ = four * kC4;
    g3_ = two * kC3;
    r6_ = 1.0f / (two * kC6);
    g6_ = 1.0f / (kR11 + r6_);

    glide_ = std::min(1.0f, kGroup / (0.020f * sampleRate_));
    levelGlide_ = std::min(1.0f, 1.0f / (0.010f * sampleRate_));

    // The feedback's voltage against the current sent into C4, R5 and the diodes: each point by bisection on the junction
    const float g = g4_ + 1.0f / kR5;
    for (int i = 0; i <= kTable; ++i) {
        const float amps = kTableAmps * static_cast<float>(i) / kTable;
        const auto pair = [](float v) { return 2.0f * kIs * std::sinh(v / kNVt); };
        float a = 0.0f, b = 0.8f;
        for (int k = 0; k < 24; ++k) {
            const float v = 0.5f * (a + b);
            (g * (v + kRs * pair(v)) + pair(v) < amps ? a : b) = v;
        }
        const float v = 0.5f * (a + b);
        const float slope = 2.0f * kIs / kNVt * std::cosh(v / kNVt), rise = 1.0f + kRs * slope;
        const auto at = static_cast<size_t>(2 * i);
        table_[at] = v + kRs * pair(v);
        table_[at + 1] = (kTableAmps / kTable) * rise / (g * rise + slope);
    }
    table_[0] = 0.0f;  // silence stays silence
    reset();
}

void ScreamerEffect::reset() noexcept {
    s1_ = s2_ = z5_ = s4_ = s3_ = z6_ = volts_ = 0.0f;
    up_.reset();
    down_.reset();
    clean_.reset();
    left_ = 0;
    first_ = true;
}

void ScreamerEffect::setDrive(float drive) noexcept { spare_ = 1.0f / kR5 - 1.0f / (kR5 + kDrivePot * drive * drive); }

// The tone pot sits between the two inputs of its op amp: one way its wiper's capacitor takes the treble away, the other it boosts it
void ScreamerEffect::setTone(float tone) noexcept {
    toPlus_ = 1.0f / (kTonePot * tone + kEnd);
    toMinus_ = 1.0f / (kTonePot * (1.0f - tone) + kEnd);
    pot_ = toPlus_ + toMinus_;
    share_ = g6_ / (pot_ + g6_);
    node_ = 1.0f / (1.0f / kR8 + g3_ + 1.0f / kR9 + share_ * toPlus_);
}

// Solves (g - spare) v + diodes(v) = amps from the table of g v + diodes(v): v = table(amps + spare v), by Newton's method
inline float ScreamerEffect::clip(float amps) noexcept {
    constexpr float kPerAmp = kTable / kTableAmps;
    const float feed = amps + s4_;
    float v = volts_;
    for (int k = 0; k < 2; ++k) {
        const float x = feed + spare_ * v;
        const float at = std::min(std::fabs(x) * kPerAmp, static_cast<float>(kTable) - 0.001f);
        const int i = static_cast<int>(at);
        const float t = at - static_cast<float>(i);
        const float* p = &table_[static_cast<size_t>(2 * i)];
        const float rise = p[2] - p[0];
        const float c2 = 3.0f * rise - 2.0f * p[1] - p[3], c3 = p[1] + p[3] - 2.0f * rise;
        const float y = p[0] + t * (p[1] + t * (c2 + t * c3));
        const float slope = kPerAmp * (p[1] + t * (2.0f * c2 + t * 3.0f * c3));
        v -= (v - (x < 0.0f ? -y : y)) / (1.0f - spare_ * slope);
    }
    volts_ = v;
    s4_ = 2.0f * g4_ * v - s4_;
    return v;
}

inline float ScreamerEffect::tick(float x) noexcept {
    // The input buffer and the coupling capacitor
    const float a = in1_ * (x - s1_);
    s1_ += back1_ * a;
    const float plus = in2_ * (a - s2_);
    s2_ += back2_ * plus;

    // The op amp holds its inputs together: the current of R6 and C5 flows in the feedback, whose voltage adds to the input
    const float leg = (plus - z5_) * legG_;
    z5_ += 2.0f * legR_ * leg;
    float first, second;
    up_.up(leg, first, second);
    first = clip(first);
    second = clip(second);
    const float driven = clean_.through(plus) + down_.down(first, second);

    // Tone stage
    const float v = (driven * (1.0f / kR8) + s3_ + share_ * toPlus_ * z6_) * node_;
    const float drop = share_ * (v - z6_);
    s3_ = 2.0f * g3_ * v - s3_;
    z6_ += 2.0f * r6_ * pot_ * drop;
    return v + kR10 * toMinus_ * drop;
}

void ScreamerEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float drive = std::clamp(params[kDrive], 0.0f, 10.0f) * 0.1f, tone = std::clamp(params[kTone], 0.0f, 10.0f) * 0.1f;
    const float knob = std::clamp(params[kLevel], 0.0f, 10.0f) * 0.1f;
    const float level = knob * knob * (kLevelPot / (kLevelPot + kLevelFeed)) / kVoltsFullScale;
    if (first_) {
        drive_ = drive;
        tone_ = tone;
        level_ = level;
        setDrive(drive_);
        setTone(tone_);
        first_ = false;
    }

    const float* in = input.channels[0];
    float* out = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        if (left_ == 0) {
            if (drive_ != drive) {
                drive_ = std::fabs(drive - drive_) < 1e-3f ? drive : drive_ + glide_ * (drive - drive_);
                setDrive(drive_);
            }
            if (tone_ != tone) {
                tone_ = std::fabs(tone - tone_) < 1e-3f ? tone : tone_ + glide_ * (tone - tone_);
                setTone(tone_);
            }
            left_ = kGroup;
        }
        --left_;
        level_ += levelGlide_ * (level - level_);
        out[i] = tick(in[i] * kVoltsFullScale) * level_;
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate ScreamerEffect::estimateCost() const {
    CostEstimate c;
    c.name = "screamer";
    c.macsPerSample = 22.0 + 2.0 * 30.0 + 15.0;  // the networks, the diodes twice, the half-bands
    c.otherOpsPerSample = 90.0;                  // ASSUMED: the states, the table, four divisions and the clamps
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
