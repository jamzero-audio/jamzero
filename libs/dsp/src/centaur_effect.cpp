#include "jamzero/dsp/centaur_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

// Parts, named as on the published schematic (two independent analyses agree on every value). C7 alone differs: 82 nF there, but the two
// pedals measured have more bass in the gain stage, as 120 to 200 nF gives (doc/MEASUREMENTS.md)
constexpr float kR5 = 5100.0f, kR6 = 10e3f, kR7 = 1500.0f, kR8 = 1500.0f, kR9 = 1000.0f, kR10 = 2000.0f, kR11 = 15e3f, kR12 = 422e3f;
constexpr float kR13 = 1000.0f, kR15 = 22e3f, kR16 = 47e3f, kR17 = 27e3f, kR18 = 12e3f, kR20 = 392e3f, kR21 = 1800.0f, kR22 = 100e3f;
constexpr float kR23 = 4700.0f, kR24 = 15e3f, kGainPot = 100e3f, kTreblePot = 10e3f, kR25 = 560.0f, kOutputPot = 10e3f;
constexpr float kC3 = 100e-9f, kC4 = 68e-9f, kC5 = 68e-9f, kC6 = 390e-9f, kC7 = 180e-9f, kC8 = 390e-12f, kC9 = 1e-6f, kC10 = 1e-6f;
constexpr float kC11 = 2.2e-9f, kC12 = 27e-9f, kC13 = 820e-12f, kC14 = 3.9e-9f, kC16 = 1e-6f;
constexpr float kEnd = 1.0f;  // what is left of a pot at the end of its track (ohm)

// Germanium pair, ASSUMED: 0.25 V at 1 mA, as the diodes picked for this circuit measure
constexpr float kIs = 2.6e-6f, kNVt = 1.6f * 0.02585f, kRs = 6.5f;

// Op amp swings. The gain stage (9 V supply) reaches one side first, which gives loud notes their second harmonic: fitted on a KTR, in
// volts that rest on our diodes. The others (the charge pump's supply) are ASSUMED 1.5 V short of it
constexpr float kGainHigh = 2.8f, kGainLow = -3.6f, kHighSwing = 10.2f, kLowSwing = -11.6f;

// Current of the pair at a junction voltage
float pairAmps(float v) noexcept { return 2.0f * kIs * std::sinh(v / kNVt); }

}  // namespace

// Between the two pedals measured (a KTR and a clone, doc/MEASUREMENTS.md)
float CentaurEffect::gainTrack(float knob) noexcept {
    const float k = std::clamp(knob * 0.1f, 0.0f, 1.0f), x = k + 0.16f * k * (1.0f - k);
    return std::min(1.0f, x * x * x * (10.0f + x * (6.0f * x - 15.0f)));
}

void CentaurEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    const float two = 2.0f * sampleRate_, four = 2.0f * two;  // 2/T at the node's rate and at twice that

    g3_ = two * kC3;
    g4_ = two * kC4;
    g5_ = two * kC5;
    g16_ = two * kC16;
    r6c_ = 1.0f / kR6 + g5_;
    const float h = 1.0f / (1.0f / kR7 + g16_ + 1.0f / kR24);
    cleanThrough_ = h / kR7;
    cleanBack_ = h;
    cleanSum_ = (1.0f - cleanThrough_) / kR7;

    r6_ = 1.0f / (two * kC6);
    g6s_ = 1.0f / (kR9 + r6_);
    r11_ = 1.0f / (two * kC11);
    g11s_ = 1.0f / (kR15 + r11_);
    r12_ = 1.0f / (two * kC12);
    g12s_ = 1.0f / (kR18 + r12_);

    g7_ = four * kC7;
    g8_ = four * kC8;
    legZ_ = 1.0f / (1.0f / kR11 + g7_);
    feedZ_ = 1.0f / (1.0f / kR12 + g8_);

    clipR9_ = 1.0f / (four * kC9);
    clipR10_ = 1.0f / (four * kC10);
    clipGa_ = 1.0f / (kR13 + clipR9_);
    clipGb_ = 1.0f / (kR16 + clipR10_);
    clipR_ = 1.0f / (clipGa_ + clipGb_);

    sumG13_ = two * kC13;
    sumZ_ = 1.0f / (1.0f / kR20 + sumG13_);
    toneG14_ = two * kC14;

    glide_ = std::min(1.0f, kGroup / (0.020f * sampleRate_));
    levelGlide_ = std::min(1.0f, 1.0f / (0.010f * sampleRate_));

    // The diodes' voltage against the voltage that feeds them through clipR_: each point by bisection on the junction
    float high = 0.6f;
    for (int i = 0; i <= kTable; ++i) {
        const float feed = kTableVolts * static_cast<float>(i) / kTable;
        float a = 0.0f, b = high;
        for (int k = 0; k < 22; ++k) {
            const float v = 0.5f * (a + b);
            (v + (clipR_ + kRs) * pairAmps(v) < feed ? a : b) = v;
        }
        const float v = 0.5f * (a + b);
        const float conductance = 2.0f * kIs / kNVt * std::cosh(v / kNVt);
        const auto at = static_cast<size_t>(2 * i);
        table_[at] = v + kRs * pairAmps(v);
        table_[at + 1] = (kTableVolts / kTable) * (1.0f + kRs * conductance) / (1.0f + (clipR_ + kRs) * conductance);
    }
    table_[0] = 0.0f;  // silence stays silence
    reset();
}

void CentaurEffect::reset() noexcept {
    s3_ = s4_ = s5_ = z6_ = s7_ = s8_ = z9_ = z10_ = z11_ = z12_ = s13_ = s14_ = s16_ = 0.0f;
    up_.reset();
    down_.reset();
    cleanLow_.reset();
    cleanMid_.reset();
    left_ = 0;
    first_ = true;
}

// The gain pot has two halves: one sets the op amp's gain and its load, the other lets the second clean path through
void CentaurEffect::setGain(float gain) noexcept {
    potGround_ = kGainPot * gain + kEnd;
    const float k = 1.0f / (1.0f + r6c_ * potGround_);
    kneeA_ = r6c_ * k;
    kneeB_ = k;
    entry_ = 1.0f / (g3_ + kneeA_ + cleanSum_);

    legG_ = 1.0f / (kR10 + kGainPot * (1.0f - gain) + legZ_);
    stageG_ = 1.0f / (1.0f / legG_ + feedZ_);

    potTop_ = kGainPot * gain + kEnd;
    wiper_ = 1.0f / (kGainPot * (1.0f - gain) + kEnd) + 1.0f / kR17 + g12s_ + g11s_;
    wiperGain_ = 1.0f / (1.0f + potTop_ * wiper_);
    node_ = 1.0f / (1.0f / kR5 + g4_ + 1.0f / kR8 + g6s_ + wiper_ * wiperGain_);
}

void CentaurEffect::setTreble(float treble) noexcept {
    toneIn_ = 1.0f / (kR21 + kTreblePot * (1.0f - treble));
    toneOut_ = 1.0f / (kR23 + kTreblePot * treble);
    toneN_ = 1.0f / (toneIn_ + toneOut_ + toneG14_);
    toneZ_ = 1.0f / (1.0f / kR22 + toneG14_ * toneOut_ * toneN_);
}

float CentaurEffect::diodeVolts(float volts) const noexcept {
    const float at = std::min(std::fabs(volts) * (kTable / kTableVolts), static_cast<float>(kTable) - 0.001f);
    const int i = static_cast<int>(at);
    const float t = at - static_cast<float>(i);
    const float* p = &table_[static_cast<size_t>(2 * i)];
    const float rise = p[2] - p[0];
    const float v = p[0] + t * (p[1] + t * ((3.0f * rise - 2.0f * p[1] - p[3]) + t * (p[1] + p[3] - 2.0f * rise)));
    return volts < 0.0f ? -v : v;
}

// Non-inverting stage: the same current flows in the leg to ground and in the feedback. When the output reaches the supply the op amp
// no longer holds its input, and that current is the one the output drives
inline float CentaurEffect::gainStage(float in) noexcept {
    const float legBack = s7_ * legZ_, feedBack = s8_ * feedZ_;
    float i = (in - legBack) * legG_;
    float out = in + i * feedZ_ + feedBack;
    if (out > kGainHigh || out < kGainLow) {
        out = out > 0.0f ? kGainHigh : kGainLow;
        i = (out - feedBack - legBack) * stageG_;
    }
    s7_ = 2.0f * g7_ * (i * legZ_ + legBack) - s7_;
    s8_ = 2.0f * g8_ * (i * feedZ_ + feedBack) - s8_;
    return out;
}

// Wave digital filter: C9 and R13 in series on one side, C10 and R16 on the other, the diodes at the root
inline float CentaurEffect::clip(float in) noexcept {
    const float a = in - z9_, b = z10_;
    const float v = diodeVolts((a * clipGa_ + b * clipGb_) * clipR_);
    const float left = (a - v) * clipGa_, right = (v - b) * clipGb_;
    z9_ += 2.0f * clipR9_ * left;
    z10_ += 2.0f * clipR10_ * right;
    return right;
}

inline float CentaurEffect::tick(float x) noexcept {
    // C3, then R6 and C5 to the op amp, and R7, C16 and R24 to the summing amp: the first clean path
    const float n3 = (g3_ * x - s3_ + kneeB_ * s5_ + cleanThrough_ * s16_) * entry_;
    const float i5 = kneeA_ * n3 - kneeB_ * s5_;
    const float toStage = potGround_ * i5;
    const float n13 = cleanThrough_ * n3 + cleanBack_ * s16_;
    s3_ = 2.0f * g3_ * (x - n3) - s3_;
    s5_ = 2.0f * g5_ * (n3 - toStage) - s5_;
    s16_ = 2.0f * g16_ * n13 - s16_;

    // The op amp and the diodes at twice the rate; the clean paths wait as long as the half-bands take
    float a, b;
    up_.up(toStage, a, b);
    a = clip(gainStage(a));
    b = clip(gainStage(b));
    const float dirty = down_.down(a, b), clean = cleanLow_.through(n13);
    x = cleanMid_.through(x);

    // The second clean path: a mid scoop, then half of the gain pot. C11 brings the treble of the diodes to the same wiper
    const float j = g12s_ * z12_ + g11s_ * (z11_ + dirty * kR16);
    const float w = ((1.0f / kR5 + g4_) * x - s4_ + g6s_ * z6_ + j * wiperGain_) * node_;
    const float y = (w + potTop_ * j) * wiperGain_;
    const float i12 = (y - z12_) * g12s_;
    s4_ = 2.0f * g4_ * (x - w) - s4_;
    z6_ += 2.0f * r6_ * (w - z6_) * g6s_;
    z11_ += 2.0f * r11_ * (y - dirty * kR16 - z11_) * g11s_;
    z12_ += 2.0f * r12_ * i12;
    const float current = dirty + clean * (1.0f / kR24) + y * (1.0f / kR17) + i12;

    // Summing amp (inverting, a 495 Hz low-pass), then the treble shelf (inverting)
    const float sum = std::clamp((s13_ - current) * sumZ_, kLowSwing, kHighSwing);
    s13_ = 2.0f * sumG13_ * sum - s13_;
    const float c = toneG14_ * toneN_;
    const float out = std::clamp((s14_ * (1.0f - c) - sum * (1.0f / kR22 + c * toneIn_)) * toneZ_, kLowSwing, kHighSwing);
    const float v5 = (toneIn_ * sum + toneOut_ * out + s14_) * toneN_;
    s14_ = 2.0f * toneG14_ * v5 - s14_;
    return out;
}

void CentaurEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float gain = gainTrack(params[kGain]), treble = std::clamp(params[kTreble], 0.0f, 10.0f) * 0.1f;
    const float level = std::clamp(params[kOutput], 0.0f, 10.0f) * 0.1f * (kOutputPot / (kOutputPot + kR25)) / kVoltsFullScale;
    if (first_) {
        gain_ = gain;
        treble_ = treble;
        level_ = level;
        setGain(gain_);
        setTreble(treble_);
        first_ = false;
    }

    const float* in = input.channels[0];
    float* out = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        if (left_ == 0) {
            if (gain_ != gain) {
                gain_ = std::fabs(gain - gain_) < 1e-3f ? gain : gain_ + glide_ * (gain - gain_);
                setGain(gain_);
            }
            if (treble_ != treble) {
                treble_ = std::fabs(treble - treble_) < 1e-3f ? treble : treble_ + glide_ * (treble - treble_);
                setTreble(treble_);
            }
            left_ = kGroup;
        }
        --left_;
        level_ += levelGlide_ * (level - level_);
        out[i] = tick(in[i] * kVoltsFullScale) * level_;
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate CentaurEffect::estimateCost() const {
    CostEstimate c;
    c.name = "centaur";
    c.macsPerSample = 45.0 + 2.0 * 28.0 + 15.0 + 10.0;  // the networks, the op amp and the diodes twice, the half-bands, the two amps
    c.otherOpsPerSample = 110.0;                        // ASSUMED: the states, the table and the clamps
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
