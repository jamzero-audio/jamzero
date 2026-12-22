#include "jamzero/dsp/round_fuzz_effect.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::dsp {

namespace {

// Parts, named as in reference.py (tests/fixtures/round_fuzz); the pickup is a single coil, ASSUMED
constexpr float kPickupR = 7e3f, kPickupL = 2.5f;
constexpr float kR1 = 100e3f, kR2 = 33e3f, kR4 = 470.0f, kFuzzPot = 1e3f, kVolumePot = 500e3f;
constexpr float kC1 = 1e-6f, kC2 = 10e-9f, kC3 = 20e-6f;  // C1 is 2.2 uF on the schematic: 1 matches four real pedals better (doc/MEASUREMENTS.md)
constexpr float kEnd = 1.0f, kSupply = 9.0f, kVt = 0.025865f;  // what is left of a pot at the end of its track (ohm); the battery (V); 27 C

constexpr float kFarAmps = 4e-4f, kSpan = 1.0f;  // ranges of the tables (A, V)
constexpr int kMostSteps = 10;       // of the equation: one or two on average, more on an edge of the output
constexpr float kMiddleBias = 5.0f, kBiasStep = 0.12f;  // R3 is multiplied by e^(step) per unit: 4.5 to 15k (germanium), what real pedals have and more
constexpr float kBiasMove = 2.0f;    // the most the bias moves at once: a jump goes by steps too small to click
constexpr float kClose = 1e-3f;      // a step this small is the last one (V)

// A transistor with a resistor at its collector, from its collector current: base-emitter voltage, base current, and their slopes
struct Transistor {
    float is, betaF, betaR, load, volts;  // volts: from its emitter to the top of the load
    struct State {
        float v, base, dv, dBase;
    };
    State at(float amps) const noexcept {
        const float a = 1.0f + 1.0f / betaR, k = std::exp((load * amps - volts) / kVt), dk = k * load / kVt, d = 1.0f - k * a;
        if (d <= 1e-6f) return {10.0f, 1.0f, 1e6f, 1e6f};  // past saturation
        const float forward = std::max((amps - is / betaR) / d, is), dForward = (1.0f + forward * a * dk) / d;
        return {kVt * std::log(forward / is), (forward - is) / betaF + (k * forward - is) / betaR, kVt * dForward / forward,
                dForward / betaF + (dk * forward + k * dForward) / betaR};
    }
    float off() const noexcept { return is * (1.0f + 1.0f / betaR); }  // collector current at no base-emitter voltage
    float most() const noexcept { return volts / load; }
    // Collector current at which v x + base y reaches a sum
    float solve(float x, float y, float sum) const noexcept {
        float lo = off(), hi = most();
        for (int i = 0; i < 26; ++i) {
            const float amps = 0.5f * (lo + hi);
            const State s = at(amps);
            (s.v * x + s.base * y < sum ? lo : hi) = amps;
        }
        return 0.5f * (lo + hi);
    }
    // The same for v + base y, by Newton steps from a guess
    float solveFrom(float guess, float y, float sum) const noexcept {
        float lo = off(), hi = most(), amps = guess > lo && guess < hi ? guess : 0.5f * (lo + hi);
        for (int i = 0; i < 26; ++i) {
            const State s = at(amps);
            const float left = s.v + s.base * y - sum;
            (left < 0.0f ? lo : hi) = amps;
            const float next = amps - left / (s.dv + s.dBase * y);
            const float move = next > lo && next < hi ? next - amps : 0.5f * (lo + hi) - amps;
            amps += move;
            if (std::fabs(move) < 1e-6f * amps) break;
        }
        return amps;
    }
};

}  // namespace

// AC128; a BC108 or the like, R3 as its builders trim it (8.2k clips one side only)
const RoundFuzzEffect::Model RoundFuzzEffect::kModels[2] = {{1e-7f, 80.0f, 120.0f, 20.0f, -1.0f, 1.2e-5f, 8.2e3f}, {1e-14f, 300.0f, 300.0f, 2.0f, 1.0f, 6e-6f, 5.6e3f}};

void RoundFuzzEffect::fill(Pair& pair, const Model& m) noexcept {
    pair.polarity = m.polarity;
    pair.near = m.near;
    const float g = pickupG_ + 1.0f / kR1, emitter = kFuzzPot + 2.0f * kEnd;
    const Transistor one{m.is, m.betaF1, m.betaR, kR2, kSupply};
    Transistor two{m.is, m.betaF2, m.betaR, m.r3 + kR4, kSupply};

    // The quiescent point: what the second emitter sends back through R1 is the first base's current
    float lo = 1e-5f, hi = 9e-4f, b1 = 0, amps1 = 0, amps2 = 0;
    Transistor::State q2{};
    for (int i = 0; i < 26; ++i) {
        amps2 = 0.5f * (lo + hi);
        float e2 = emitter * amps2, spare = 0;
        for (int k = 0; k < 4; ++k) {
            two.volts = kSupply - e2;
            q2 = two.at(amps2);
            amps1 = (kSupply - e2 - q2.v) / kR2 - q2.base;
            const auto q1 = one.at(amps1);
            b1 = q1.v;
            e2 = emitter * (amps2 + q2.base - q1.base);
            spare = (e2 - b1) / kR1 - q1.base;
        }
        (spare < 0.0f ? lo : hi) = amps2;
    }
    const float sent = one.at(amps1).base + g * b1, w0 = q2.v + kR2 * q2.base;

    // The first transistor alone on R2: when it saturates the second one is off, else its collector voltage does not count
    const auto collector1 = [&](float extra) {
        const float offAmps = one.off();
        if (sent + extra <= one.at(offAmps).base) return Table::Point{extra == 0.0f ? 0.0f : offAmps - amps1, 0.0f};
        const float amps = one.solve(g, 1.0f, sent + extra);
        const auto s = one.at(amps);
        return Table::Point{extra == 0.0f ? 0.0f : amps - amps1, 1.0f / (s.dBase + g * s.dv)};
    };
    const auto base1 = [&](float extra) {
        const float offBase = one.at(one.off()).base;
        if (sent + extra <= offBase) return Table::Point{(sent + extra - offBase) / g - b1, 1.0f / g};
        const auto s = one.at(one.solve(g, 1.0f, sent + extra));
        return Table::Point{extra == 0.0f ? 0.0f : s.v - b1, s.dv / (s.dBase + g * s.dv)};
    };
    pair.collector1.fill(m.near, collector1);
    pair.base1.fill(m.near, base1);
    pair.base1Far.fill(kFarAmps, base1);
    pair.amps2 = amps2;
    pair.base2 = q2.base;
    pair.volts2 = two.volts;
    pair.w0 = w0;
}

void RoundFuzzEffect::startMaking(size_t kind, float bias) noexcept {
    making_.on = true;
    making_.kind = kind;
    making_.point = 0;
    making_.bias = bias;
    making_.load = kModels[kind].r3 * std::exp((bias - kMiddleBias) * kBiasStep) + kR4;
    std::fill(std::begin(making_.guess), std::end(making_.guess), 0.0f);
    Second& next = seconds_[spare_];
    for (Table* table : {&next.emitter2, &next.collector2, &next.starved}) table->setRange(kSpan);
}

// The resting point does not depend on the bias as long as the second transistor is not saturated there, which the range of the bias ensures
void RoundFuzzEffect::makePoint() noexcept {
    Pair& pair = pairs_[making_.kind];
    const Model& m = kModels[making_.kind];
    Second& next = seconds_[spare_];
    const size_t n = making_.point++;
    if (n <= kPoints) {
        const Transistor two{m.is, m.betaF2, m.betaR, making_.load, pair.volts2};
        const float extra = next.emitter2.place(n), sum = pair.w0 + extra;
        Table::Point emitter{-pair.amps2 - pair.base2, 0.0f}, collector{-pair.amps2, 0.0f};
        making_.lost[n] = 0.0f;
        if (sum > 0.0f) {
            constexpr float kStep = 0.25f;
            Transistor more = two, less = two;
            more.volts += kStep;
            less.volts -= kStep;
            float* guess = making_.guess;
            const float amps = guess[0] = two.solveFrom(guess[0], kR2, sum);
            guess[1] = more.solveFrom(guess[1], kR2, sum);
            guess[2] = less.solveFrom(guess[2], kR2, sum);
            making_.lost[n] = (guess[1] - guess[2]) / (2.0f * kStep);
            const auto s = two.at(amps);
            const float slope = 1.0f / (s.dv + kR2 * s.dBase);
            emitter = {extra == 0.0f ? 0.0f : amps + s.base - pair.amps2 - pair.base2, (1.0f + s.dBase) * slope};
            collector = {extra == 0.0f ? 0.0f : amps - pair.amps2, slope};
        }
        if (n > 0) {
            next.emitter2.setPiece(n - 1, making_.emitter, emitter);
            next.collector2.setPiece(n - 1, making_.collector, collector);
        }
        making_.emitter = emitter;
        making_.collector = collector;
    }
    if (n >= 2) {  // a slope needs the points on either side
        const auto lost = [&](size_t i) {
            const size_t before = i > 0 ? i - 1 : 0, after = std::min(i + 1, kPoints);
            return Table::Point{making_.lost[i], (making_.lost[after] - making_.lost[before]) / (next.starved.place(after) - next.starved.place(before))};
        };
        next.starved.setPiece(n - 2, lost(n - 2), lost(n - 1));
    }
    if (n > kPoints) {
        std::swap(pair.second, spare_);
        pair.bias = making_.bias;
        making_.on = false;
        fade_ = 1.0f;
    }
}

void RoundFuzzEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = static_cast<float>(sampleRate);
    const float four = 4.0f * sampleRate_;  // 2/T at twice the node's rate
    pickupL_ = four * kPickupL;
    pickupG_ = 1.0f / (kPickupR + pickupL_);
    step1_ = 0.5f / (sampleRate_ * kC1);
    g3_ = four * kC3;
    step2_ = 1.0f / (kC2 * (kVolumePot + kR4) * sampleRate_);
    making_.on = false;
    spare_ = 2;
    for (size_t kind = 0; kind < pairs_.size(); ++kind) {
        pairs_[kind].second = kind;
        fill(pairs_[kind], kModels[kind]);
        startMaking(kind, kMiddleBias);
        while (making_.on) makePoint();
    }
    fadeStep_ = 0.5f / (0.010f * sampleRate_);
    glide_ = std::min(1.0f, kGroup / (0.020f * sampleRate_));
    levelGlide_ = std::min(1.0f, 1.0f / (0.010f * sampleRate_));
    reset();
}

void RoundFuzzEffect::rest() noexcept {
    fade_ = 0.0f;
    z1_ = kick_ = b1_ = w_ = s3_ = z2_ = 0.0f;
    up_.reset();
    down_.reset();
}

void RoundFuzzEffect::reset() noexcept {
    rest();
    left_ = 0;
    first_ = true;
}

// C3 holds the wiper: the higher the fuzz, the less resistance is left between the emitter and it
void RoundFuzzEffect::setFuzz(float fuzz) noexcept {
    potTop_ = 1.0f / (kFuzzPot * (1.0f - fuzz) + kEnd);
    potSum_ = 1.0f / (potTop_ + 1.0f / (kFuzzPot * fuzz + kEnd) + g3_);
    potShare_ = potTop_ * potSum_;
    emitterR_ = 1.0f / (potTop_ * (1.0f - potShare_) + 1.0f / kR1);
}

namespace {
template <typename Point>
inline Point mix(Point a, Point b, float share) noexcept {
    return {a.y + share * (b.y - a.y), a.slope + share * (b.slope - a.slope)};
}
}  // namespace

inline float RoundFuzzEffect::tick(const Pair& pair, const Second& second, float x) noexcept {
    constexpr float kG1 = 1.0f / kR1;
    const float push = x - z1_ + kick_, sent = push * pickupG_;
    const float held = s3_ * potShare_ + b1_ * kG1;  // the first base hardly moves in a half sample
    // The second base: w + e2 + R2 times the first collector's current is zero. The left side only grows with w: Newton steps, kept between the
    // two values known to be on either side
    float w = w_, e2 = 0.0f, lost = 0.0f, lo = -kSupply, hi = kSupply;
    for (int k = 0; k < kMostSteps; ++k) {
        Table::Point emitter = second.emitter2.at(w), starved = second.starved.at(w);
        if (fade_ > 0.0f) {
            emitter = mix(emitter, seconds_[spare_].emitter2.at(w), fade_);
            starved = mix(starved, seconds_[spare_].starved.at(w), fade_);
        }
        const float share = 1.0f / (1.0f + emitterR_ * starved.y);
        e2 = emitterR_ * (emitter.y + held) * share;
        lost = starved.y;
        const Table::Point first = pair.collector1.at(sent + e2 * kG1);
        const float follow = emitterR_ * share * (emitter.slope - e2 * starved.slope);
        const float left = w + e2 + kR2 * first.y, move = left / (1.0f + follow * (1.0f + kR2 * kG1 * first.slope));
        (left < 0.0f ? lo : hi) = w;
        const float next = w - move;
        if (std::fabs(move) < kClose) {
            w = next;
            e2 -= follow * move;
            break;
        }
        w = next > lo && next < hi ? next : 0.5f * (lo + hi);
    }
    w_ = w;
    const float total = sent + e2 * kG1;
    b1_ = (std::fabs(total) < pair.near ? pair.base1 : pair.base1Far).at(total).y;
    const float amps = (push - b1_) * pickupG_;
    z1_ += step1_ * amps;
    kick_ = 2.0f * pickupL_ * amps - kick_;
    s3_ = 2.0f * g3_ * (potTop_ * e2 + s3_) * potSum_ - s3_;
    Table::Point collector = second.collector2.at(w);
    if (fade_ > 0.0f) {  // the tables of the bias before go out
        collector = mix(collector, seconds_[spare_].collector2.at(w), fade_);
        fade_ -= fadeStep_;
    }
    return collector.y - lost * e2;
}

void RoundFuzzEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float fuzz = std::clamp(params[kFuzz], 0.0f, 10.0f) * 0.1f;
    const float wanted = std::clamp(params[kVolume], 0.0f, 10.0f) * 0.1f * (kVolumePot / (kVolumePot + kR4)) / kVoltsFullScale;
    const size_t kind = params[kTransistors] >= 0.5f ? 1 : 0;
    const float bias = std::clamp(params[kBias], 0.0f, 10.0f);
    if (first_) {
        fuzz_ = fuzz;
        level_ = wanted;
        kind_ = kind;
        setFuzz(fuzz_);
        first_ = false;
    }

    const float* in = input.channels[0];
    float* out = output.channels[0];
    for (uint32_t i = 0; i < frames; ++i) {
        if (left_ == 0) {
            if (fuzz_ != fuzz) {
                fuzz_ = std::fabs(fuzz - fuzz_) < 1e-3f ? fuzz : fuzz_ + glide_ * (fuzz - fuzz_);
                setFuzz(fuzz_);
            }
            if (kind_ != kind && level_ < 1e-3f) {  // the other transistors come in once the sound is down
                kind_ = kind;
                rest();
            }
            if (!making_.on && fade_ <= 0.0f && std::fabs(pairs_[kind_].bias - bias) > 1e-3f) {
                startMaking(kind_, std::clamp(bias, pairs_[kind_].bias - kBiasMove, pairs_[kind_].bias + kBiasMove));
            }
            if (making_.on) makePoint();  // 86 ms for a move of the bias, then 10 to fade
            left_ = kGroup;
        }
        --left_;
        level_ += levelGlide_ * ((kind_ == kind ? wanted : 0.0f) - level_);
        const Pair& pair = pairs_[kind_];
        const Second& loaded = seconds_[pair.second];
        float first, second;
        up_.up(in[i] * (kVoltsFullScale * pair.polarity), first, second);
        first = tick(pair, loaded, first);
        second = tick(pair, loaded, second);
        const float collector = -kR4 * pair.polarity * down_.down(first, second) - z2_;
        z2_ += step2_ * collector;
        out[i] = collector * level_;
    }
    for (uint32_t c = 1; c < channels; ++c) std::copy(out, out + frames, output.channels[c]);
}

CostEstimate RoundFuzzEffect::estimateCost() const {
    CostEstimate c;
    c.name = "round_fuzz";
    c.macsPerSample = 2.0 * 65.0 + 12.0;  // the loop twice, the half-bands
    c.otherOpsPerSample = 130.0;          // ASSUMED: the tables, divisions and states
    c.stateBytes = sizeof(*this);
    return c;
}

}  // namespace jamzero::dsp
