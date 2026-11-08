#include "audionode/testkit/analysis.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace audionode::testkit {

namespace {
constexpr double kTwoPi = 6.283185307179586476925286766559;

size_t clampEnd(const Signal& s, size_t end) { return std::min(end, s.size()); }
}  // namespace

double rms(const Signal& s, size_t begin, size_t end) {
    end = clampEnd(s, end);
    if (begin >= end) return 0.0;
    double sum = 0.0;
    for (size_t i = begin; i < end; ++i) sum += static_cast<double>(s[i]) * s[i];
    return std::sqrt(sum / static_cast<double>(end - begin));
}

double peak(const Signal& s, size_t begin, size_t end) {
    end = clampEnd(s, end);
    double p = 0.0;
    for (size_t i = begin; i < end; ++i) p = std::max(p, static_cast<double>(std::fabs(s[i])));
    return p;
}

double maxAbsDiff(const Signal& a, const Signal& b) {
    const size_t n = std::min(a.size(), b.size());
    double d = 0.0;
    for (size_t i = 0; i < n; ++i) d = std::max(d, static_cast<double>(std::fabs(a[i] - b[i])));
    return d;
}

double snrDb(const Signal& reference, const Signal& test) {
    const size_t n = std::min(reference.size(), test.size());
    double sig = 0.0, err = 0.0;
    for (size_t i = 0; i < n; ++i) {
        sig += static_cast<double>(reference[i]) * reference[i];
        const double e = static_cast<double>(reference[i]) - test[i];
        err += e * e;
    }
    if (err <= 0.0) return 300.0;
    if (sig <= 0.0) return -300.0;
    return 10.0 * std::log10(sig / err);
}

double toneAmplitude(const Signal& s, double freqHz, uint32_t sampleRate, size_t begin, size_t end) {
    end = clampEnd(s, end);
    if (begin >= end) return 0.0;
    const double w = kTwoPi * freqHz / sampleRate;
    double re = 0.0, im = 0.0;
    for (size_t i = begin; i < end; ++i) {
        const double phase = w * static_cast<double>(i - begin);
        re += s[i] * std::cos(phase);
        im += s[i] * std::sin(phase);
    }
    return 2.0 * std::sqrt(re * re + im * im) / static_cast<double>(end - begin);
}

int64_t bestLag(const Signal& reference, const Signal& test, int64_t maxLag) {
    int64_t best = 0;
    double bestScore = -1e300;
    const int64_t n = static_cast<int64_t>(std::min(reference.size(), test.size()));
    for (int64_t lag = -maxLag; lag <= maxLag; ++lag) {
        double score = 0.0;
        for (int64_t i = 0; i < n; ++i) {
            const int64_t j = i + lag;
            if (j < 0 || j >= n) continue;
            score += static_cast<double>(reference[static_cast<size_t>(i)]) * test[static_cast<size_t>(j)];
        }
        if (score > bestScore) {
            bestScore = score;
            best = lag;
        }
    }
    return best;
}

uint64_t hashSignal(const Signal& s) {
    uint64_t h = 1469598103934665603ull;  // FNV-1a
    for (const float v : s) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        for (int i = 0; i < 4; ++i) {
            h ^= (bits >> (8 * i)) & 0xFF;
            h *= 1099511628211ull;
        }
    }
    return h;
}

}  // namespace audionode::testkit
