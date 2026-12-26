#include "jamzero/dsp/morning_drive_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

// Parts of the published schematics (of the third version), numbered as in reference.py (tests/fixtures/morning_drive). R3 (4.7k, with a branch beside it
// that is gone), R5 (10k), C8 (10n) and C7 (100n) are set on captures of three pedals of the fourth version; so is its last stage, a plain gain
constexpr float kC1 = 47e-9f, kR2 = 1e6f;
constexpr float kR3 = 10e3f, kC4 = 10e-9f, kC2 = 47e-12f, kDrivePot = 100e3f;
constexpr float kC5 = 100e-9f, kR5 = 12e3f, kR6 = 6.8e3f, kR7 = 220e3f, kC10 = 470e-12f;
constexpr float kR8 = 1e3f, kTonePot = 25e3f, kC6 = 10e-9f, kR9 = 6.8e3f, kR14 = 100e3f, kC8 = 6.8e-9f;
constexpr float kC7 = 2.7e-9f, kR15 = 1e6f;
constexpr float kLastHz = 38.0f, kLastGain = 5.6f;
constexpr float kEnd = 1.0f;  // what is left of a pot at the end of its track (ohm)

// The gain switch, whose circuit is not published: what the captures show, 8.3 dB more before the diodes, less resistance in series with them, less lows after
constexpr float kHighGainRatio = 2.6f, kR6High = 400.0f, kHighGainHz = 80.0f;

constexpr float kSwingUp = 4.0f, kSwingDown = 4.0f;  // the op amps' swing around half the supply
// Silicon diodes, two in series each way: the 1N4148's usual model
constexpr float kIs = 2.52e-9f, kNVt = 2.0f * 1.752f * 0.02585f, kRs = 2.0f * 0.568f;
constexpr float kTableVolts = 6.0f;
const std::array<float, 5> kTangents{0.0f, 0.6f, 0.8f, 1.0f, kTableVolts};  // volts; close together where the curve bends

float driveTrack(float knob) { return knob; }
float toneTrack(float knob) { return knob; }
float volumeTrack(float knob) { return knob < 0.5f ? 0.32f * knob : 0.16f + 1.68f * (knob - 0.5f); }  // the usual audio taper

inline float swing(float v) { return std::clamp(v, -kSwingDown, kSwingUp); }

}  // namespace

void MorningDriveEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    const float four = 4.0f * sampleRate_;  // 2/T at twice the node's rate
    in_ = 1.0f / (1.0f + 1.0f / (2.0f * sampleRate_ * kC1 * kR2));

    leg_ = 1.0f / (kR3 + 1.0f / (four * kC4));
    back4_ = 2.0f / (four * kC4);
    g2_ = four * kC2;
    z5_ = 1.0f / (four * kC5);

    const auto fill = [](Diodes& diodes, float series) {
        diodes.curve.fill(kTableVolts, [series](float volts) {
            const float sign = volts < 0.0f ? -1.0f : 1.0f, v = sign * volts, r = series + kRs;
            const auto pair = [](float d) { return 2.0f * kIs * std::sinh(d / kNVt); };
            float a = 0.0f, b = std::min(v, 2.0f);  // the diodes' own share
            for (int k = 0; k < 30; ++k) {
                const float d = 0.5f * (a + b);
                (d + r * pair(d) < v ? a : b) = d;
            }
            const float d = v == 0.0f ? 0.0f : 0.5f * (a + b), slope = 2.0f * kIs / kNVt * std::cosh(d / kNVt);
            return CurveTable<256>::Point{sign * pair(d), slope / (1.0f + r * slope)};
        });
        for (size_t k = 0; k < kLines; ++k) {
            const auto [i, slope] = diodes.curve.at(kTangents[k]);
            diodes.slope[k] = slope;
            diodes.less[k] = slope * kTangents[k] - i;
        }
    };
    fill(soft_, kR6);
    fill(hard_, kR6High);

    g8_ = four * kC8;
    back6_ = 2.0f / (four * kC6);
    const auto highPass = [this](float hz) { return 1.0f / (1.0f + 3.14159265f * hz / sampleRate_); };
    out7_ = highPass(1.0f / (6.2831853f * kC7 * kR15));
    outLast_ = highPass(kLastHz);
    outHigh_ = highPass(kHighGainHz);

    glide_ = std::min(1.0f, kGroup / (0.020f * sampleRate_));
    levelGlide_ = std::min(1.0f, 1.0f / (0.010f * sampleRate_));
    fadeStep_ = 1.0f / (0.005f * sampleRate_);
    reset();
}

void MorningDriveEffect::reset() noexcept {
    s1_ = s2_ = s4_ = s5_ = s6_ = s7_ = s8_ = s10_ = sLast_ = sHigh_ = 0.0f;
    up_.reset();
    down_.reset();
    left_ = 0;
    fade_ = 1.0f;
    first_ = true;
}

// One side of the pot is the first op amp's feedback, the other is in series with the second one's input
void MorningDriveEffect::setDrive(float knob) noexcept {
    const float share = driveTrack(knob);
    back1_ = 1.0f / (kDrivePot * share + kEnd) + g2_;
    feed1_ = 1.0f / back1_;
    ease1_ = 1.0f / (back1_ + leg_);
    into_ = (highGain_ ? kHighGainRatio : 1.0f) / (kDrivePot * (1.0f - share) + kEnd + kR5 + z5_);
    setLoad(held_, free_.g + into_);
}

void MorningDriveEffect::setTone(float knob) noexcept {
    const float share = toneTrack(knob);
    up6_ = 1.0f / (kR8 + kTonePot * (1.0f - share) + kEnd);
    down6_ = 1.0f / (kTonePot * share + kEnd + 1.0f / (4.0f * sampleRate_ * kC6));
    wiper_ = 1.0f / (up6_ + down6_ + 1.0f / kR9);
    node_ = 1.0f / ((1.0f - wiper_ / kR9) / kR9 + 1.0f / kR14 + g8_);
}

void MorningDriveEffect::setSwitches(bool highGain, bool highCut) noexcept {
    highGain_ = highGain;
    highCut_ = highCut;
    g10_ = highCut ? 4.0f * sampleRate_ * kC10 : 0.0f;
    diodes_ = highGain ? &hard_ : &soft_;
    setLoad(free_, 1.0f / kR7 + g10_);
    s10_ = sHigh_ = 0.0f;
    setDrive(drive_);
}

void MorningDriveEffect::setLoad(Load& load, float g) const noexcept {
    load.g = g;
    for (size_t k = 0; k < kLines; ++k) load.r[k] = 1.0f / (g + diodes_->slope[k]);
}

// Newton's method. The curve bends one way, so every tangent gives a voltage beyond the solution: it starts from the nearest one, and one step is enough
inline float MorningDriveEffect::clip(const Load& load, float amps) const noexcept {
    const float size = std::fabs(amps);
    float v = size * load.r[0];
    for (size_t k = 1; k < kLines; ++k) v = std::min(v, (size + diodes_->less[k]) * load.r[k]);
    const auto [i, slope] = diodes_->curve.at(v);
    v -= (load.g * v + i - size) / (load.g + slope);
    return amps < 0.0f ? -v : v;
}

inline float MorningDriveEffect::half(float x) noexcept {
    // First op amp: the current of its leg flows in its half of the drive pot
    const float rest = leg_ * s4_;
    float hold = x, out = x + (leg_ * x - rest + s2_) * feed1_;
    if (out > kSwingUp || out < -kSwingDown) {
        out = swing(out);
        hold = (out * back1_ - s2_ + rest) * ease1_;
    }
    s4_ += back4_ * (leg_ * hold - rest);
    s2_ = 2.0f * g2_ * (out - hold) - s2_;

    // Second op amp, its input at half the supply unless it saturates
    const float drop = out - s5_;
    float amps = into_ * drop, w = clip(free_, amps + s10_), second = -w;
    if (second > kSwingUp || second < -kSwingDown) {
        second = swing(second);
        w = clip(held_, into_ * (drop - second) + s10_);
        amps = into_ * (drop - second - w);
    }
    s5_ += 2.0f * z5_ * (highGain_ ? amps * (1.0f / kHighGainRatio) : amps);
    s10_ = 2.0f * g10_ * w - s10_;

    // Tone
    const float from = up6_ * second + down6_ * s6_;
    const float q = (from * wiper_ * (1.0f / kR9) + s8_) * node_;
    const float v = (from + q * (1.0f / kR9)) * wiper_;
    s6_ += back6_ * down6_ * (v - s6_);
    s8_ = 2.0f * g8_ * q - s8_;
    return q;
}

void MorningDriveEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float drive = std::clamp(params[kDrive], 0.0f, 10.0f) * 0.1f, tone = std::clamp(params[kTone], 0.0f, 10.0f) * 0.1f;
    const float volume = std::clamp(params[kVolume], 0.0f, 10.0f) * 0.1f, level = volumeTrack(volume) * kLastGain / kVoltsFullScale;
    const bool highGain = params[kHighGain] >= 0.5f, highCut = params[kHighCut] >= 0.5f;
    if (first_) {
        drive_ = drive;
        tone_ = tone;
        level_ = level;
        setSwitches(highGain, highCut);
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
        if (highGain != highGain_ || highCut != highCut_) {
            fade_ -= fadeStep_;
            if (fade_ <= 0.0f) {
                fade_ = 0.0f;
                setSwitches(highGain, highCut);
            }
        } else if (fade_ < 1.0f) {
            fade_ = std::min(1.0f, fade_ + fadeStep_);
        }
        level_ += levelGlide_ * (level - level_);

        const float x = in[i] * kVoltsFullScale, played = in_ * (x - s1_);
        s1_ += 2.0f * (x - s1_ - played);
        float first, second;
        up_.up(played, first, second);
        first = half(first);
        second = half(second);
        const auto highPass = [](float v, float share, float& s) {
            const float y = share * (v - s);
            s += 2.0f * (v - s - y);
            return y;
        };
        float y = highPass(highPass(down_.down(first, second), out7_, s7_), outLast_, sLast_);
        if (highGain_) y = highPass(y, outHigh_, sHigh_);
        out[i] = y * level_ * fade_;
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate MorningDriveEffect::estimateCost() const {
    CostEstimate c;
    c.name = "morning_drive";
    c.macsPerSample = 25.0 + 2.0 * 45.0;  // the half-bands and the high-passes, then the op amps and the tone control twice
    c.otherOpsPerSample = 120.0;          // ASSUMED: the states, three table reads, four divisions and the comparisons
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
