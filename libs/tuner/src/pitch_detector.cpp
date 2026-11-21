#include "audionode/tuner/pitch_detector.hpp"

#include <algorithm>
#include <cmath>

namespace audionode::tuner {

namespace {

constexpr float kCoarseRate = 12000.0f;   // YIN runs here: enough for 1 kHz with several harmonics, 16x cheaper than 48 kHz
constexpr size_t kCoarseWindow = 1024;    // 85 ms at 12 kHz: 3.5 periods of a 41 Hz bass string
constexpr size_t kCoarseHop = 512;        // an analysis every 43 ms
constexpr float kYinThreshold = 0.12f;    // first dip below this is the period (same value as the motp tracker)
constexpr float kVoicedLimit = 0.30f;     // no dip under the threshold: the deepest one counts when it is below this
constexpr size_t kFineWindowMin = 1024;
constexpr size_t kFineWindowMax = 3584;

size_t powerOfTwoAtLeast(size_t n) {
    size_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

// Offset of the minimum of a parabola through three equally spaced points, in [-1, 1]
float parabolicOffset(float a, float b, float c) {
    const float denom = a - 2.0f * b + c;
    if (std::fabs(denom) < 1e-20f) return 0.0f;
    return std::clamp(0.5f * (a - c) / denom, -1.0f, 1.0f);
}

}  // namespace

bool PitchDetector::prepare(const PitchConfig& config) {
    if (config.sampleRate < 8000 || config.minHz <= 0.0f || config.maxHz <= config.minHz) return false;
    config_ = config;
    decimation_ = std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(static_cast<float>(config.sampleRate) / kCoarseRate)));
    const float rate = static_cast<float>(config.sampleRate) / static_cast<float>(decimation_);
    window_ = kCoarseWindow;
    hop_ = kCoarseHop;
    tauMin_ = std::max<size_t>(2, static_cast<size_t>(std::floor(rate / config.maxHz)));
    tauMax_ = static_cast<size_t>(std::ceil(rate / config.minHz)) + 1;
    if (tauMax_ * 2 > window_) return false;  // the lowest note must fit twice in the window

    const double cutoff = std::min(3000.0, 0.45 * static_cast<double>(rate));
    lowpass_[0] = dsp::designBiquad(dsp::FilterType::LowPass, config.sampleRate, cutoff, 0.5412, 0.0);
    lowpass_[1] = dsp::designBiquad(dsp::FilterType::LowPass, config.sampleRate, cutoff, 1.3066, 0.0);

    const size_t coarseNeeded = window_ + tauMax_;
    const size_t fineLagMax = (tauMax_ + 2) * decimation_ + 2;
    history_.assign(powerOfTwoAtLeast(std::max<size_t>(coarseNeeded * decimation_, kFineWindowMax + fineLagMax) + 1), 0.0f);
    historyMask_ = history_.size() - 1;
    decimated_.assign(powerOfTwoAtLeast(coarseNeeded + 1), 0.0f);
    decimatedMask_ = decimated_.size() - 1;
    linear_.assign(coarseNeeded + 1, 0.0f);
    diff_.assign(tauMax_ + 2, 0.0f);
    cmnd_.assign(tauMax_ + 2, 1.0f);
    fine_.assign(kFineWindowMax + fineLagMax + 1, 0.0f);
    fineDiff_.assign(2 * decimation_ + 4, 0.0f);
    reset();
    return true;
}

void PitchDetector::reset() {
    std::fill(history_.begin(), history_.end(), 0.0f);
    std::fill(decimated_.begin(), decimated_.end(), 0.0f);
    lowpassState_[0] = {};
    lowpassState_[1] = {};
    total_ = 0;
    decimatedTotal_ = 0;
    phase_ = 0;
    sinceAnalysis_ = 0;
    result_ = {};
}

size_t PitchDetector::push(const float* samples, size_t count, bool& ready) {
    ready = false;
    if (history_.empty()) return count;
    const size_t needed = window_ + tauMax_;
    size_t used = 0;
    while (used < count) {
        const float s = samples[used++];
        history_[total_ & historyMask_] = s;
        ++total_;
        float y = dsp::processBiquad(lowpass_[0], lowpassState_[0], s);
        y = dsp::processBiquad(lowpass_[1], lowpassState_[1], y);
        if (++phase_ < decimation_) continue;
        phase_ = 0;
        decimated_[decimatedTotal_ & decimatedMask_] = y;
        ++decimatedTotal_;
        ++sinceAnalysis_;
        if (decimatedTotal_ >= needed && sinceAnalysis_ >= hop_) {
            sinceAnalysis_ = 0;
            analyze();
            ready = true;
            return used;
        }
    }
    return used;
}

void PitchDetector::analyze() {
    const size_t n = window_ + tauMax_;
    result_ = {};
    double energy = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const float v = decimated_[(decimatedTotal_ - n + i) & decimatedMask_];
        linear_[i] = v;
        energy += static_cast<double>(v) * static_cast<double>(v);
    }
    result_.level = static_cast<float>(std::sqrt(energy / static_cast<double>(n)));
    if (result_.level < config_.silenceRms) return;

    float clarity = 0.0f;
    const float coarse = coarsePeriod(clarity);
    if (coarse <= 0.0f) return;
    const float fine = finePeriod(coarse * static_cast<float>(decimation_));
    if (fine <= 0.0f) return;
    result_.voiced = true;
    result_.frequencyHz = static_cast<float>(config_.sampleRate) / fine;
    result_.clarity = clarity;
}

float PitchDetector::coarsePeriod(float& clarity) {
    const float* y = linear_.data();
    for (size_t tau = 1; tau <= tauMax_; ++tau) {
        float d = 0.0f;
        for (size_t j = 0; j < window_; ++j) {
            const float e = y[j] - y[j + tau];
            d += e * e;
        }
        diff_[tau] = d;
    }

    // Cumulative mean normalized difference: removes the bias toward short lags
    cmnd_[0] = 1.0f;
    double running = 0.0;
    for (size_t tau = 1; tau <= tauMax_; ++tau) {
        running += static_cast<double>(diff_[tau]);
        cmnd_[tau] = running > 0.0 ? static_cast<float>(static_cast<double>(diff_[tau]) * static_cast<double>(tau) / running) : 1.0f;
    }

    // The first dip under the threshold, followed down to its bottom
    const size_t last = tauMax_ - 1;  // the interpolation needs a neighbour on both sides
    size_t best = 0;
    for (size_t tau = tauMin_; tau <= last; ++tau) {
        if (cmnd_[tau] < kYinThreshold) {
            while (tau + 1 <= last && cmnd_[tau + 1] < cmnd_[tau]) ++tau;
            best = tau;
            break;
        }
    }
    if (best == 0) {
        float deepest = 2.0f;
        for (size_t tau = tauMin_; tau <= last; ++tau) {
            if (cmnd_[tau] < deepest) {
                deepest = cmnd_[tau];
                best = tau;
            }
        }
        if (best == 0 || deepest > kVoicedLimit) return 0.0f;
    }
    clarity = std::clamp(1.0f - cmnd_[best], 0.0f, 1.0f);
    return static_cast<float>(best) + parabolicOffset(cmnd_[best - 1], cmnd_[best], cmnd_[best + 1]);
}

float PitchDetector::finePeriod(float lagCenter) {
    const size_t center = static_cast<size_t>(std::lround(lagCenter));
    const size_t lo = std::max<size_t>(2, center > decimation_ + 1 ? center - decimation_ - 1 : 2);
    const size_t hi = center + decimation_ + 1;
    const size_t count = hi - lo + 1;
    size_t window = std::clamp<size_t>(3 * center, kFineWindowMin, kFineWindowMax);
    const size_t span = window + hi;
    if (span > total_ || span > history_.size() || count > fineDiff_.size() || span > fine_.size()) return lagCenter;

    // The newest samples in time order, so the lag loops below are plain contiguous sums
    for (size_t i = 0; i < span; ++i) fine_[i] = history_[(total_ - span + i) & historyMask_];
    const float* x = fine_.data() + hi;  // x[j] is `hi` samples after the oldest one used by the longest lag
    for (size_t k = 0; k < count; ++k) {
        const size_t lag = lo + k;
        float d = 0.0f;
        for (size_t j = 0; j < window; ++j) {
            const float e = x[j] - x[static_cast<std::ptrdiff_t>(j) - static_cast<std::ptrdiff_t>(lag)];
            d += e * e;
        }
        fineDiff_[k] = d;
    }
    size_t at = 0;
    for (size_t k = 1; k < count; ++k) {
        if (fineDiff_[k] < fineDiff_[at]) at = k;
    }
    if (at == 0 || at + 1 >= count) return lagCenter;  // the minimum sits on the edge: keep the coarse value
    return static_cast<float>(lo + at) + parabolicOffset(fineDiff_[at - 1], fineDiff_[at], fineDiff_[at + 1]);
}

}  // namespace audionode::tuner
