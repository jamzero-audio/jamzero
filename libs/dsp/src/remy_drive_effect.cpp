#include "jamzero/dsp/remy_drive_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

// Parts of the published schematic, named as in reference.py (tests/fixtures/remy_drive). Left out: R1 (with C2, a low-pass at 160 kHz)
constexpr float kC3 = 22e-9f, kR2 = 1e6f, kC2 = 1e-9f;  // C2 also divides what C3 lets through
constexpr float kC7 = 2.2e-6f, kR7 = 47.0f, kC8 = 4.7e-6f, kR8 = 560.0f, kDistortionPot = 100e3f, kC9 = 100e-12f;
constexpr float kC10 = 4.7e-6f, kR10 = 1000.0f;
constexpr float kFilterPot = 100e3f, kR15 = 1500.0f, kC11 = 3.3e-9f;
constexpr float kC12 = 22e-9f, kR12 = 1e6f, kR13 = 10e3f, kC13 = 1e-6f, kVolumePot = 100e3f;
constexpr float kEnd = 1.0f;  // what is left of a pot at the end of its track (ohm)

// The LM308 with its 30 pF: ASSUMED 0.3 V/us, an input pair without emitter resistors (so about 0.9 MHz of gain-bandwidth) and swings set on captures of
// two pedals: it reaches one supply before the other, so a loud note gets a second harmonic
constexpr float kVoltsPerSecond = 0.3e6f, kPairVolts = 2.0f * 0.02585f, kSwingUp = 4.2f, kSwingDown = 3.5f;
// Silicon diode: the 1N4148's usual model
constexpr float kIs = 2.52e-9f, kNVt = 1.752f * 0.02585f, kRs = 0.568f;
constexpr float kTableAmps = 6e-3f;  // more than the op amp sends
// 2N5458: the usual model's threshold and gain
constexpr float kJfetOff = 2.882f, kJfetBeta = 488.9e-6f;

// How far along its track a pot is: the usual audio taper, two straight lines that meet at half a turn (16%, set on captures of two pedals)
float audioTaper(float knob) {
    constexpr float kHalf = 0.16f;
    return knob < 0.5f ? 2.0f * kHalf * knob : kHalf + (1.0f - kHalf) * (2.0f * knob - 1.0f);
}

}  // namespace

void RemyDriveEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    const float two = 2.0f * sampleRate_, four = 2.0f * two;  // 2/T at the node's rate and at twice that
    const auto leg = [four](float r, float c, float& g, float& back) {
        const float z = 1.0f / (four * c);
        g = 1.0f / (r + z);
        back = 2.0f * z * g;
    };
    leg(kR7, kC7, legA_, backA_);
    leg(kR8, kC8, legB_, backB_);
    leg(kR10, kC10, in10_, back10_);
    g9_ = four * kC9;
    slew_ = kVoltsPerSecond / two;
    in3_ = kC3 / (kC3 + kC2) / (1.0f + 1.0f / (two * (kC3 + kC2) * kR2));
    back3_ = 2.0f / (two * (kC3 + kC2) * kR2 + 1.0f);
    gate_ = 1.0f / (1.0f + 1.0f / (two * kC12 * kR12));
    dc_ = 1.0f / (1.0f + 1.0f / (two * kC13 * kVolumePot));
    glide_ = std::min(1.0f, kGroup / (0.020f * sampleRate_));
    levelGlide_ = std::min(1.0f, 1.0f / (0.010f * sampleRate_));

    // The follower around its rest: s = R beta (x - s + off)^2, so its slopes by derivation
    const float load = 1.0f / (1.0f / kR13 + 1.0f / kVolumePot);
    float rest = 0.0f, top = kJfetOff;
    for (int k = 0; k < 24; ++k) {
        const float s = 0.5f * (rest + top), over = kJfetOff - s;
        (kR13 * kJfetBeta * over * over > s ? rest : top) = s;
    }
    const float gm = 2.0f * load * kJfetBeta * (kJfetOff - rest), curve = load * kJfetBeta, open = 1.0f / (1.0f + gm);
    bend1_ = gm * open;
    bend2_ = curve * open * open * open;
    bend3_ = -2.0f * curve * curve * open * open * open * open * open;

    tanh_.fill(6.0f, [](float x) {
        const float y = std::tanh(x);
        return CurveTable<256>::Point{y, 1.0f - y * y};
    });
    // The diodes' voltage with the filter open, against the current sent into them, the filter and R10: by bisection on the junction
    setFilter(0.0f);
    const float g = in10_ + branch_;
    diodes_.fill(kTableAmps, [&](float amps) {
        const auto pair = [](float v) { return 2.0f * kIs * std::sinh(v / kNVt); };
        const float sign = amps < 0.0f ? -1.0f : 1.0f;
        float a = 0.0f, b = 0.9f;
        for (int k = 0; k < 24; ++k) {
            const float v = 0.5f * (a + b);
            (g * (v + kRs * pair(v)) + pair(v) < sign * amps ? a : b) = v;
        }
        const float v = amps == 0.0f ? 0.0f : 0.5f * (a + b);  // silence stays silence
        const float slope = 2.0f * kIs / kNVt * std::cosh(v / kNVt), rise = 1.0f + kRs * slope;
        return CurveTable<512>::Point{sign * (v + kRs * pair(v)), rise / (g * rise + slope)};
    });
    reset();
}

void RemyDriveEffect::reset() noexcept {
    s3_ = sA_ = sB_ = s9_ = s10_ = s11_ = s12_ = s13_ = amp_ = pair_ = volts_ = 0.0f;
    up_.reset();
    down_.reset();
    left_ = 0;
    first_ = true;
}

void RemyDriveEffect::setDistortion(float knob) noexcept {
    feed_ = 1.0f / (kDistortionPot * audioTaper(knob) + kEnd) + g9_;
    node_ = 1.0f / (legA_ + legB_ + feed_);
    share_ = feed_ * node_;
    // The loop is far faster than a step at low gain and slower at full gain: the weights that are exact for both
    const float speed = share_ * slew_ / kPairVolts;
    const float weight = speed < 0.02f ? 0.5f + speed / 12.0f : 1.0f / (1.0f - std::exp(-speed)) - 1.0f / speed;
    now_ = weight * slew_;
    before_ = slew_ - now_;
    pull_ = share_ * now_ / kPairVolts;
    ease_ = 1.0f / (1.0f + pull_);
}

void RemyDriveEffect::setFilter(float knob) noexcept {
    // C11 with the 1 Mohm behind it, which takes up to 9% of the level when the pot is at its end
    const float free = 1.0f / (4.0f * sampleRate_ * kC11);
    loaded_ = 1.0f / (1.0f + free / kR12);
    const float z = free * loaded_;
    branch_ = 1.0f / (kFilterPot * audioTaper(knob) + kR15 + kEnd + z);
    spare_ = 1.0f / (kR15 + kEnd + z) - branch_;
    back11_ = z * branch_;
}

inline float RemyDriveEffect::half(float plus) noexcept {
    // The op amp: its output moves by slew x tanh(u), u its input over the pair's 52 mV, which depends on that output: u + K tanh(u) = q
    const float held = (legA_ * sA_ + legB_ * sB_ - s9_) * node_, from = amp_ + before_ * pair_;
    const float q = (plus - held - share_ * from) * (1.0f / kPairVolts), size = std::fabs(q);
    const float u = std::max(size * ease_, size - pull_);  // both close to the root: one Newton step is enough
    float t = 1.0f;
    if (u < 6.0f) {
        const auto [y, slope] = tanh_.at(u);
        t = y + slope * (size - u - pull_ * y) / (1.0f + pull_ * slope);
    }
    pair_ = q < 0.0f ? -t : t;
    amp_ = std::clamp(from + now_ * pair_, -kSwingDown, kSwingUp);
    const float minus = share_ * amp_ + held;
    sA_ += backA_ * (minus - sA_);
    sB_ += backB_ * (minus - sB_);
    s9_ += 2.0f * (g9_ * (amp_ - minus) - s9_);

    // R10 sends its current into the diodes and the filter
    const float rest = loaded_ * s11_;
    const float sent = in10_ * (amp_ - s10_) + branch_ * rest;
    const auto [y, slope] = diodes_.at(sent + spare_ * volts_);
    const float v = volts_ - (volts_ - y) / (1.0f - spare_ * slope);
    volts_ = v;
    s10_ += back10_ * (amp_ - s10_ - v);
    const float out = rest + back11_ * (v - rest);
    s11_ = 2.0f * out - s11_;
    return out;
}

inline float RemyDriveEffect::tick(float x) noexcept {
    const float plus = in3_ * x - s3_;
    s3_ += back3_ * plus;
    float first, second;
    up_.up(plus, first, second);
    first = half(first);
    second = half(second);
    const float filtered = down_.down(first, second);

    const float gate = gate_ * (filtered - s12_);
    s12_ += 2.0f * (filtered - s12_ - gate);
    const float source = gate * (bend1_ + gate * (bend2_ + gate * bend3_));
    const float out = dc_ * (source - s13_);
    s13_ += 2.0f * (source - s13_ - out);
    return out;
}

void RemyDriveEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float distortion = std::clamp(params[kDistortion], 0.0f, 10.0f) * 0.1f, filter = std::clamp(params[kFilter], 0.0f, 10.0f) * 0.1f;
    const float knob = std::clamp(params[kVolume], 0.0f, 10.0f) * 0.1f;
    const float level = knob * knob / kVoltsFullScale;
    if (first_) {
        distortion_ = distortion;
        filter_ = filter;
        level_ = level;
        setDistortion(distortion_);
        setFilter(filter_);
        first_ = false;
    }

    const float* in = input.channels[0];
    float* out = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        if (left_ == 0) {
            if (distortion_ != distortion) {
                distortion_ = std::fabs(distortion - distortion_) < 1e-3f ? distortion : distortion_ + glide_ * (distortion - distortion_);
                setDistortion(distortion_);
            }
            if (filter_ != filter) {
                filter_ = std::fabs(filter - filter_) < 1e-3f ? filter : filter_ + glide_ * (filter - filter_);
                setFilter(filter_);
            }
            left_ = kGroup;
        }
        --left_;
        level_ += levelGlide_ * (level - level_);
        out[i] = tick(in[i] * kVoltsFullScale) * level_;
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate RemyDriveEffect::estimateCost() const {
    CostEstimate c;
    c.name = "remy_drive";
    c.macsPerSample = 12.0 + 2.0 * 40.0 + 10.0;  // the ends, the op amp and the diodes twice, the half-bands
    c.otherOpsPerSample = 110.0;                 // ASSUMED: the states, four table reads and four divisions, the clamps
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
