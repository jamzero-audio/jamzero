#include "audionode/dsp/rate_converter.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace audionode::dsp {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kPassFraction = 0.91;  // cutoff (-6 dB) as a share of the lower Nyquist frequency
constexpr double kKaiserBeta = 7.0;     // about 70 dB of stop band
constexpr uint32_t kMaxPhases = 1024;

// Modified Bessel function of the first kind, order 0 (series; converges quickly for the betas used here)
double besselI0(double x) {
    double sum = 1.0, term = 1.0;
    const double q = x * x / 4.0;
    for (int k = 1; k < 64; ++k) {
        term *= q / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}

}  // namespace

bool RateConverter::prepare(uint32_t inRate, uint32_t outRate, uint32_t channels, uint32_t taps) {
    if (inRate < 8000 || inRate > 384000 || outRate < 8000 || outRate > 384000 || channels == 0 || taps < 8) return false;
    const uint32_t g = std::gcd(inRate, outRate);
    const uint32_t up = outRate / g, down = inRate / g;
    if (up > kMaxPhases) return false;

    inRate_ = inRate;
    outRate_ = outRate;
    channels_ = channels;
    up_ = up;
    down_ = down;
    if (bypass()) {
        taps_ = 0;
        coeffs_.clear();
        history_.clear();
        return true;
    }

    // Going down by r the cutoff moves r times lower, so the filter needs r times more taps for the same transition width
    const double ratio = static_cast<double>(down) / static_cast<double>(up);
    taps_ = static_cast<uint32_t>(std::ceil(taps * std::max(1.0, ratio)));
    const size_t length = static_cast<size_t>(taps_) * up_;  // prototype at the rate in x up
    // Cutoff in cycles per sample of the up-sampled signal
    const double cutoff = 0.5 * kPassFraction / static_cast<double>(std::max(up_, down_));
    const double centre = (static_cast<double>(length) - 1.0) / 2.0;
    const double norm = besselI0(kKaiserBeta);
    std::vector<double> proto(length);
    for (size_t n = 0; n < length; ++n) {
        const double t = static_cast<double>(n) - centre;
        const double sinc = t == 0.0 ? 2.0 * cutoff : std::sin(2.0 * kPi * cutoff * t) / (kPi * t);
        const double w = (2.0 * static_cast<double>(n)) / (static_cast<double>(length) - 1.0) - 1.0;
        proto[n] = sinc * besselI0(kKaiserBeta * std::sqrt(std::max(0.0, 1.0 - w * w))) / norm;
    }
    // Unity gain at DC through every branch: each branch sums to 1
    coeffs_.assign(length, 0.0f);
    for (uint32_t p = 0; p < up_; ++p) {
        double sum = 0.0;
        for (uint32_t k = 0; k < taps_; ++k) sum += proto[static_cast<size_t>(k) * up_ + p];
        // Branch p weights x[i - k] by proto[k * up + p]; stored oldest first so the dot product walks the history forwards
        for (uint32_t k = 0; k < taps_; ++k) {
            coeffs_[static_cast<size_t>(p) * taps_ + (taps_ - 1 - k)] = static_cast<float>(proto[static_cast<size_t>(k) * up_ + p] / sum);
        }
    }
    history_.assign(channels_, std::vector<float>(taps_ - 1 + kChunk, 0.0f));
    reset();
    return true;
}

void RateConverter::reset() noexcept {
    for (auto& h : history_) std::fill(h.begin(), h.end(), 0.0f);
    filled_ = taps_ > 0 ? taps_ - 1 : 0;
    next_ = filled_;
    phase_ = 0;
}

double RateConverter::latencySeconds() const noexcept {
    if (bypass() || taps_ == 0) return 0.0;
    const double length = static_cast<double>(taps_) * up_;
    return (length - 1.0) / 2.0 / (static_cast<double>(up_) * inRate_);
}

size_t RateConverter::maxOutFrames(size_t inFrames) const noexcept {
    if (bypass()) return inFrames;
    return (inFrames * up_ + down_ - 1) / down_ + 1;
}

size_t RateConverter::process(const float* const* in, size_t inFrames, float* const* out) noexcept {
    if (bypass()) {
        for (uint32_t c = 0; c < channels_; ++c) {
            if (out[c] != in[c]) std::memcpy(out[c], in[c], inFrames * sizeof(float));
        }
        return inFrames;
    }
    size_t produced = 0;
    for (size_t done = 0; done < inFrames;) {
        const size_t n = std::min(kChunk, inFrames - done);
        convertChunk(in, n, out, done, produced);
        done += n;
    }
    return produced;
}

void RateConverter::convertChunk(const float* const* in, size_t frames, float* const* out, size_t offset, size_t& produced) noexcept {
    for (uint32_t c = 0; c < channels_; ++c) std::memcpy(history_[c].data() + filled_, in[c] + offset, frames * sizeof(float));
    filled_ += frames;

    const size_t span = taps_ - 1;
    while (next_ < filled_) {
        const float* h = coeffs_.data() + static_cast<size_t>(phase_) * taps_;
        const size_t first = next_ - span;
        for (uint32_t c = 0; c < channels_; ++c) {
            const float* x = history_[c].data() + first;
            float a0 = 0.f, a1 = 0.f, a2 = 0.f, a3 = 0.f;
            uint32_t k = 0;
            for (; k + 4 <= taps_; k += 4) {
                a0 += h[k] * x[k];
                a1 += h[k + 1] * x[k + 1];
                a2 += h[k + 2] * x[k + 2];
                a3 += h[k + 3] * x[k + 3];
            }
            for (; k < taps_; ++k) a0 += h[k] * x[k];
            out[c][produced] = (a0 + a1) + (a2 + a3);
        }
        ++produced;
        phase_ += down_;
        next_ += phase_ / up_;
        phase_ %= up_;
    }

    // Keep the frames the next outputs still look at
    const size_t drop = next_ - span;
    if (drop > 0) {
        const size_t keep = filled_ > drop ? filled_ - drop : 0;
        for (uint32_t c = 0; c < channels_; ++c) std::memmove(history_[c].data(), history_[c].data() + drop, keep * sizeof(float));
        filled_ = keep;
        next_ -= drop;
    }
}

}  // namespace audionode::dsp
