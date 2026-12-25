#include "jamzero/dsp/metal_2_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

// Parts of the service schematic (April 1991), its numbers. Left out: the switching, C22 and C26 (above 30 kHz) and the coupling capacitors, which are one high-pass
// before the clipping and one after
constexpr float kC33 = 15e-9f, kR43 = 90.9e3f;  // 100k with R47, 1M
constexpr float kC34 = 27e-9f, kC35 = 10e-9f, kR46 = 2.2e3f, kR53 = 47e3f, kR44 = 220e3f, kC32 = 100e-12f;
constexpr float kR45 = 10e3f, kR42 = 10e3f, kC31 = 47e-9f, kC29 = 33e-9f, kR40 = 100e3f;
constexpr float kR41 = 1e3f, kC30 = 10e-6f, kR51 = 1e3f, kC28 = 47e-12f, kDistortionPot = 250e3f;
constexpr float kC27 = 10e-6f, kR33 = 2.2e3f, kR32 = 10e3f, kR31 = 4.7e3f, kC23 = 15e-9f, kR29 = 100e3f;
constexpr float kC24 = 15e-9f, kC25 = 1.5e-9f, kR34 = 1e3f, kR36 = 47e3f;
constexpr float kC20 = 220e-9f, kC17 = 47e-9f, kR27 = 470.0f, kR25 = 470e3f, kR30 = 3.3e3f;
constexpr float kR14 = 22e3f, kR15 = 22e3f, kTonePot = 100e3f, kR61 = 2.2e3f, kC44 = 10e-9f;
constexpr float kC8 = 220e-9f, kC9 = 47e-9f, kR12 = 2.2e3f, kR13 = 100e3f;
constexpr float kMidPot = 100e3f, kR50 = 330.0f, kFreqPot = 50e3f, kR48 = 2.2e3f, kR39 = 1e6f, kC36 = 22e-9f, kC43 = 8.2e-9f;
constexpr float kBefore = 5.2f, kAfter = 6.5f;  // hertz: C42 and C39, then C21 and C11
constexpr float kEnd = 50.0f;       // what is left of a pot at the end of its track (ohm)

// The resonators' followers: 2SC3378GR at 0.39 mA into 10 kohm, 0.34 mA for the one biased through 470 kohm
constexpr float kRe = 67.0f, kReLow = 76.0f, kBeta = 300.0f, kEmitter = 10e3f;
// The M5218's swing around the 4.5 V it rests at, set on captures of a pedal: it reaches one supply before the other
constexpr float kSwingUp = 4.0f, kSwingDown = 3.3f;
// Silicon diode: the 1N4148's usual model for the 1SS133
constexpr float kIs = 2.52e-9f, kNVt = 1.752f * 0.02585f, kRs = 0.568f;
constexpr float kTableAmps = 2.4e-3f;  // more than the op amp sends

constexpr float kTwoPi = 6.2831853f;

// Shares of the tracks against the knobs (0..1), set on captures of two pedals: the distortion is nearly a power, the low, mid and high turn fast around
// their flat middle and little at both ends, the mid's frequency is a reversed audio taper
float distortionTrack(float knob) { return knob * knob * std::sqrt(knob); }
float toneTrack(float knob) {
    const float off = 2.0f * knob - 1.0f, left = 1.0f - std::fabs(off), turn = 0.5f * (1.0f - left * left * left);
    return off < 0.0f ? 0.5f - turn : 0.5f + turn;
}
float freqTrack(float knob) { return knob > 0.5f ? 0.68f + 0.32f * knob : 1.68f * knob; }

// 2C/T, so that a resonance at `hz` stays there
float conductance(float farads, float hz, float rate) { return farads * kTwoPi * hz / std::tan(0.5f * kTwoPi * hz / rate); }

inline float swing(float v) { return std::clamp(v, -kSwingDown, kSwingUp); }

}  // namespace

void Metal2Effect::Resonator::set(float c1, float c2, float series, float bias, float load, float re, float beta) noexcept {
    g1 = c1;
    g2 = c2;
    // Follower: its emitter current is a x base - b x top
    const float bend = 1.0f / (1.0f + re * (1.0f / series + 1.0f / load));
    const float a = (1.0f / series + 1.0f / load) * bend, b = bend / series, less = 1.0f / (beta + 1.0f);
    const float d = 1.0f / (g2 + 1.0f / bias + a * less);
    bA = (g2 + b * less) * d;
    b2 = -d;
    const float pass = 1.0f - re * a;
    yA = g2 * (1.0f - bA) + (1.0f - bA * pass - re * b) / series;
    y2 = -g2 * b2 - 1.0f - b2 * pass / series;
    open = 1.0f / (g1 + yA);
    g = yA * g1 * open;
}

inline float Metal2Effect::Resonator::step(float v) noexcept {
    const float top = (g1 * v - s1 - y2 * s2) * open;
    const float i = yA * top + y2 * s2;
    const float base = bA * top + b2 * s2;
    s1 += 2.0f * i;
    s2 += 2.0f * (g2 * (top - base) - s2);
    return i;
}

void Metal2Effect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    const float two = 2.0f * sampleRate_, four = 2.0f * two;  // 2/T at the node's rate and at twice that
    in_ = 1.0f / (1.0f + 1.0f / (four * kC33 * kR43));

    hump_.set(four * kC34, four * kC35, kR46, kR53, kEmitter, kRe, kBeta);
    g32_ = four * kC32;
    feed1_ = 1.0f / (1.0f / kR44 + g32_);
    ease1_ = 1.0f / (hump_.g + 1.0f / kR44 + g32_);

    // R45 and R42 as one source, C31, then C29 into R40
    g31_ = four * kC31;
    g29_ = four * kC29;
    series29_ = 1.0f / (kR40 + 1.0f / g29_);
    node31_ = 1.0f / (1.0f / kR45 + 1.0f / kR42 + g31_ + series29_);

    leg_ = 1.0f / (kR41 + 1.0f / (four * kC30));
    back30_ = 2.0f / (four * kC30);
    g28_ = four * kC28;

    // The diodes see R33 with C27, and R32 with what follows
    const float z27 = 1.0f / (four * kC27), z23 = 1.0f / (four * kC23);
    send_ = 1.0f / (kR33 + z27);
    back27_ = 2.0f * z27 * send_;
    branch23_ = 1.0f / (kR31 + z23);
    back23_ = 2.0f * z23 * branch23_;
    tap_ = 1.0f / (1.0f / kR32 + branch23_ + 1.0f / kR29);
    load_ = (1.0f - tap_ / kR32) / kR32;
    join_ = tap_ / kR32;
    const float g = send_ + load_;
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

    low_.set(two * kC20, two * kC17, kR27, kR25, kEmitter, kReLow, kBeta);
    high_.set(conductance(kC24, 4900.0f, sampleRate_), conductance(kC25, 4900.0f, sampleRate_), kR34, kR36, kEmitter, kRe, kBeta);
    bass_.set(two * kC8, two * kC9, kR12, kR13, 1e9f, 0.0f, 1e9f);
    const float g44 = conductance(kC44, 5000.0f, sampleRate_);
    treble_ = 1.0f / (kR61 + 1.0f / g44);
    trebleBack_ = 2.0f / g44 * treble_;
    before_ = 1.0f / (1.0f + kTwoPi * kBefore / two);
    after_ = 1.0f / (1.0f + kTwoPi * kAfter / two);

    glide_ = std::min(1.0f, kGroup / (0.020f * sampleRate_));
    levelGlide_ = std::min(1.0f, 1.0f / (0.010f * sampleRate_));
    reset();
}

void Metal2Effect::reset() noexcept {
    for (Resonator* r : {&hump_, &low_, &high_, &bass_}) r->s1 = r->s2 = 0.0f;
    s33_ = s32_ = s31_ = s29_ = s30_ = s28_ = s27_ = s23_ = s44_ = s36_ = s43_ = sBefore_ = sAfter_ = 0.0f;
    up_.reset();
    down_.reset();
    left_ = 0;
    first_ = true;
}

void Metal2Effect::setDistortion(float knob) noexcept {
    const float back = 1.0f / (kDistortionPot * distortionTrack(knob) + kR51) + g28_;
    feed2_ = 1.0f / back;
    ease2_ = 1.0f / (leg_ + back);
    held2_ = back;
}

void Metal2Effect::setTone(float low, float high) noexcept {
    // Each pot joins the op amp's two inputs, its wiper to a branch to ground: near the inverting one it boosts, near the other it cuts
    const auto pot = [](float knob, float g, float& eff, float& share, float& top, float& end, float& t) {
        const float track = toneTrack(knob), p = kTonePot * track + kEnd, m = kTonePot * (1.0f - track) + kEnd;
        eff = 1.0f / (1.0f + g * p * m / (p + m));  // the branch behind the two halves in parallel
        share = m / (p + m);                        // of its current that comes from the non-inverting input
        top = 1.0f / p;
        end = 1.0f / m;
        t = 1.0f / (g + top + end);
    };
    pot(low, bass_.g, bassE_, bassP_, bassTop_, bassEnd_, bassT_);
    pot(high, treble_, trebleE_, trebleP_, trebleTop_, trebleEnd_, trebleT_);
    bassG_ = bass_.g * bassE_;
    trebleG_ = treble_ * trebleE_;
    held4_ = 1.0f / (1.0f + kR14 * (bassP_ * bassG_ + trebleP_ * trebleG_));

    // Against its supply the op amp no longer holds its inputs together: two equations
    const float pp = 1.0f / kR14 + bassTop_ * (1.0f - bassTop_ * bassT_) + trebleTop_ * (1.0f - trebleTop_ * trebleT_);
    const float mm = 1.0f / kR15 + bassEnd_ * (1.0f - bassEnd_ * bassT_) + trebleEnd_ * (1.0f - trebleEnd_ * trebleT_);
    const float pm = -bassTop_ * bassEnd_ * bassT_ - trebleTop_ * trebleEnd_ * trebleT_;
    const float det = 1.0f / (pp * mm - pm * pm);
    mPP_ = mm * det;
    mMM_ = pp * det;
    mPM_ = -pm * det;
}

void Metal2Effect::setMid(float mid, float freq) noexcept {
    mid_ = (kR50 + kMidPot * toneTrack(mid)) / (kMidPot + 2.0f * kR50);
    const float r = kFreqPot * (1.0f - freqTrack(freq)) + kR48 + kEnd;
    // The bridge's resonance is at 1 / (2 pi R sqrt(C36 C43)): kept there by its capacitors, tan(x)/x by its series
    const float x = 1.0f / (2.0f * sampleRate_ * r * std::sqrt(kC36 * kC43)), fit = 1.0f - x * x * (1.0f / 3.0f) + x * x * x * x * (4.0f / 45.0f);
    g36_ = 2.0f * sampleRate_ * kC36 * fit;
    g43_ = 2.0f * sampleRate_ * kC43 * fit;
    arm_ = 1.0f / (r + 1.0f / g36_);
    wienE_ = 1.0f / (arm_ + 1.0f / r + 1.0f / kR39 + g43_);
    wien_ = arm_ * wienE_;
    bridge_ = 1.0f / (1.0f - 2.0f * mid_ * wien_);
}

inline float Metal2Effect::half(float volts) noexcept {
    // First op amp: its hump is the resonator from its inverting input to ground
    float plus = in_ * (volts - s33_);
    s33_ += 2.0f * (volts - s33_ - plus);
    float hold = plus;
    float out = plus + (hump_.g * plus + hump_.j() + s32_) * feed1_;
    if (out > kSwingUp || out < -kSwingDown) {
        out = swing(out);
        hold = (out / feed1_ - s32_ - hump_.j()) * ease1_;
    }
    hump_.step(hold);
    s32_ += 2.0f * (g32_ * (out - hold) - s32_);

    // The filter between them
    const float into = series29_ * (s29_ / g29_);
    const float node = (out / kR45 + s31_ + into) * node31_;
    s31_ += 2.0f * (g31_ * node - s31_);
    const float through = series29_ * node - into;
    s29_ += 2.0f * through;
    plus = through * kR40;

    // Second op amp
    const float rest = leg_ * s30_;
    hold = plus;
    out = plus + (leg_ * plus - rest + s28_) * feed2_;
    if (out > kSwingUp || out < -kSwingDown) {
        out = swing(out);
        hold = (out * held2_ - s28_ + rest) * ease2_;
    }
    s30_ += back30_ * (leg_ * hold - rest);
    s28_ += 2.0f * (g28_ * (out - hold) - s28_);

    // The diodes, and the filter that takes 10 dB of the treble
    const float back = branch23_ * s23_ * tap_;
    const float v = diodes_.at(send_ * (out - s27_) + back / kR32).y;
    s27_ += back27_ * (out - s27_ - v);
    const float filtered = join_ * v + back;
    s23_ += back23_ * (filtered - s23_);
    return filtered;
}

inline float Metal2Effect::tick(float x) noexcept {
    const float played = before_ * (x - sBefore_);
    sBefore_ += 2.0f * (x - sBefore_ - played);
    float first, second;
    up_.up(played, first, second);
    first = half(first);
    second = half(second);
    const float plus = down_.down(first, second);

    // The two peaks, then the inverter
    float hold = plus;
    const float jPeaks = low_.j() + high_.j(), gPeaks = low_.g + high_.g;
    float out = plus + kR30 * (gPeaks * plus + jPeaks);
    if (out > kSwingUp || out < -kSwingDown) {
        out = swing(out);
        hold = (out / kR30 - jPeaks) / (gPeaks + 1.0f / kR30);
    }
    low_.step(hold);
    high_.step(hold);
    const float in = -out;

    // Low and high
    const float jb = bass_.j(), jt = -treble_ * s44_;
    const float eb = jb * bassE_, et = jt * trebleE_;
    const float v = (in - kR14 * (bassP_ * eb + trebleP_ * et)) * held4_;
    const float ib = bassG_ * v + eb, it = trebleG_ * v + et;
    out = v + kR15 * ((1.0f - bassP_) * ib + (1.0f - trebleP_) * it);
    float vb, vt;  // the wipers
    if (out > kSwingUp || out < -kSwingDown) {
        out = swing(out);
        const float p = in / kR14 - bassTop_ * bassT_ * jb - trebleTop_ * trebleT_ * jt;
        const float m = out / kR15 - bassEnd_ * bassT_ * jb - trebleEnd_ * trebleT_ * jt;
        const float vp = mPP_ * p + mPM_ * m, vm = mPM_ * p + mMM_ * m;
        vb = (bassTop_ * vp + bassEnd_ * vm - jb) * bassT_;
        vt = (trebleTop_ * vp + trebleEnd_ * vm - jt) * trebleT_;
    } else {
        vb = bassE_ * v - (1.0f - bassE_) * jb / bass_.g;
        vt = trebleE_ * v + (1.0f - trebleE_) * s44_;
    }
    bass_.step(vb);
    s44_ += trebleBack_ * (vt - s44_);

    // The mid: an inverter whose bridge brings back a band of what is between its input and its output
    const float into = arm_ * s36_ / g36_;
    const float held = (s43_ - into) * wienE_;
    float tap = ((1.0f - 2.0f * mid_) * out + 2.0f * mid_ * held) * bridge_;
    float last = 2.0f * (wien_ * tap + held) - out;
    if (last > kSwingUp || last < -kSwingDown) {
        last = swing(last);
        tap = out + mid_ * (last - out);
    }
    const float band = wien_ * tap + held;
    s36_ += 2.0f * (arm_ * (tap - band) - into);
    s43_ += 2.0f * (g43_ * band - s43_);

    const float y = after_ * (last - sAfter_);
    sAfter_ += 2.0f * (last - sAfter_ - y);
    return y;
}

void Metal2Effect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    std::array<float, 6> aim;
    for (size_t k = 0; k < aim.size(); ++k) aim[k] = std::clamp(params[k], 0.0f, 10.0f) * 0.1f;
    aim[kLevel] = aim[kLevel] * aim[kLevel] / kVoltsFullScale;
    if (first_) {
        knobs_ = aim;
        setDistortion(knobs_[kDistortion]);
        setTone(knobs_[kLow], knobs_[kHigh]);
        setMid(knobs_[kMid], knobs_[kMidFreq]);
        first_ = false;
    }

    const auto move = [&](Param k) {
        if (knobs_[k] == aim[k]) return false;
        knobs_[k] = std::fabs(aim[k] - knobs_[k]) < 1e-3f ? aim[k] : knobs_[k] + glide_ * (aim[k] - knobs_[k]);
        return true;
    };
    const float* in = input.channels[0];
    float* out = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        if (left_ == 0) {
            if (move(kDistortion)) setDistortion(knobs_[kDistortion]);
            const bool low = move(kLow), high = move(kHigh), mid = move(kMid), freq = move(kMidFreq);
            if (low || high) setTone(knobs_[kLow], knobs_[kHigh]);
            if (mid || freq) setMid(knobs_[kMid], knobs_[kMidFreq]);
            left_ = kGroup;
        }
        --left_;
        knobs_[kLevel] += levelGlide_ * (aim[kLevel] - knobs_[kLevel]);
        out[i] = tick(in[i] * kVoltsFullScale) * knobs_[kLevel];
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate Metal2Effect::estimateCost() const {
    CostEstimate c;
    c.name = "metal_2";
    c.macsPerSample = 90.0 + 2.0 * 50.0;  // the peaks and the controls, the two op amps and the diodes twice
    c.otherOpsPerSample = 130.0;          // ASSUMED: the states, two table reads, the comparisons
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
