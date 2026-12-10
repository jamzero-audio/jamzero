#include "jamzero/audiobus/concealment.hpp"

#include <algorithm>
#include <cmath>

namespace jamzero::audiobus {

namespace {

// Normalized correlation of a and b over n samples (0 when either is silent)
float correlation(const float* a, const float* b, uint32_t n) noexcept {
    float ab = 0.0f, aa = 0.0f, bb = 0.0f;
    for (uint32_t i = 0; i < n; ++i) {
        ab += a[i] * b[i];
        aa += a[i] * a[i];
        bb += b[i] * b[i];
    }
    const float d = aa * bb;
    return d > 1e-20f ? ab / std::sqrt(d) : 0.0f;
}

}  // namespace

void Concealer::prepare(uint32_t sampleRate, uint32_t channels, uint32_t maxBlock) {
    channels_ = std::min<uint32_t>(std::max<uint32_t>(channels, 1), 2);
    const double rate = static_cast<double>(sampleRate);
    minLag_ = std::max<uint32_t>(16, static_cast<uint32_t>(0.0025 * rate));
    maxLag_ = std::max<uint32_t>(minLag_ + 16, static_cast<uint32_t>(0.025 * rate));
    window_ = std::max<uint32_t>(16, static_cast<uint32_t>(0.005 * rate));
    decimation_ = std::max<uint32_t>(1, sampleRate / 6000);  // the coarse search runs at about 6 kHz
    hold_ = static_cast<uint32_t>(0.010 * rate);
    fade_ = std::max<uint32_t>(1, static_cast<uint32_t>(0.010 * rate));
    crossfade_ = std::max<uint32_t>(1, static_cast<uint32_t>(0.001 * rate));
    junctionLen_ = std::max<uint32_t>(1, static_cast<uint32_t>(0.00067 * rate));
    // The repeated period must stay intact while real blocks are written after a gap
    uint32_t size = 1;
    while (size < maxLag_ + window_ + maxBlock + decimation_) size <<= 1;
    mask_ = size - 1;
    for (uint32_t c = 0; c < 2; ++c) history_[c].assign(c < channels_ ? size : 0, 0.0f);
    mono_.assign(maxLag_ + window_, 0.0f);
    coarse_.assign((maxLag_ + window_) / decimation_ + 1, 0.0f);
    count_ = 0;
    reset();
}

void Concealer::reset() noexcept {
    write_ = 0;
    filled_ = 0;
    concealing_ = false;
    faded_ = false;
    t_ = 0;
    for (uint32_t c = 0; c < channels_; ++c) std::fill(history_[c].begin(), history_[c].end(), 0.0f);
}

float Concealer::gainAt(uint64_t t) const noexcept {
    if (t < hold_) return 1.0f;
    if (t >= static_cast<uint64_t>(hold_) + fade_) return 0.0f;
    return 1.0f - static_cast<float>(t - hold_) / static_cast<float>(fade_);
}

// decay^(r + 1) for the repetition r that sample t is in (one pow per repetition)
float Concealer::repeatGain(uint64_t t) const noexcept {
    const uint64_t r = t / period_;
    if (r != cachedRepeat_) {
        cachedRepeat_ = r;
        cachedGain_ = std::pow(decay_, static_cast<float>(r + 1));
    }
    return cachedGain_;
}

float Concealer::synth(uint32_t c, uint64_t t) const noexcept {
    if (faded_ || period_ == 0) return 0.0f;
    const uint32_t slot = (base_ + static_cast<uint32_t>(t % period_)) & mask_;
    float v = history_[c][slot] * repeatGain(t);
    if (t < junctionLen_) v += junction_[c] * (1.0f - static_cast<float>(t) / static_cast<float>(junctionLen_));
    return v * gainAt(t);
}

void Concealer::findPeriod() noexcept {
    // The last maxLag + window samples, channels averaged, oldest first
    const uint32_t n = maxLag_ + window_;
    const uint32_t start = write_ - n;
    const float scale = 1.0f / static_cast<float>(channels_);
    for (uint32_t i = 0; i < n; ++i) {
        float s = 0.0f;
        for (uint32_t c = 0; c < channels_; ++c) s += history_[c][(start + i) & mask_];
        mono_[i] = s * scale;
    }
    // Coarse search on a decimated copy (box filter), then the neighbourhood at full rate
    const uint32_t d = decimation_;
    const uint32_t cn = n / d;
    for (uint32_t k = 0; k < cn; ++k) {
        float s = 0.0f;
        for (uint32_t j = 0; j < d; ++j) s += mono_[n - cn * d + k * d + j];
        coarse_[k] = s;
    }
    const uint32_t cw = std::max<uint32_t>(4, window_ / d);
    uint32_t bestCoarse = minLag_ / d;
    float best = -2.0f;
    // Only lags within what was heard (a stream that started less than maxLag + window ago)
    const uint32_t maxLag = std::min(maxLag_, filled_ - window_);
    for (uint32_t lag = std::max<uint32_t>(1, minLag_ / d); lag <= maxLag / d && lag + cw <= cn; ++lag) {
        const float r = correlation(&coarse_[cn - cw], &coarse_[cn - cw - lag], cw);
        if (r > best) {
            best = r;
            bestCoarse = lag;
        }
    }
    const uint32_t lo = std::max(minLag_, bestCoarse * d > d ? bestCoarse * d - d : minLag_);
    const uint32_t hi = std::min(maxLag, bestCoarse * d + d);
    period_ = std::min(std::max(bestCoarse * d, minLag_), maxLag);
    best = -2.0f;
    for (uint32_t lag = lo; lag <= hi; ++lag) {
        const float r = correlation(&mono_[n - window_], &mono_[n - window_ - lag], window_);
        if (r > best) {
            best = r;
            period_ = lag;
        }
    }
    match_ = best;
    // The level change over one period: what the repetitions follow
    float last = 0.0f, before = 0.0f;
    for (uint32_t i = n - window_; i < n; ++i) {
        last += mono_[i] * mono_[i];
        before += mono_[i - period_] * mono_[i - period_];
    }
    decay_ = before > 1e-20f ? std::min(1.0f, std::sqrt(last / before)) : 1.0f;
    cachedRepeat_ = 0;
    cachedGain_ = decay_;
}

bool Concealer::conceal(float* const* channels, uint32_t frames) noexcept {
    if (channels_ == 0) return false;
    if (!concealing_) {
        if (filled_ < minLag_ + window_) return false;  // not enough heard to continue it (7.5 ms)
        findPeriod();
        base_ = write_ - period_;  // the repeated period ends where the sound stopped
        concealing_ = true;
        faded_ = false;
        t_ = 0;
        // The first repeated sample against the next one the last two heard point to
        for (uint32_t c = 0; c < channels_; ++c) {
            const float a = history_[c][(write_ - 1) & mask_], b = history_[c][(write_ - 2) & mask_];
            junction_[c] = 0.0f;
            junction_[c] = (2.0f * a - b) - history_[c][base_ & mask_] * repeatGain(0);
        }
        ++count_;
    }
    if (faded_) return false;
    for (uint32_t c = 0; c < channels_; ++c) {
        for (uint32_t i = 0; i < frames; ++i) channels[c][i] = synth(c, t_ + i);
    }
    t_ += frames;
    if (t_ >= static_cast<uint64_t>(hold_) + fade_) faded_ = true;
    return true;
}

void Concealer::onReal(float* const* channels, uint32_t frames) noexcept {
    if (channels_ == 0) return;
    // Kept as heard from the source, not as crossfaded: the next search looks at the source's own signal
    for (uint32_t c = 0; c < channels_; ++c) {
        float* h = history_[c].data();
        for (uint32_t i = 0; i < frames; ++i) h[(write_ + i) & mask_] = channels[c][i];
    }
    if (concealing_) {
        // base_ .. base_ + period_ is older than what was just written (the history holds a period, a window and a block)
        const uint32_t n = std::min(frames, crossfade_);
        for (uint32_t i = 0; i < n; ++i) {
            const float w = static_cast<float>(i + 1) / static_cast<float>(n + 1);
            for (uint32_t c = 0; c < channels_; ++c) channels[c][i] = channels[c][i] * w + synth(c, t_ + i) * (1.0f - w);
        }
        concealing_ = false;
        faded_ = false;
    }
    write_ += frames;
    filled_ = std::min<uint32_t>(filled_ + frames, mask_ + 1);
}

}  // namespace jamzero::audiobus
