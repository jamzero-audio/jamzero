#include "audionode/dsp/spring_reverb_effect.hpp"

#include <algorithm>
#include <cmath>

namespace audionode::dsp {

namespace {

constexpr float kPi = 3.14159265359f;
constexpr float kTwoPi = 6.28318530718f;
constexpr float kLog2Of10 = 3.32192809489f;
constexpr float kHighCoeff = -0.6f;             // Chf allpass coefficient: most delay at DC (ASSUMED)
constexpr float kHighLevel = 0.06f;             // Chf about 24 dB under Clf (ASSUMED; the paper measures 30 dB or more)
constexpr float kOutputGain = 2.0f;             // brings noise through the tank near the input level at full mix (measured, a design choice)
constexpr float kHighDecayShare = 0.5f;         // Chf rings half as long (ASSUMED)
constexpr float kHighLoopShare = 0.27f;         // Chf loop against the Clf loop (ASSUMED, about 20 ms echoes at the default)
constexpr float kMinLoopMs = 25.0f, kMaxLoopMs = 75.0f;  // Clf feedback delay over the Size range (ASSUMED)
constexpr float kSecondSpring = 0.87f;          // the second spring's loop against the first (ASSUMED)
constexpr float kSecondDispersion = 0.9f;       // and its allpass coefficient: a different chirp, so the sides decorrelate (ASSUMED)
constexpr float kWobbleSamples = 2.0f;          // random loop modulation depth at the decimated rate (ASSUMED)
constexpr float kMinDispersion = 0.35f, kMaxDispersion = 0.75f;  // Clf allpass coefficient over the Dispersion range

float pct(float v) noexcept { return std::clamp(v, 0.0f, 100.0f) * 0.01f; }

// Gentle saturation of the tank driver: cubic up to 1.5, then flat at 1 (slope 1 at zero)
float softClip(float u) noexcept {
    const float c = std::clamp(u, -1.5f, 1.5f);
    return c - (4.0f / 27.0f) * c * c * c;
}

// Butterworth sections: Q of each biquad of an order 2n filter
template <size_t N>
std::array<float, N> butterworthQ() {
    std::array<float, N> q{};
    for (size_t k = 0; k < N; ++k) q[k] = 1.0f / (2.0f * std::sin((2.0f * static_cast<float>(k) + 1.0f) * kPi / (4.0f * static_cast<float>(N))));
    return q;
}

// Group delay in samples of a chain of `stages` allpasses (c + z^-k) / (1 + c z^-k) at angular frequency w (Parker 2011, eq. 4)
float chainDelay(int stretch, int stages, float c, float w) noexcept {
    const float k = static_cast<float>(stretch);
    return k * static_cast<float>(stages) * (1.0f - c * c) / (1.0f + 2.0f * c * std::cos(w * k) + c * c);
}

// First-order allpass coefficient with `delay` samples of group delay at w (Parker 2011, eq. 6); `positive` picks the root
float allpassForDelay(float delay, float w, bool positive) noexcept {
    const float cw = std::cos(w);
    const float root = std::sqrt(std::max(0.0f, 1.0f - delay * delay + delay * delay * cw * cw));
    const float c = (-delay * cw + (positive ? root : -root)) / (1.0f + delay);
    return std::clamp(c, -0.95f, 0.95f);
}

}  // namespace

float SpringReverbEffect::transitionHz(uint32_t sampleRate) noexcept {
    const int factor = std::max(1, static_cast<int>(std::lround(static_cast<double>(sampleRate) / 12000.0)));
    return static_cast<float>(sampleRate) / static_cast<float>(factor) / static_cast<float>(kLowStretch);
}

void SpringReverbEffect::Ring::push(float x) noexcept {
    data[static_cast<size_t>(write)] = x;
    if (++write == static_cast<int>(data.size())) write = 0;
}

float SpringReverbEffect::Ring::at(int delay) const noexcept {
    int p = write - 1 - delay;
    const int size = static_cast<int>(data.size());
    while (p < 0) p += size;
    return data[static_cast<size_t>(p)];
}

float SpringReverbEffect::Ring::lagrange(float delay) const noexcept {
    const float d = std::clamp(delay, 1.0f, static_cast<float>(data.size()) - 3.0f);
    const int n = static_cast<int>(d);
    const float f = d - static_cast<float>(n);
    // Points at n-1, n, n+1, n+2 samples back; f in [0, 1) measured from n
    const float ym1 = at(n - 1), y0 = at(n), y1 = at(n + 1), y2 = at(n + 2);
    const float c0 = -f * (f - 1.0f) * (f - 2.0f) / 6.0f;
    const float c1 = (f + 1.0f) * (f - 1.0f) * (f - 2.0f) / 2.0f;
    const float c2 = -(f + 1.0f) * f * (f - 2.0f) / 2.0f;
    const float c3 = (f + 1.0f) * f * (f - 1.0f) / 6.0f;
    return c0 * ym1 + c1 * y0 + c2 * y1 + c3 * y2;
}

float SpringReverbEffect::AlignDelay::process(float x) noexcept {
    ring.push(x);
    const float d = ring.at(samples);
    // (c + z^-1) / (1 + c z^-1), direct form II
    const float w = d - coeff * state;
    const float y = coeff * w + state;
    state = w;
    return y;
}

float SpringReverbEffect::Biquads::process(float x) noexcept {
    for (int i = 0; i < count; ++i) x = processBiquad(k[static_cast<size_t>(i)], s[static_cast<size_t>(i)], x);
    return x;
}

void SpringReverbEffect::prepare(uint32_t sampleRate, uint32_t) {
    sampleRate_ = sampleRate;
    factor_ = std::max(1, static_cast<int>(std::lround(static_cast<double>(sampleRate) / 12000.0)));
    decimatedRate_ = static_cast<float>(sampleRate) / static_cast<float>(factor_);
    const float fc = transitionHz(sampleRate);

    // Decimation and reconstruction: Butterworth order 8 (the paper uses a Chebyshev and an elliptic filter)
    const auto q8 = butterworthQ<4>();
    antiAlias_.count = kLowPassSections;
    for (size_t i = 0; i < 4; ++i) antiAlias_.k[i] = designBiquad(FilterType::LowPass, sampleRate, 0.38 * decimatedRate_, q8[i], 0.0);
    // Linkwitz-Riley 8 at fC / 2 (two Butterworth order 4 per band) at the decimated rate
    const auto q4 = butterworthQ<2>();
    const double crossover = 0.5 * fc;
    uint32_t seed = 0x2545F491u;
    for (Spring& s : springs_) {
        s.low.count = s.high.count = kCrossoverSections;
        for (size_t i = 0; i < 4; ++i) {
            s.low.k[i] = designBiquad(FilterType::LowPass, decimatedRate_, crossover, q4[i % 2], 0.0);
            s.high.k[i] = designBiquad(FilterType::HighPass, decimatedRate_, crossover, q4[i % 2], 0.0);
        }
        s.reconstruct.count = kLowPassSections;
        for (size_t i = 0; i < 4; ++i) s.reconstruct.k[i] = designBiquad(FilterType::LowPass, sampleRate, 1.05 * fc, q8[i], 0.0);
        // Longest alignment: the chain's delay at fC / 2 for the smallest coefficient
        const float alignMax = chainDelay(kLowStretch, kLowStages, -kMinDispersion, kTwoPi * 0.5f * fc / decimatedRate_) + 4.0f;
        s.align.ring.data.assign(static_cast<size_t>(alignMax) + 4u, 0.0f);
        s.loop.data.assign(static_cast<size_t>(kMaxLoopMs * 0.001f * decimatedRate_ + 2.0f * kWobbleSamples) + 8u, 0.0f);
        s.seed = seed;
        seed = seed * 1664525u + 1013904223u;
    }
    // Chf: Linkwitz-Riley 4 at fs / 4, its alignment is fixed
    highLow_.count = highHigh_.count = 2;
    for (size_t i = 0; i < 2; ++i) {
        highLow_.k[i] = designBiquad(FilterType::LowPass, sampleRate, 0.25 * sampleRate, 0.70710678, 0.0);
        highHigh_.k[i] = designBiquad(FilterType::HighPass, sampleRate, 0.25 * sampleRate, 0.70710678, 0.0);
    }
    const float highDelay = chainDelay(2, kHighStages, kHighCoeff, 0.5f * kPi);
    highAlign_.samples = std::max(0, static_cast<int>(std::ceil(highDelay)) - 1);
    highAlign_.coeff = allpassForDelay(std::min(1.0f, highDelay - static_cast<float>(highAlign_.samples)), 0.5f * kPi, false);
    highAlign_.ring.data.assign(static_cast<size_t>(highAlign_.samples) + 4u, 0.0f);
    highLoop_.data.assign(static_cast<size_t>(kMaxLoopMs * kHighLoopShare * 0.001f * static_cast<float>(sampleRate)) + 8u, 0.0f);
    reset();
}

void SpringReverbEffect::reset() noexcept {
    auto clear = [](Ring& r) {
        std::fill(r.data.begin(), r.data.end(), 0.0f);
        r.write = 0;
    };
    antiAlias_.clear();
    for (Spring& s : springs_) {
        s.low.clear();
        s.high.clear();
        s.reconstruct.clear();
        for (auto& st : s.chain) st = {};
        clear(s.align.ring);
        s.align.state = 0.0f;
        clear(s.loop);
        s.out = s.noise = s.wobble = 0.0f;
    }
    highLow_.clear();
    highHigh_.clear();
    for (auto& st : highChain_) st = {};
    clear(highAlign_.ring);
    highAlign_.state = 0.0f;
    clear(highLoop_);
    phase_ = chainPos_ = highPos_ = 0;
    lowCutMid_ = lowCutSide_ = 0.0f;
    first_ = true;
}

// Loop lengths, feedback gains and the chain coefficient for the current controls (block rate)
void SpringReverbEffect::updateLoops(float decay, float size, float dispersion) noexcept {
    const float a = kMinDispersion + (kMaxDispersion - kMinDispersion) * dispersion;
    const float w = kTwoPi * 0.5f * transitionHz(sampleRate_) / decimatedRate_;
    const float loopMs = kMinLoopMs + (kMaxLoopMs - kMinLoopMs) * size;
    float meanSquare = 0.0f;
    for (size_t i = 0; i < kSprings; ++i) {
        Spring& s = springs_[i];
        s.coeff = -a * (i == 0 ? 1.0f : kSecondDispersion);  // straightened chain: negated coefficient, peaks at DC and fC, least delay at fC / 2
        const float alignDelay = chainDelay(kLowStretch, kLowStages, s.coeff, w);
        // Integer part and an allpass for the rest, kept where eq. 6 has a solution (at most 1 / sin w = 1.15 samples)
        int whole = static_cast<int>(alignDelay);
        float frac = alignDelay - static_cast<float>(whole);
        if (frac < 0.15f && whole > 0) {
            --whole;
            frac += 1.0f;
        }
        s.align.samples = std::min(whole, static_cast<int>(s.align.ring.data.size()) - 2);
        s.align.coeff = allpassForDelay(frac, w, true);
        s.loopSamples = loopMs * 0.001f * decimatedRate_ * (i == 0 ? 1.0f : kSecondSpring);
        // Each pass of the low band takes the loop and the alignment; it loses 60 dB in `decay` seconds
        const float period = s.loopSamples + alignDelay;
        s.gain = std::exp2(-3.0f * kLog2Of10 * period / (decay * decimatedRate_));
        meanSquare += s.gain * s.gain;
    }
    // A long tail builds up energy: half of that rise is taken back, as in the plate and room reverbs (a design choice)
    wetGain_ = std::sqrt(std::sqrt(1.0f - meanSquare / static_cast<float>(kSprings)));
    highLoopSamples_ = loopMs * kHighLoopShare * 0.001f * static_cast<float>(sampleRate_);
    const float highPeriod = highLoopSamples_ + chainDelay(2, kHighStages, kHighCoeff, 0.0f);
    highGain_ = std::exp2(-3.0f * kLog2Of10 * highPeriod / (decay * kHighDecayShare * static_cast<float>(sampleRate_)));
}

// One decimated sample of a Clf spring (Parker 2011, figure 7)
float SpringReverbEffect::springStep(Spring& s, float x) noexcept {
    // Slow random wobble of the loop length (Valimaki et al. 2010), filtered noise
    s.seed = s.seed * 1664525u + 1013904223u;
    const float white = static_cast<float>(s.seed >> 8) * (2.0f / 16777216.0f) - 1.0f;
    s.noise += (white - s.noise) * 0.01f;
    s.wobble += (s.noise - s.wobble) * 0.01f;
    const float fed = s.loop.lagrange(s.loopSamples + kWobbleSamples * (1.0f + 4.0f * s.wobble) - 1.0f);
    const float v = x - s.gain * fed;

    float hi = s.high.process(v);
    const float lo = s.align.process(s.low.process(v));
    const float c = s.coeff;
    for (auto& st : s.chain) {
        float& slot = st[static_cast<size_t>(chainPos_)];  // w[n - k]
        const float w = hi - c * slot;
        hi = c * w + slot;
        slot = w;
    }
    const float y = hi + lo;
    s.loop.push(y + 1.0e-20f);  // the offset keeps the loop out of denormals
    return y;
}

// One full-rate sample of Chf (Parker 2011, figure 8)
float SpringReverbEffect::highStep(float x) noexcept {
    const float fed = highLoop_.at(std::max(1, static_cast<int>(highLoopSamples_)) - 1);
    const float v = x - highGain_ * fed;
    float lo = highLow_.process(v);
    const float hi = highAlign_.process(highHigh_.process(v));
    for (auto& st : highChain_) {
        float& slot = st[static_cast<size_t>(highPos_)];
        const float w = lo - kHighCoeff * slot;
        lo = kHighCoeff * w + slot;
        slot = w;
    }
    const float y = lo + hi;
    highLoop_.push(y + 1.0e-20f);
    return y;
}

void SpringReverbEffect::process(const ConstAudioBlock& input, AudioBlock& output, const StageParams& params) noexcept {
    const uint32_t frames = std::min(input.frames, output.frames);
    const uint32_t channels = std::min(input.channelCount, output.channelCount);
    if (channels == 0 || frames == 0 || highLoop_.data.empty()) return;
    output.frames = frames;
    output.samplePosition = input.samplePosition;

    const float sr = static_cast<float>(sampleRate_);
    const float mix = pct(params[kMix]);
    const float decay = std::clamp(params[kDecay], 0.5f, 6.0f);
    const float drive = std::exp2((-12.0f + 2.4f * std::clamp(params[kDwell], 0.0f, 10.0f)) / 6.0206f);  // -12..+12 dB, unity at 5
    const float size = pct(params[kSize]);
    const float dispersion = pct(params[kDispersion]);
    const float width = pct(params[kWidth]);
    const float lowCut = 1.0f - std::exp(-kTwoPi * std::clamp(params[kLowCut], 20.0f, 1000.0f) / sr);
    if (first_) {
        mix_ = mix;
        width_ = width;
        drive_ = drive;
        decay_ = decay;
        size_ = size;
        dispersion_ = dispersion;
        first_ = false;
    } else {
        // Loop controls glide over about 200 ms (a length change bends the echoes, like a delay time)
        const float blockSmooth = 1.0f - std::exp(-static_cast<float>(frames) / (0.2f * sr));
        decay_ += (decay - decay_) * blockSmooth;
        size_ += (size - size_) * blockSmooth;
        dispersion_ += (dispersion - dispersion_) * blockSmooth;
    }
    updateLoops(decay_, size_, dispersion_);
    const float gainSmooth = 1.0f - std::exp(-1.0f / (0.010f * sr));
    const float up = static_cast<float>(factor_);  // zero stuffing loses the decimation factor

    const bool stereo = channels >= 2;
    const float* inL = input.channels[0];
    const float* inR = input.channels[stereo ? 1 : 0];
    float* outL = output.channels[0];
    float* outR = output.channels[stereo ? 1 : 0];
    for (uint32_t i = 0; i < frames; ++i) {
        const float dryL = inL[i], dryR = inR[i];
        const float x = stereo ? 0.5f * (dryL + dryR) : dryL;
        mix_ += (mix - mix_) * gainSmooth;
        width_ += (width - width_) * gainSmooth;
        drive_ += (drive - drive_) * gainSmooth;

        const float tank = softClip(x * drive_);
        const float wide = highStep(tank) * kHighLevel;
        const float decimated = antiAlias_.process(tank);
        if (phase_ == 0) {
            for (Spring& s : springs_) s.out = springStep(s, decimated);
            if (++chainPos_ == kLowStretch) chainPos_ = 0;
        }
        const bool hold = phase_ == 0;
        if (++phase_ == factor_) phase_ = 0;
        if (++highPos_ == 2) highPos_ = 0;
        const float a = springs_[0].reconstruct.process(hold ? up * springs_[0].out : 0.0f) + wide;
        const float b = springs_[1].reconstruct.process(hold ? up * springs_[1].out : 0.0f) + wide;

        // The two springs: summed at width 0, one per side at full width; each side keeps its level
        lowCutMid_ += (0.5f * (a + b) - lowCutMid_) * lowCut;
        lowCutSide_ += (0.5f * (a - b) - lowCutSide_) * lowCut;
        const float mid = 0.5f * (a + b) - lowCutMid_;
        const float side = 0.5f * (a - b) - lowCutSide_;
        const float norm = mix_ * kOutputGain * wetGain_ * std::sqrt(2.0f / (1.0f + width_ * width_));
        if (!stereo) {
            outL[i] = dryL + norm * mid;
            continue;
        }
        outL[i] = dryL + norm * (mid + width_ * side);
        outR[i] = dryR + norm * (mid - width_ * side);
    }
    for (uint32_t ch = 2; ch < channels; ++ch) std::copy(outL, outL + frames, output.channels[ch]);
}

CostEstimate SpringReverbEffect::estimateCost() const {
    CostEstimate c;
    c.name = "spring";
    // ASSUMED: biquads as 5 multiply-adds, allpass stages as 2. Full rate: decimation, two reconstructions, Chf (crossover, chain,
    // alignment), output; per spring at fs / 4: crossover, chain, alignment, Lagrange read
    const double fullRate = 5.0 * kLowPassSections * 3.0 + 5.0 * 4.0 + 2.0 * kHighStages + 3.0 + 12.0;
    const double perSpring = 5.0 * 2.0 * kCrossoverSections + 2.0 * kLowStages + 3.0 + 10.0;
    c.macsPerSample = fullRate + kSprings * perSpring / 4.0;
    c.otherOpsPerSample = 40.0 + kSprings * 20.0 / 4.0;
    const double loop = kMaxLoopMs * 12.0 + 16.0, align = 64.0, high = kMaxLoopMs * kHighLoopShare * 48.0 + 32.0;
    c.stateBytes = static_cast<uint64_t>((kSprings * (loop + align + kLowStages * kLowStretch) + high + kHighStages * 2.0) * sizeof(float));
    return c;
}

}  // namespace audionode::dsp
