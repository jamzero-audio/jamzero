#include "audionode/dsp/pitch_shifter.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace audionode::dsp {

namespace {

constexpr float kQ32 = 4294967296.0f;
constexpr int64_t kOne = int64_t{1} << 32;
constexpr int kMinDelay = 3;             // the cubic read needs two samples on each side of the head
constexpr float kPoorScore = 0.5f;       // below this a match is not trusted: the period of the last good one stands in
constexpr float kPeakTolerance = 0.05f;  // the first peak within this of the best one wins, so the period is one period, not several
// While the last period still matches, another peak must come this close to the best one to replace it. On a fifth a peak
// at a shorter lag scores 0.945 to 0.951 against 0.999 (measured): right on the line above, it would win now and then.
constexpr float kSwitchTolerance = 0.02f;
constexpr int kKeepLags = 2;             // a peak this many lags from the last period is that period again (a bend moves it)
constexpr int kRetryDelay = 64;          // wait before a jump that found no match is tried again (one block)
constexpr int kSearchSlack = 8;          // samples around the measured period searched for the matching spot
constexpr int kReach = 4;                // going down the head waits this far beyond the period, so the match can land on either side of it
constexpr float kAttackRatio = 8.0f;     // fast over slow input power that makes a pick attack (a step of about 12 dB)
constexpr float kAttackFloor = 1.0e-9f;  // mean square under -90 dBFS is never an attack, and is not measured
constexpr float kTiny = 1.0e-20f;       // keeps a score finite in silence; far under the product of two window energies at -90 dBFS
constexpr int kSamplesPerLag = 1;        // input samples that pay for one lag of a period measurement: a full one takes 6 ms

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

// Sum of a[j] * b[j * Stride] over four running sums: no long chain of additions, and the same order on every target
template <int Stride>
float dot(const float* a, const float* b, int n) noexcept {
    float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
    int j = 0;
    for (; j + 4 <= n; j += 4) {
        s0 += a[j] * b[j * Stride];
        s1 += a[j + 1] * b[(j + 1) * Stride];
        s2 += a[j + 2] * b[(j + 2) * Stride];
        s3 += a[j + 3] * b[(j + 3) * Stride];
    }
    for (; j < n; ++j) s0 += a[j] * b[j * Stride];
    return (s0 + s1) + (s2 + s3);
}

// Copies `count` samples of a ring in time order, starting at `start`
void copyRing(const std::vector<float>& ring, int mask, int start, int count, float* out) noexcept {
    const int first = std::min(count, mask + 1 - start);
    std::copy_n(ring.data() + start, first, out);
    std::copy_n(ring.data(), count - first, out + first);
}

}  // namespace

bool PeriodTracker::prepare(uint32_t sampleRate, float minHz) {
    if (sampleRate < 8000 || !(minHz > 10.0f)) return false;
    const float sr = static_cast<float>(sampleRate);
    const int shortest = static_cast<int>(sampleRate / 400);
    const int longest = shortest + static_cast<int>(std::ceil(sr / minHz));
    window_ = static_cast<int>(std::lround(sr * 0.010f)) / kDecimation;
    minLag_ = shortest / kDecimation;
    maxLag_ = (longest + kDecimation - 1) / kDecimation;
    // Input power over 1 ms against 30 ms: the first rises with a pick attack, the second still holds what was ringing
    fastCoeff_ = 1.0f - std::exp(-1.0f / (0.001f * sr));
    slowCoeff_ = 1.0f - std::exp(-1.0f / (0.030f * sr));
    holdLength_ = static_cast<int>(std::lround(sr * 0.010f));
    // A quarter of the window: with an attack 12 dB above what rang, the old note then scores under kPoorScore
    settleLength_ = holdLength_ / 4;

    const int size = powerOfTwoAtLeast(window_ + maxLag_ + 8);
    ring_.assign(static_cast<size_t>(size), 0.0f);
    mask_ = size - 1;
    snapshot_.assign(static_cast<size_t>(window_ + maxLag_), 0.0f);
    scores_.assign(static_cast<size_t>(maxLag_ - minLag_ + 1), 0.0f);
    reset();
    return true;
}

void PeriodTracker::reset() {
    std::fill(ring_.begin(), ring_.end(), 0.0f);
    write_ = 0;
    phase_ = 0;
    groupSum_ = 0.0f;
    scanning_ = false;
    next_ = 0;
    credit_ = 0;
    settle_ = 0;
    period_ = 0;
    trusted_ = false;
    fastPower_ = slowPower_ = 0.0f;
    hold_ = 0;
    attackAt_ = -1;
}

void PeriodTracker::push(const float* samples, uint32_t frames) noexcept {
    if (ring_.empty()) return;
    constexpr float kGroupGain = 1.0f / kDecimation;
    attackAt_ = -1;
    for (uint32_t i = 0; i < frames; ++i) {
        const float v = samples[i];
        groupSum_ += v;
        if (++phase_ == kDecimation) {
            ring_[static_cast<size_t>(write_)] = groupSum_ * kGroupGain;
            write_ = (write_ + 1) & mask_;
            groupSum_ = 0.0f;
            phase_ = 0;
        }
        const float power = v * v;
        fastPower_ += fastCoeff_ * (power - fastPower_);
        slowPower_ += slowCoeff_ * (power - slowPower_);
        if (hold_ > 0) {
            // The long average takes in the note that has just started, or its own crests would pass for further attacks
            --hold_;
            slowPower_ = std::max(slowPower_, fastPower_);
        } else if (fastPower_ > kAttackRatio * slowPower_ && fastPower_ > kAttackFloor) {
            hold_ = holdLength_;
            if (attackAt_ < 0) attackAt_ = static_cast<int>(i);
            // What was measured belongs to the note before: start again once some of the new one is in
            scanning_ = false;
            trusted_ = false;
            settle_ = settleLength_ + static_cast<int>(i);  // counted from this sample: advance() takes the whole block off
        }
    }
    advance(frames);
}

// Starts a measurement on what was played last; false when it is too quiet to measure
bool PeriodTracker::begin() noexcept {
    const int count = window_ + maxLag_;
    copyRing(ring_, mask_, (write_ - count) & mask_, count, snapshot_.data());
    const float* ref = snapshot_.data() + maxLag_;
    refEnergy_ = dot<1>(ref, ref, window_);
    if (refEnergy_ < kAttackFloor * static_cast<float>(window_)) return false;
    const float* first = ref - minLag_;
    energy_ = dot<1>(first, first, window_);
    next_ = 0;
    credit_ = 0;
    keepLag_ = trusted_ ? (period_ + kDecimation / 2) / kDecimation - minLag_ : -1;
    scanning_ = true;
    return true;
}

// Scores the lags the pushed samples paid for
void PeriodTracker::advance(uint32_t frames) noexcept {
    if (settle_ > 0) {
        settle_ -= static_cast<int>(frames);
        if (settle_ > 0) return;
        settle_ = 0;
    }
    if (!scanning_ && !begin()) {
        trusted_ = false;
        return;
    }
    credit_ += static_cast<int>(frames);
    const int count = static_cast<int>(scores_.size());
    const float* ref = snapshot_.data() + maxLag_;
    for (; credit_ >= kSamplesPerLag && next_ < count; credit_ -= kSamplesPerLag) {
        const float* candidate = ref - (minLag_ + next_);
        const float cross = dot<1>(ref, candidate, window_);
        scores_[static_cast<size_t>(next_)] = cross / std::sqrt(refEnergy_ * std::max(energy_, 0.0f) + kTiny);
        // The window moves one sample back: an older one enters, the newest leaves
        if (next_ + 1 < count) {
            const float enter = candidate[-1];
            const float leave = candidate[window_ - 1];
            energy_ += enter * enter - leave * leave;
        }
        ++next_;
        // A peak this close to a perfect match stays within the tolerance of the best, whatever the longer lags score
        const int p = next_ - 2;
        if (p >= 0) {
            const float s = scores_[static_cast<size_t>(p)];
            const bool expected = keepLag_ < 0 || std::abs(p - keepLag_) <= kKeepLags;
            if (s >= 1.0f - (expected ? kPeakTolerance : kSwitchTolerance) && s >= scores_[static_cast<size_t>(p) + 1] && (p == 0 || s >= scores_[static_cast<size_t>(p) - 1])) {
                finish();
                return;
            }
        }
    }
    if (next_ >= count) finish();
}

// Ends the measurement on the lags scored so far: the first strong peak from the shortest lag, so one period rather than several
void PeriodTracker::finish() noexcept {
    scanning_ = false;
    const int count = next_;
    float best = -2.0f;
    for (int i = 0; i < count; ++i) best = std::max(best, scores_[static_cast<size_t>(i)]);
    int loose = -1, strict = -1, kept = -1;
    for (int i = 0; i < count; ++i) {
        const float s = scores_[static_cast<size_t>(i)];
        const bool leftOk = i == 0 || s >= scores_[static_cast<size_t>(i) - 1];
        const bool rightOk = i == count - 1 || s >= scores_[static_cast<size_t>(i) + 1];
        if (!leftOk || !rightOk || s < best - kPeakTolerance) continue;
        if (loose < 0) loose = i;
        if (strict < 0 && s >= best - kSwitchTolerance) strict = i;
        if (kept < 0 && keepLag_ >= 0 && std::abs(i - keepLag_) <= kKeepLags) kept = i;
    }
    // The last period stays unless it no longer matches or a shorter one matches about as well as anything does
    int chosen = kept < 0 ? loose : std::min(kept, strict < 0 ? kept : strict);
    if (chosen < 0) chosen = 0;
    const float score = scores_[static_cast<size_t>(chosen)];
    trusted_ = score >= kPoorScore;
    if (!trusted_) return;
    float refine = 0.0f;
    if (chosen > 0 && chosen < count - 1) {
        const float a = scores_[static_cast<size_t>(chosen) - 1];
        const float c = scores_[static_cast<size_t>(chosen) + 1];
        const float den = a - 2.0f * score + c;
        if (den < 0.0f) refine = std::clamp(0.5f * (a - c) / den, -0.5f, 0.5f);
    }
    const float period = static_cast<float>(kDecimation) * (static_cast<float>(minLag_ + chosen) + refine);
    period_ = std::clamp(static_cast<int>(std::lround(period)), shortestPeriod(), longestPeriod());
}

bool PitchShifter::prepare(uint32_t sampleRate, float minHz, bool ownTracker) {
    if (sampleRate < 8000 || !(minHz > 10.0f)) return false;
    sampleRate_ = sampleRate;
    const float sr = static_cast<float>(sampleRate);
    minCrossfade_ = static_cast<int>(std::lround(sr * 0.001f));
    maxCrossfade_ = static_cast<int>(std::lround(sr * 0.100f));
    corrLength_ = static_cast<int>(std::lround(sr * 0.010f));
    shortestJump_ = static_cast<int>(sampleRate / 400);
    longestJump_ = shortestJump_ + static_cast<int>(std::ceil(sr / minHz));
    hasOwn_ = ownTracker;
    if (ownTracker && !own_.prepare(sampleRate, minHz)) return false;

    // While it fades out the old head is up to two jumps from the write head, and a match needs a window beyond it
    capacity_ = powerOfTwoAtLeast(2 * longestJump_ + corrLength_ + 4 * minCrossfade_ + 64);
    mask_ = capacity_ - 1;
    buffer_.assign(static_cast<size_t>(capacity_), 0.0f);
    ref_.assign(static_cast<size_t>(corrLength_ / 2), 0.0f);
    candidates_.assign(static_cast<size_t>(corrLength_ + 2 * kSearchSlack), 0.0f);

    fadeTable_.resize(kFadeSteps + 2);
    for (int i = 0; i <= kFadeSteps + 1; ++i) fadeTable_[static_cast<size_t>(i)] = 0.5f - 0.5f * std::cos(3.14159265f * static_cast<float>(i) / kFadeSteps);
    reset();
    return true;
}

void PitchShifter::reset() {
    std::fill(buffer_.begin(), buffer_.end(), 0.0f);
    write_ = 0;
    if (hasOwn_) own_.reset();
    lowpassState_[0] = {};
    lowpassState_[1] = {};
    filterRatio_ = -1.0f;
    current_ = previous_ = static_cast<int64_t>(kMinDelay) * kOne;
    fadeLength_ = fadePos_ = 0;
    fadeScale_ = fadeBase_ = 0.0f;
    wait_ = 0;
    jumpGuess_ = static_cast<int>(std::lround(static_cast<float>(sampleRate_) * 0.006f));
}

// Cubic Hermite read at a fractional delay (at least kMinDelay)
float PitchShifter::read(int64_t delayQ) const noexcept {
    const int di = static_cast<int>((delayQ + (kOne - 1)) >> 32);
    // Distance down to the delay, from its low 32 bits: a 64-bit to float conversion is a library call on a 32-bit core
    const float t = static_cast<float>(0u - static_cast<uint32_t>(delayQ)) * (1.0f / kQ32);
    const float xm1 = at(di + 1), x0 = at(di), x1 = at(di - 1), x2 = at(di - 2);
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * t + c2) * t + c1) * t + x0;
}

// 4th-order Butterworth keeping the shifted-up spectrum under Nyquist
void PitchShifter::updateFilters(float ratio) noexcept {
    const float r = std::max(filterFloor_, ratio);
    if (std::fabs(r - filterRatio_) < 1.0e-3f) return;
    filterRatio_ = r;
    const float sr = static_cast<float>(sampleRate_);
    const float cutoff = std::min(0.45f * sr / r, 20000.0f);
    lowpass_[0] = lowpassCoeffs(cutoff, sr, 0.5412f);
    lowpass_[1] = lowpassCoeffs(cutoff, sr, 1.3066f);
}

void PitchShifter::process(float* samples, uint32_t frames, float ratioStart, float ratioEnd, const PeriodTracker* tracker) noexcept {
    if (buffer_.empty() || frames == 0) return;
    if (tracker == nullptr) {
        if (!hasOwn_) return;
        own_.push(samples, frames);
        tracker = &own_;
    }
    updateFilters(std::max(ratioStart, ratioEnd));

    const float step0 = 1.0f - ratioStart;
    const float step1 = 1.0f - ratioEnd;
    int64_t stepQ = static_cast<int64_t>(step0 * kQ32);
    const int64_t stepEndQ = static_cast<int64_t>(step1 * kQ32);
    const int64_t stepDelta = (stepEndQ - stepQ) / static_cast<int64_t>(frames);
    const float meanStep = 0.5f * (step0 + step1);
    const float speed = std::fabs(meanStep);
    const bool upward = meanStep < -1.0e-6f;

    // The period of what is played now; one the head has refined itself is kept while the tracker agrees with it
    const bool trusted = tracker->trusted();
    if (trusted && std::abs(tracker->period() - jumpGuess_) > kReach) jumpGuess_ = std::clamp(tracker->period(), shortestJump_, longestJump_);
    const int attackAt = tracker->attackAt();

    const int64_t minQ = static_cast<int64_t>(kMinDelay) * kOne;
    const int64_t maxQ = static_cast<int64_t>(capacity_ - 8) * kOne;

    for (uint32_t i = 0; i < frames; ++i) {
        float v = processBiquad(lowpass_[0], lowpassState_[0], samples[i]);
        v = processBiquad(lowpass_[1], lowpassState_[1], v);
        buffer_[static_cast<size_t>(write_)] = v;
        write_ = (write_ + 1) & mask_;
        if (wait_ > 0) --wait_;
        if (static_cast<int>(i) == attackAt) attack(speed, upward);

        if (fadePos_ >= fadeLength_) maybeSplice(speed, upward, trusted);

        float y;
        if (fadePos_ < fadeLength_) {
            const float x = fadeBase_ + static_cast<float>(fadePos_ + 1) * fadeScale_;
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

// Jump the read head by a period before it meets the write head (pitch up) or once it lags a period behind (pitch down)
void PitchShifter::maybeSplice(float speed, bool upward, bool trusted) noexcept {
    const int cur = static_cast<int>(current_ >> 32);
    const int shortest = shortestJump_;
    float score = 0.0f;
    // Length of a fade that lasts while the heads move by `distance`
    auto fadeOver = [&](float distance) {
        return static_cast<int>(std::clamp(distance / std::max(speed, 1.0e-6f), static_cast<float>(minCrossfade_), static_cast<float>(maxCrossfade_)));
    };

    if (upward) {
        // The head closes in on the write head: it jumps back one period while it still has room to fade out
        const int room = cur - kMinDelay - 1;
        const int least = static_cast<int>(speed * static_cast<float>(minCrossfade_)) + 1;  // room the shortest fade needs
        if (room > std::max(least, jumpGuess_)) return;
        const float target = match(cur, cur + std::max(shortest, jumpGuess_ - kSearchSlack), cur + jumpGuess_ + kSearchSlack, score);
        const int jump = static_cast<int>(std::lround(target - static_cast<float>(cur)));
        if (score >= kPoorScore) jumpGuess_ = std::clamp(jump, shortest, longestJump_);
        // The fade lasts until the next jump is due, and no longer than the old head can still play
        splice(target, fadeOver(static_cast<float>(std::min(jump, room))));
        return;
    }

    // Lagging: the head can only jump as far forward as it is behind, so it waits for one period of what is played now
    if (wait_ > 0) return;
    const int room = cur - kMinDelay - 2;
    if (room < std::max(shortest, jumpGuess_ + kReach)) return;
    const float target = match(cur, cur - std::min(room, jumpGuess_ + kSearchSlack), cur - std::max(shortest, jumpGuess_ - kSearchSlack), score);
    if (score < kPoorScore && trusted && room < longestJump_) {
        // That period does not hold where the head is: it waits for the next measurement, as long as the line allows
        wait_ = kRetryDelay;
        return;
    }
    const int jump = static_cast<int>(std::lround(static_cast<float>(cur) - target));
    if (score >= kPoorScore) jumpGuess_ = std::clamp(jump, shortest, longestJump_);
    // The fade ends when the next jump is due: this jump's time, sooner when the head is further behind than one period
    splice(target, fadeOver(static_cast<float>(std::min(jump, 2 * jump - room))));
}

void PitchShifter::restart(float ratio) noexcept {
    if (buffer_.empty()) return;
    const float speed = std::fabs(1.0f - ratio);
    const bool upward = ratio > 1.0f + 1.0e-6f;
    // Going up the head needs room for the fade and a first stretch before its first jump back; otherwise it sits at the write head
    const int near = upward ? kMinDelay + 1 + static_cast<int>(speed * static_cast<float>(minCrossfade_)) + shortestJump_ : kMinDelay;
    if (upward) jumpGuess_ = shortestJump_;
    wait_ = 0;
    splice(static_cast<float>(near), minCrossfade_);
}

// A pick attack well above what was ringing: the head goes next to the write head, what it was playing is masked
void PitchShifter::attack(float speed, bool upward) noexcept {
    const int cur = static_cast<int>(current_ >> 32);
    // Going up the head needs room for this fade and for a first stretch of the note
    const int near = upward ? kMinDelay + 1 + static_cast<int>(speed * static_cast<float>(minCrossfade_)) + shortestJump_ : kMinDelay;
    // Not worth a jump when the head gets to the attack by itself before the fade would end (it closes in at the pitch ratio when going down)
    const int close = upward ? shortestJump_ : static_cast<int>((1.0f - speed) * static_cast<float>(minCrossfade_));
    if (cur <= near + close) {
        // Going down the head it has just left is a jump behind: the rest of a long fade would play the attack again, late
        if (!upward && fadeLength_ - fadePos_ > minCrossfade_) {
            fadeBase_ += static_cast<float>(fadePos_) * fadeScale_;
            fadeScale_ = (static_cast<float>(kFadeSteps) - fadeBase_) / static_cast<float>(minCrossfade_ + 1);
            fadeLength_ = minCrossfade_;
            fadePos_ = 0;
        }
        return;
    }
    if (upward) jumpGuess_ = shortestJump_;
    wait_ = 0;
    splice(static_cast<float>(near), minCrossfade_);
}

// Starts the fade from the current head to a head at the delay `target`
void PitchShifter::splice(float target, int fade) noexcept {
    previous_ = current_;
    // A match starts from the whole-sample part of the head: its fraction stays in the jump, or every jump would shorten the delay a little
    const int64_t jumped = static_cast<int64_t>(target * kQ32) + (current_ & (kOne - 1));
    current_ = std::clamp(jumped, static_cast<int64_t>(kMinDelay) * kOne, static_cast<int64_t>(capacity_ - 8) * kOne);
    fadeLength_ = fade;
    fadePos_ = 0;
    fadeBase_ = 0.0f;
    fadeScale_ = static_cast<float>(kFadeSteps) / static_cast<float>(fade + 1);
}

float PitchShifter::match(int from, int lo, int hi, float& score) noexcept {
    const int length = corrLength_;
    const int limitHi = capacity_ - length - 8;
    score = 0.0f;
    lo = std::max(lo, kMinDelay + 1);
    hi = std::min({hi, limitHi, lo + 2 * kSearchSlack});
    if (lo > hi) return static_cast<float>(std::clamp(lo, kMinDelay + 1, limitHi));

    // The window lies around the head where the write head leaves room for it, behind the head otherwise
    const int ahead = std::max(0, std::min(length / 2, std::min(from, lo) - 1));
    const int behind = length - ahead;
    // Every second sample of it, oldest first: enough to place a match and half the work
    const int terms = length / 2;
    for (int j = 0; j < terms; ++j) ref_[static_cast<size_t>(j)] = at(from + behind - 2 * j);
    const float refEnergy = dot<1>(ref_.data(), ref_.data(), terms);
    // The stretch the candidates lie in, oldest first: the window at the delay d starts at hi - d
    const int count = hi - lo + 1;
    const int span = count - 1 + 2 * (terms - 1) + 1;
    const float* c = candidates_.data();
    copyRing(buffer_, mask_, (write_ - (hi + behind)) & mask_, span, candidates_.data());

    std::array<float, 2 * kSearchSlack + 1> scores{};
    // Energy of the windows at the two longest delays; the others follow from them, two samples at a time
    float energy[2] = {0.0f, 0.0f};
    for (int j = 0; j < terms; ++j) {
        energy[0] += c[2 * j] * c[2 * j];
        energy[1] += c[2 * j + 1] * c[2 * j + 1];
    }
    float bestScore = -2.0f;
    int best = 0;
    for (int k = 0; k < count; ++k) {
        float& e = energy[k & 1];
        const float cross = dot<2>(ref_.data(), c + k, terms);
        const float s = cross / std::sqrt(refEnergy * std::max(e, 0.0f) + kTiny);
        scores[static_cast<size_t>(k)] = s;
        if (s > bestScore) {
            bestScore = s;
            best = k;
        }
        // The window two samples on: its oldest sample leaves, a newer one enters
        if (k + 2 < count) e += c[k + 2 * terms] * c[k + 2 * terms] - c[k] * c[k];
    }
    // `k` counts from the longest delay down
    float refine = 0.0f;
    if (best > 0 && best < count - 1) {
        const float longer = scores[static_cast<size_t>(best) - 1];
        const float shorter = scores[static_cast<size_t>(best) + 1];
        const float den = shorter - 2.0f * bestScore + longer;
        if (den < 0.0f) refine = std::clamp(0.5f * (shorter - longer) / den, -0.5f, 0.5f);
    }
    score = bestScore;
    return static_cast<float>(hi - best) + refine;
}

}  // namespace audionode::dsp
