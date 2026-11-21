#include "audionode/dsp/pitch_shifter.hpp"

#include <algorithm>
#include <cmath>

namespace audionode::dsp {

namespace {

constexpr float kQ32 = 4294967296.0f;
constexpr int64_t kOne = int64_t{1} << 32;
constexpr int kMinDelay = 3;          // the cubic read needs two samples on each side of the head
constexpr int kFadeSteps = 256;
constexpr float kPoorScore = 0.5f;    // below this the match is not trusted: wait for a better spot when the head moves away
constexpr float kPeakTolerance = 0.05f;  // the first peak within this of the best one wins, so the jump is one period, not several
constexpr int kRetryDelay = 128;      // samples between two searches that found nothing

int powerOfTwoAtLeast(int n) {
    int p = 1;
    while (p < n) p <<= 1;
    return p;
}

// RBJ lowpass in single precision; the shared designBiquad() works in double
BiquadCoeffs lowpassCoeffs(float cutoffHz, float sampleRate, float q) {
    const float w0 = 6.28318530718f * cutoffHz / sampleRate;
    const float cosw = std::cos(w0);
    const float alpha = std::sin(w0) / (2.0f * q);
    const float a0 = 1.0f + alpha;
    BiquadCoeffs k;
    k.b0 = (1.0f - cosw) * 0.5f / a0;
    k.b1 = (1.0f - cosw) / a0;
    k.b2 = k.b0;
    k.a1 = -2.0f * cosw / a0;
    k.a2 = (1.0f - alpha) / a0;
    return k;
}

}  // namespace

bool PitchShifter::prepare(uint32_t sampleRate, float minHz) {
    if (sampleRate < 8000 || !(minHz > 10.0f)) return false;
    sampleRate_ = sampleRate;
    const float sr = static_cast<float>(sampleRate);
    maxPeriod_ = static_cast<int>(std::ceil(sr / minHz));
    minCrossfade_ = static_cast<int>(std::lround(sr * 0.001f));
    maxCrossfade_ = static_cast<int>(std::lround(sr * 0.012f));
    corrLength_ = static_cast<int>(std::lround(sr * 0.010f));
    jumpGuess_ = static_cast<int>(std::lround(sr * 0.006f));

    // The head never goes further than one search range plus a crossfade, and a search needs a window beyond it
    capacity_ = powerOfTwoAtLeast(2 * (maxPeriod_ + maxCrossfade_ + corrLength_ + 600));
    mask_ = capacity_ - 1;
    buffer_.assign(static_cast<size_t>(capacity_), 0.0f);
    coarse_.assign(static_cast<size_t>(capacity_ / kDecimation), 0.0f);
    coarseMask_ = capacity_ / kDecimation - 1;
    scores_.assign(static_cast<size_t>((maxPeriod_ + maxCrossfade_ + 700) / kDecimation + 16), 0.0f);

    fadeTable_.resize(kFadeSteps + 2);
    for (int i = 0; i <= kFadeSteps + 1; ++i) fadeTable_[static_cast<size_t>(i)] = 0.5f - 0.5f * std::cos(3.14159265f * static_cast<float>(i) / kFadeSteps);
    reset();
    return true;
}

void PitchShifter::reset() {
    std::fill(buffer_.begin(), buffer_.end(), 0.0f);
    std::fill(coarse_.begin(), coarse_.end(), 0.0f);
    write_ = 0;
    coarseWrite_ = 0;
    phase_ = 0;
    groupSum_ = 0.0f;
    lowpassState_[0] = {};
    lowpassState_[1] = {};
    filterRatio_ = -1.0f;
    current_ = previous_ = static_cast<int64_t>(kMinDelay) * kOne;
    fadeLength_ = fadePos_ = 0;
    cooldown_ = 0;
    jumpGuess_ = static_cast<int>(std::lround(static_cast<float>(sampleRate_) * 0.006f));
}

// Cubic Hermite read at a fractional delay (at least kMinDelay)
float PitchShifter::read(int64_t delayQ) const noexcept {
    const int di = static_cast<int>((delayQ + (kOne - 1)) >> 32);
    const float t = static_cast<float>((static_cast<int64_t>(di) << 32) - delayQ) * (1.0f / kQ32);
    const float xm1 = at(di + 1), x0 = at(di), x1 = at(di - 1), x2 = at(di - 2);
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * t + c2) * t + c1) * t + x0;
}

// 4th-order Butterworth keeping the shifted-up spectrum under Nyquist
void PitchShifter::updateFilters(float ratio) noexcept {
    const float r = std::max(1.0f, ratio);
    if (std::fabs(r - filterRatio_) < 1.0e-3f) return;
    filterRatio_ = r;
    const float sr = static_cast<float>(sampleRate_);
    const float cutoff = std::min(0.45f * sr / r, 20000.0f);
    lowpass_[0] = lowpassCoeffs(cutoff, sr, 0.5412f);
    lowpass_[1] = lowpassCoeffs(cutoff, sr, 1.3066f);
}

void PitchShifter::process(float* samples, uint32_t frames, float ratioStart, float ratioEnd) noexcept {
    if (buffer_.empty() || frames == 0) return;
    updateFilters(std::max(ratioStart, ratioEnd));

    const float step0 = 1.0f - ratioStart;
    const float step1 = 1.0f - ratioEnd;
    int64_t stepQ = static_cast<int64_t>(step0 * kQ32);
    const int64_t stepEndQ = static_cast<int64_t>(step1 * kQ32);
    const int64_t stepDelta = (stepEndQ - stepQ) / static_cast<int64_t>(frames);
    const float meanStep = 0.5f * (step0 + step1);
    const float speed = std::fabs(meanStep);
    const bool upward = meanStep < -1.0e-6f;

    const int64_t minQ = static_cast<int64_t>(kMinDelay) * kOne;
    const int64_t maxQ = static_cast<int64_t>(capacity_ - 8) * kOne;
    constexpr float kGroupGain = 1.0f / kDecimation;

    for (uint32_t i = 0; i < frames; ++i) {
        float v = processBiquad(lowpass_[0], lowpassState_[0], samples[i]);
        v = processBiquad(lowpass_[1], lowpassState_[1], v);
        buffer_[static_cast<size_t>(write_)] = v;
        write_ = (write_ + 1) & mask_;
        groupSum_ += v;
        if (++phase_ == kDecimation) {
            coarse_[static_cast<size_t>(coarseWrite_)] = groupSum_ * kGroupGain;
            coarseWrite_ = (coarseWrite_ + 1) & coarseMask_;
            groupSum_ = 0.0f;
            phase_ = 0;
        }
        if (cooldown_ > 0) --cooldown_;

        if (fadePos_ >= fadeLength_) maybeSplice(speed, upward);

        float y;
        if (fadePos_ < fadeLength_) {
            const float x = static_cast<float>(fadePos_ + 1) / static_cast<float>(fadeLength_ + 1) * kFadeSteps;
            const int k = static_cast<int>(x);
            const float g = fadeTable_[static_cast<size_t>(k)] + (x - static_cast<float>(k)) * (fadeTable_[static_cast<size_t>(k) + 1] - fadeTable_[static_cast<size_t>(k)]);
            y = read(current_) * g + read(previous_) * (1.0f - g);
            previous_ = std::clamp(previous_ + stepQ, minQ, maxQ);
            ++fadePos_;
        } else {
            y = read(current_);
        }
        samples[i] = y;
        current_ = std::clamp(current_ + stepQ, minQ, maxQ);
        stepQ += stepDelta;
    }
}

// Jump the read head by about a period before it meets the write head (pitch up) or lags too far behind (pitch down)
void PitchShifter::maybeSplice(float speed, bool upward) noexcept {
    const int cur = static_cast<int>(current_ >> 32);
    const int fade = std::clamp(static_cast<int>(std::lround(static_cast<float>(jumpGuess_) * 0.5f)), minCrossfade_, maxCrossfade_);
    const int wideLo = std::max(static_cast<int>(speed * static_cast<float>(fade)) + 1, static_cast<int>(sampleRate_ / 400));  // 2.5 ms
    const int wideHi = wideLo + maxPeriod_;

    int minJump = wideLo;
    int maxJump = wideHi;
    bool forced = false;
    if (upward) {
        if (cur > kMinDelay + static_cast<int>(speed * static_cast<float>(fade)) + 1) return;
    } else {
        // Lagging: wait until the head is about one jump behind, then look for a spot that matches
        if (cooldown_ > 0) return;
        const int trigger = std::max(wideLo, jumpGuess_ + jumpGuess_ / 4);
        forced = cur >= kMinDelay + wideHi + 1;
        if (cur < kMinDelay + trigger && !forced) return;
        maxJump = std::min(wideHi, cur - kMinDelay - 2);
        if (maxJump < minJump) return;
    }

    float score = 0.0f;
    const float target = findJump(cur, upward, minJump, maxJump, corrLength_, score);
    if (!upward && !forced && score < kPoorScore) {
        cooldown_ = kRetryDelay;
        return;
    }

    previous_ = current_;
    // The search starts from the whole-sample part of the head: its fraction stays in the jump, or every jump would shorten the delay a little
    const int64_t jumped = static_cast<int64_t>(target * kQ32) + (current_ & (kOne - 1));
    current_ = std::clamp(jumped, static_cast<int64_t>(kMinDelay) * kOne, static_cast<int64_t>(capacity_ - 8) * kOne);
    fadeLength_ = fade;
    fadePos_ = 0;
    if (score > 0.6f) jumpGuess_ = std::clamp(static_cast<int>(std::lround(std::fabs(target - static_cast<float>(cur)))), 16, maxPeriod_);
}

// Normalized correlation of the window around `from` with the one around `delay`
float PitchShifter::correlate(int from, int delay, int ahead, int behind, float refEnergy) const noexcept {
    float cross = 0.0f, energy = 0.0f;
    for (int m = -behind; m < ahead; ++m) {
        const float c = at(delay - m);
        cross += at(from - m) * c;
        energy += c * c;
    }
    return cross / std::sqrt(refEnergy * energy + 1.0e-12f);
}

float PitchShifter::findJump(int from, bool backwards, int minJump, int maxJump, int length, float& score) noexcept {
    const int limitHi = capacity_ - length - 8;
    int lo = backwards ? from + minJump : from - maxJump;
    int hi = backwards ? from + maxJump : from - minJump;
    lo = std::max(kMinDelay + 1, lo);
    hi = std::min(limitHi, hi);
    const float centre = static_cast<float>(from) + (backwards ? 0.5f : -0.5f) * static_cast<float>(minJump + maxJump);
    score = 0.0f;
    if (lo > hi) return std::clamp(centre, static_cast<float>(kMinDelay), static_cast<float>(limitHi));

    const int ahead = std::max(0, std::min(length / 2, std::min(from, lo) - 1));
    const int behind = length - ahead;
    float refEnergy = 0.0f;
    for (int m = -behind; m < ahead; ++m) {
        const float r = at(from - m);
        refEnergy += r * r;
    }
    if (refEnergy < 1.0e-9f * static_cast<float>(length)) return std::clamp(centre, static_cast<float>(lo), static_cast<float>(hi));

    // Coarse pass on the decimated copy: group D covers the full-rate delays around phase + 4 D - 1.5
    auto toCoarse = [&](int full) { return (full - phase_ + 4) >> 2; };
    const int refD = toCoarse(from);
    const int loD = std::max(2, toCoarse(lo));
    const int hiD = std::max(loD, toCoarse(hi));
    int ahead4 = std::min(ahead / kDecimation, std::min(refD, loD) - 1);
    ahead4 = std::max(0, ahead4);
    const int behind4 = std::max(1, length / kDecimation - ahead4);
    const int count = std::min(hiD - loD + 1, static_cast<int>(scores_.size()));
    const int coarseLimit = capacity_ / kDecimation - 4;
    if (count < 1 || hiD + behind4 + 1 >= coarseLimit) return std::clamp(centre, static_cast<float>(lo), static_cast<float>(hi));

    float ref4Energy = 0.0f;
    for (int m = -behind4; m < ahead4; ++m) {
        const float r = coarseAt(refD - m);
        ref4Energy += r * r;
    }
    float energy = 0.0f;
    for (int m = -behind4; m < ahead4; ++m) {
        const float c = coarseAt(loD - m);
        energy += c * c;
    }
    for (int i = 0; i < count; ++i) {
        const int D = loD + i;
        float cross = 0.0f;
        for (int m = -behind4; m < ahead4; ++m) cross += coarseAt(refD - m) * coarseAt(D - m);
        scores_[static_cast<size_t>(i)] = cross / std::sqrt(ref4Energy * std::max(energy, 0.0f) + 1.0e-12f);
        // The window moves one group: the oldest sample enters, the newest leaves
        const float enter = coarseAt(D + 1 + behind4);
        const float leave = coarseAt(D - ahead4 + 1);
        energy += enter * enter - leave * leave;
    }

    // The first strong peak, starting from the shortest jump: one period rather than several
    float best = -2.0f;
    for (int i = 0; i < count; ++i) best = std::max(best, scores_[static_cast<size_t>(i)]);
    const float threshold = best - kPeakTolerance;
    int chosen = -1;
    for (int k = 0; k < count && chosen < 0; ++k) {
        const int i = backwards ? k : count - 1 - k;
        const float s = scores_[static_cast<size_t>(i)];
        const bool leftOk = i == 0 || s >= scores_[static_cast<size_t>(i) - 1];
        const bool rightOk = i == count - 1 || s >= scores_[static_cast<size_t>(i) + 1];
        if (s >= threshold && leftOk && rightOk) chosen = i;
    }
    if (chosen < 0) chosen = 0;
    const int coarseTarget = std::clamp(from + kDecimation * (loD + chosen - refD), lo, hi);

    // Fine pass at the full rate around the coarse pick
    const int fineLo = std::max(lo, coarseTarget - kDecimation - 1);
    const int fineHi = std::min(hi, coarseTarget + kDecimation + 1);
    float bestScore = -2.0f;
    int bestDelay = coarseTarget;
    for (int d = fineLo; d <= fineHi; ++d) {
        const float s = correlate(from, d, ahead, behind, refEnergy);
        if (s > bestScore) {
            bestScore = s;
            bestDelay = d;
        }
    }
    float refine = 0.0f;
    if (bestDelay > fineLo && bestDelay < fineHi) {
        const float a = correlate(from, bestDelay - 1, ahead, behind, refEnergy);
        const float c = correlate(from, bestDelay + 1, ahead, behind, refEnergy);
        const float den = a - 2.0f * bestScore + c;
        if (den < 0.0f) refine = std::clamp(0.5f * (a - c) / den, -0.5f, 0.5f);
    }
    score = bestScore;
    return static_cast<float>(bestDelay) + refine;
}

}  // namespace audionode::dsp
