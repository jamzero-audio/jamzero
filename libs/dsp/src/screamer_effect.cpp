#include "jamzero/dsp/screamer_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

// Parts of the published schematics, named as in reference.py (tests/fixtures/screamer); 0 = not there
struct ScreamerEffect::Parts {
    float c1, r1, r2, c2, r4;       // the two input high-passes
    float r6, c5;                   // the leg to ground: the lows below it are not amplified
    float r5, drivePot, c4;         // the feedback
    int diodesUp, diodesDown;       // in series, each way
    float r8, c3, r9;               // the low-pass before the tone op amp
    float tonePot, r11, c6, r10, c7;
    float levelPot, levelFeed;
    bool levelSquare;               // the level pot turns as the square of the knob
};

namespace {

constexpr ScreamerEffect::Parts kScreamer = {20e-9f, 1000.0f, 510e3f, 1e-6f, 10e3f, 4700.0f, 47e-9f, 51e3f, 500e3f, 51e-12f, 1, 1,
                                             1000.0f, 220e-9f, 10e3f, 20e3f, 220.0f, 220e-9f, 1000.0f, 0.0f, 100e3f, 1000.0f, true};
constexpr ScreamerEffect::Parts kSuperDrive = {47e-9f, 10e3f, 470e3f, 18e-9f, 100e3f, 4700.0f, 47e-9f, 33e3f, 1e6f, 47e-12f, 2, 1,
                                               10e3f, 18e-9f, 0.0f, 20e3f, 470.0f, 27e-9f, 10e3f, 10e-9f, 10e3f, 4700.0f, false};
constexpr float kEnd = 1.0f;  // what is left of a pot at the end of its track (ohm)

// Silicon diode: the 1N4148's usual model
constexpr float kIs = 2.52e-9f, kNVt = 1.752f * 0.02585f, kRs = 0.568f;

}  // namespace

ScreamerEffect::ScreamerEffect(Kind kind) noexcept : kind_(kind), parts_(kind == Kind::Screamer ? kScreamer : kSuperDrive) {}

void ScreamerEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    const float two = 2.0f * sampleRate_, four = 2.0f * two;  // 2/T at the node's rate and at twice that

    // A capacitor into a resistor: out = in_ (x - s), s the capacitor's voltage
    const auto highPass = [two](float c, float r, float series, float& gain, float& back) {
        const float z = 1.0f / (two * c);
        gain = r / (r + series + z);
        back = 2.0f * z / r;
    };
    highPass(parts_.c1, parts_.r2, parts_.r1, in1_, back1_);
    highPass(parts_.c2, parts_.r4, 0.0f, in2_, back2_);
    legR_ = 1.0f / (two * parts_.c5);
    legG_ = 1.0f / (parts_.r6 + legR_);
    g4_ = four * parts_.c4;
    g3_ = two * parts_.c3;
    r6_ = 1.0f / (two * parts_.c6);
    g6_ = 1.0f / (parts_.r11 + r6_);
    g7_ = two * parts_.c7;
    feed_ = 1.0f / (1.0f / parts_.r10 + g7_);

    glide_ = std::min(1.0f, kGroup / (0.020f * sampleRate_));
    levelGlide_ = std::min(1.0f, 1.0f / (0.010f * sampleRate_));

    // The feedback's voltage against the current sent into C4, R5 and the diodes: each point by bisection on the junctions
    const float g = g4_ + 1.0f / parts_.r5;
    for (size_t way = 0; way < table_.size(); ++way) {
        const auto ahead = static_cast<float>(way == 0 ? parts_.diodesUp : parts_.diodesDown), behind = static_cast<float>(way == 0 ? parts_.diodesDown : parts_.diodesUp);
        const auto pair = [=](float v) { return kIs * (std::exp(v / (ahead * kNVt)) - std::exp(-v / (behind * kNVt))); };
        const float rs = ahead * kRs;
        for (int i = 0; i <= kTable; ++i) {
            const float amps = kTableAmps * static_cast<float>(i) / kTable;
            float a = 0.0f, b = 0.8f * ahead;
            for (int k = 0; k < 24; ++k) {
                const float v = 0.5f * (a + b);
                (g * (v + rs * pair(v)) + pair(v) < amps ? a : b) = v;
            }
            const float v = 0.5f * (a + b);
            const float slope = kIs / kNVt * (std::exp(v / (ahead * kNVt)) / ahead + std::exp(-v / (behind * kNVt)) / behind), rise = 1.0f + rs * slope;
            const auto at = static_cast<size_t>(2 * i);
            table_[way][at] = v + rs * pair(v);
            table_[way][at + 1] = (kTableAmps / kTable) * rise / (g * rise + slope);
        }
        table_[way][0] = 0.0f;  // silence stays silence
    }
    reset();
}

void ScreamerEffect::reset() noexcept {
    s1_ = s2_ = z5_ = s4_ = s3_ = z6_ = s7_ = volts_ = 0.0f;
    up_.reset();
    down_.reset();
    clean_.reset();
    left_ = 0;
    first_ = true;
}

void ScreamerEffect::setDrive(float drive) noexcept { spare_ = 1.0f / parts_.r5 - 1.0f / (parts_.r5 + parts_.drivePot * drive * drive); }

// The tone pot sits between the two inputs of its op amp: one way its wiper's capacitor takes the treble away, the other it boosts it
void ScreamerEffect::setTone(float tone) noexcept {
    toPlus_ = 1.0f / (parts_.tonePot * tone + kEnd);
    toMinus_ = 1.0f / (parts_.tonePot * (1.0f - tone) + kEnd);
    pot_ = toPlus_ + toMinus_;
    share_ = g6_ / (pot_ + g6_);
    node_ = 1.0f / (1.0f / parts_.r8 + g3_ + (parts_.r9 > 0.0f ? 1.0f / parts_.r9 : 0.0f) + share_ * toPlus_);
    entry_ = node_ / parts_.r8;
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
        const float* p = &table_[x < 0.0f ? 1 : 0][static_cast<size_t>(2 * i)];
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
    const float v = driven * entry_ + (s3_ + share_ * toPlus_ * z6_) * node_;
    const float drop = share_ * (v - z6_);
    s3_ = 2.0f * g3_ * v - s3_;
    z6_ += 2.0f * r6_ * pot_ * drop;
    const float lift = (toMinus_ * drop + s7_) * feed_;
    s7_ = 2.0f * g7_ * lift - s7_;
    return v + lift;
}

void ScreamerEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float drive = std::clamp(params[kDrive], 0.0f, 10.0f) * 0.1f, tone = std::clamp(params[kTone], 0.0f, 10.0f) * 0.1f;
    const float knob = std::clamp(params[kLevel], 0.0f, 10.0f) * 0.1f;
    const float level = (parts_.levelSquare ? knob * knob : knob) * (parts_.levelPot / (parts_.levelPot + parts_.levelFeed)) / kVoltsFullScale;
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
    c.name = kind_ == Kind::Screamer ? "screamer" : "super_drive";
    c.macsPerSample = 22.0 + 2.0 * 30.0 + 15.0;  // the networks, the diodes twice, the half-bands
    c.otherOpsPerSample = 90.0;                  // ASSUMED: the states, the table, four divisions and the clamps
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
