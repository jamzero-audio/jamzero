#include "jamzero/dsp/big_fuzz_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

// Parts, named as in reference.py (tests/fixtures/big_fuzz)
constexpr float kR1 = 39e3f, kR2 = 47e3f, kR3 = 100.0f, kFeedback = 470e3f, kCollector = 10e3f, kR6 = 1000.0f, kR7 = 10e3f, kR8 = 100e3f, kR9 = 150.0f;
constexpr float kR17 = 39e3f, kR18 = 22e3f, kR19 = 100e3f, kR20 = 430e3f, kR21 = 3300.0f, kR22 = 15e3f, kPot = 100e3f;
constexpr float kC1 = 1e-6f, kFeedbackC = 470e-12f, kC3 = 1e-6f, kC4 = 470e-9f, kC6 = 1e-6f, kC7 = 470e-9f, kC10 = 10e-9f, kC11 = 4e-9f;
constexpr float kC12 = 100e-9f, kC13 = 100e-9f;  // C4 and C7 are 100 nF on the schematic: 470 matches three real pedals (doc/MEASUREMENTS.md)
constexpr float kG1 = 1.0f / kR1, kG7 = 1.0f / kR7, kG17 = 1.0f / kR17, kGc = 1.0f / kCollector;
constexpr float kEnd = 1.0f, kSupply = 9.0f;  // what is left of a pot at the end of its track (ohm); the battery (V)

// High-gain silicon transistor and diode: the usual models, at 27 C
constexpr float kVt = 0.025865f, kIsBjt = 1e-14f, kBeta = 590.0f;
constexpr float kIsDiode = 2.52e-9f, kNVt = 1.752f * kVt, kRsDiode = 0.568f;
constexpr float kSaturated = 0.6f;  // base above collector when a transistor has no voltage left, ASSUMED

constexpr float kReference = 3.5e-4f;  // conductance the transistor tables hold, more than any stage has at its two ends
constexpr float kBaseAmps = 1.5e-3f, kDiodeAmps = 1e-3f;

}  // namespace

float BigFuzzEffect::bias(Stage& stage, float emitter, float toGround, float load) noexcept {
    float lo = 1e-6f, hi = 2e-3f, base = 0, collector = 0, amps = 0;
    for (int k = 0; k < 24; ++k) {
        amps = 0.5f * (lo + hi);
        const float into = amps / (kBeta + 1.0f);
        base = kVt * std::log((amps - into) / kIsBjt) + amps * emitter;
        collector = base + kFeedback * (base / toGround + into);
        ((kSupply - collector) / kCollector - amps - base / toGround - collector * load > 0.0f ? lo : hi) = amps;
    }
    stage.base.fill(kBaseAmps, [&](float wanted) {
        float a = -8.0f, b = 0.1f;  // on the base-emitter voltage
        const auto extra = [&](float v) { return amps * std::expm1(v / kVt); };
        for (int k = 0; k < 28; ++k) {
            const float v = 0.5f * (a + b), i = extra(v);
            (i + kReference * (v + i * emitter) < wanted ? a : b) = v;
        }
        const float v = wanted == 0.0f ? 0.0f : 0.5f * (a + b), slope = (extra(v) + amps) / kVt, rise = 1.0f + slope * emitter;
        return Table::Point{v + extra(v) * emitter, rise / (slope + kReference * rise)};
    });
    return base - collector;
}

void BigFuzzEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    const float four = 4.0f * sampleRate_, period = 0.5f / sampleRate_;  // 2/T and T at twice the node's rate
    capG_ = four * kFeedbackC;
    feedG_ = capG_ + 1.0f / kFeedback;
    feedR_ = 1.0f / feedG_;
    step1_ = period / (kC1 * kR1);
    step3_ = period / kC3;
    step4_ = period / kC4;
    step6_ = period / kC6;
    step7_ = period / (kC7 * kR7);
    g10_ = four * kC10;
    g11_ = four * kC11;

    ceiling_ = kSaturated - bias(one_, kR3, kR2, 0.0f);
    bias(two_, kR9, kR8, 0.0f);
    bias(three_, kR9, kR8, 1.0f / (kR17 + kPot + kR18));
    diodes_.fill(kDiodeAmps, [this](float amps) {
        const auto pair = [](float v) { return 2.0f * kIsDiode * std::sinh(v / kNVt); };
        float a = -0.8f, b = 0.8f;
        for (int k = 0; k < 24; ++k) {
            const float v = 0.5f * (a + b);
            (feedG_ * (v + kRsDiode * pair(v)) + pair(v) < amps ? a : b) = v;
        }
        const float v = amps == 0.0f ? 0.0f : 0.5f * (a + b);
        const float slope = 2.0f * kIsDiode / kNVt * std::cosh(v / kNVt), rise = 1.0f + kRsDiode * slope;
        return Table::Point{v + kRsDiode * pair(v), rise / (feedG_ * rise + slope)};
    });

    // The output stage stays in its linear range: its gain with the volume pot as its load, and C13
    const float amps = (kSupply * kR19 / (kR19 + kR20) - 0.63f) / (kR21 + kR19 * kR20 / (kR19 + kR20) / (kBeta + 1.0f));
    gain4_ = kR22 * kBeta / (kBeta + 1.0f) / (kR21 + kVt / amps);
    back13_ = 1.0f / (kC13 * (kPot + kR22) * sampleRate_);

    glide_ = std::min(1.0f, kGroup / (0.020f * sampleRate_));
    levelGlide_ = std::min(1.0f, 1.0f / (0.010f * sampleRate_));
    reset();
}

void BigFuzzEffect::reset() noexcept {
    one_.reset();
    two_.reset();
    three_.reset();
    z1_ = z3_ = z4_ = z7_ = s10_ = s11_ = z12_ = z13_ = 0.0f;
    up_.reset();
    down_.reset();
    left_ = 0;
    first_ = true;
}

void BigFuzzEffect::setSustain(float sustain) noexcept {
    const float top = kPot * (1.0f - sustain) + kEnd, bottom = kPot * sustain + kEnd + kR6;
    const float wiper = 1.0f / (1.0f / top + 1.0f / bottom + 1.0f / kR7);
    potIn_ = (1.0f - wiper / top) / top;
    potBack_ = wiper / (top * kR7);
    potShare_ = bottom / (top + bottom);
    potG_ = 1.0f / (kR7 + top * potShare_);
    potStep_ = step4_ * potG_;
}

// The pot fades between the low-pass (R17, C10) and the high-pass (C11, R18); its wiper feeds C12 and the output stage's base
void BigFuzzEffect::setTone(float tone) noexcept {
    const float next = 1.0f / kR19 + 1.0f / kR20 + 1.0f / ((kBeta + 1.0f) * (kR21 + 85.0f));
    toLo_ = 1.0f / (kPot * tone + kEnd);
    toHi_ = 1.0f / (kPot * (1.0f - tone) + kEnd);
    sum_ = 1.0f / (toLo_ + toHi_ + next);
    hold_ = next * sum_;
    step12_ = next * 0.5f / (sampleRate_ * kC12);
    const float m11 = 1.0f / kR17 + g10_ + toLo_ * (1.0f - toLo_ * sum_), m22 = g11_ + 1.0f / kR18 + toHi_ * (1.0f - toHi_ * sum_);
    const float m12 = toLo_ * toHi_ * sum_, scale = 1.0f / (m11 * m22 - m12 * m12);
    a11_ = m22 * scale;
    a12_ = m12 * scale;
    a22_ = m11 * scale;
    // What the third stage sees: a conductance, and how much of each side's current comes back
    loadLo_ = a11_ / kR17 + a12_ * g11_;
    loadHi_ = a12_ / kR17 + a22_ * g11_;
    loadG_ = (1.0f - loadLo_) / kR17 + (1.0f - loadHi_) * g11_;
}

// The current that enters at both ends leaves by the emitter; what enters at the base and does not go into the transistor crosses the feedback.
// One Newton step from the last solution: at twice the rate more of them change nothing
template <bool kDiodes>
inline float BigFuzzEffect::solve(Stage& stage, float baseAmps, float baseG, float collectorAmps, float collectorG) noexcept {
    constexpr float kInto = 1.0f / (kBeta + 1.0f);
    const float spare = kReference - baseG - collectorG, shift = kDiodes ? stage.blocked : 0.0f;
    const float sent = baseAmps + collectorAmps + collectorG * stage.u + spare * stage.b;
    const Table::Point base = stage.base.at(sent);
    // b is in `sent` too: 1 / (1 - spare slope), to the second order
    const float loop = spare * base.slope, lift = 1.0f + loop + loop * loop;
    const float follow = base.slope * collectorG * lift;  // of b with u
    const float b = stage.b + (base.y - stage.b) * lift;
    const float through = baseAmps + stage.back - feedG_ * shift - baseG * b - (sent - kReference * b) * kInto;
    Table::Point across;
    if constexpr (kDiodes) {
        across = diodes_.at(through);
    } else {
        across = {through * feedR_, feedR_};
        if (across.y > ceiling_) across = {ceiling_, 0.0f};
    }
    const float u = stage.u - (stage.u - shift - across.y) / (1.0f + across.slope * (baseG * follow + (collectorG - kReference * follow) * kInto));
    if constexpr (kDiodes) stage.blocked += step6_ * (through - feedG_ * (u - shift));
    stage.back = 2.0f * capG_ * u - stage.back;
    stage.u = u;
    stage.b = b;
    return b - u;
}

inline float BigFuzzEffect::tick(float x) noexcept {
    // Each stage sees the next one's base where it was a half sample ago: it hardly moves
    const float afterPot = potBack_ * (z4_ + two_.b);
    const float c1 = solve<false>(one_, (x - z1_) * kG1, kG1 + 1.0f / kR2, potIn_ * z3_ + afterPot, kGc + potIn_);
    z1_ += step1_ * (x - z1_ - one_.b);
    const float top = c1 - z3_, wiper = top * potShare_;
    z3_ += step3_ * (top * potIn_ - afterPot);

    const float c2 = solve<true>(two_, (wiper - z4_) * potG_, potG_ + 1.0f / kR8, (z7_ + three_.b) * kG7, kGc + kG7);
    z4_ += potStep_ * (wiper - z4_ - two_.b);

    const float hold = z12_ * hold_;
    const float intoLo = s10_ + hold * toLo_, intoHi = hold * toHi_ - s11_;
    const float lo0 = a11_ * intoLo + a12_ * intoHi, hi0 = a12_ * intoLo + a22_ * intoHi;
    const float c3 = solve<true>(three_, (c2 - z7_) * kG7, kG7 + 1.0f / kR8, lo0 * kG17 + hi0 * g11_ + s11_, kGc + loadG_);
    z7_ += step7_ * (c2 - z7_ - three_.b);

    const float lo = loadLo_ * c3 + lo0, hi = loadHi_ * c3 + hi0;
    s10_ = 2.0f * g10_ * lo - s10_;
    s11_ = 2.0f * g11_ * (c3 - hi) - s11_;
    const float toned = (lo * toLo_ + hi * toHi_) * sum_ + hold - z12_;
    z12_ += step12_ * toned;
    return toned;
}

void BigFuzzEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float sustain = std::clamp(params[kSustain], 0.0f, 10.0f) * 0.1f, tone = std::clamp(params[kTone], 0.0f, 10.0f) * 0.1f;
    const float level = std::clamp(params[kVolume], 0.0f, 10.0f) * 0.1f * (kPot / (kPot + kR22)) / kVoltsFullScale;
    if (first_) {
        sustain_ = sustain;
        tone_ = tone;
        level_ = level;
        setSustain(sustain_);
        setTone(tone_);
        first_ = false;
    }

    const float* in = input.channels[0];
    float* out = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        if (left_ == 0) {
            if (sustain_ != sustain) {
                sustain_ = std::fabs(sustain - sustain_) < 1e-3f ? sustain : sustain_ + glide_ * (sustain - sustain_);
                setSustain(sustain_);
            }
            if (tone_ != tone) {
                tone_ = std::fabs(tone - tone_) < 1e-3f ? tone : tone_ + glide_ * (tone - tone_);
                setTone(tone_);
            }
            left_ = kGroup;
        }
        --left_;
        level_ += levelGlide_ * (level - level_);
        float first, second;
        up_.up(in[i] * kVoltsFullScale, first, second);
        first = tick(first);
        second = tick(second);
        const float collector = -gain4_ * down_.down(first, second) - z13_;
        z13_ += back13_ * collector;
        out[i] = collector * level_;
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate BigFuzzEffect::estimateCost() const {
    CostEstimate c;
    c.name = "big_fuzz";
    c.macsPerSample = 2.0 * (3.0 * 30.0 + 35.0) + 12.0;  // three stages and the tone control twice, the half-bands
    c.otherOpsPerSample = 160.0;                         // ASSUMED: the tables, divisions and states
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
