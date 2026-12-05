#include "fir_amp_design.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>

namespace jamzero::guitar::firamp {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kFftSize = 2 * kBins;             // the design works on 512 points
constexpr float kTableStep = 1.0f / 65536.0f;   // smallest step of a table value, and the floor before a logarithm or a division
constexpr float kStepFirst = 1.0f / 8.0f;       // step size of the correction at the first pass
constexpr float kStepDecay = 1.0f - 1.0f / 512.0f;  // the step size shrinks by this factor at each call
constexpr float kStepLast = 1.0f / 128.0f;      // lowest step size
constexpr int kCalls = 2000;                    // calls of the schedule; a filter is corrected on every kCallStride-th one
constexpr int kCallStride = 9;
constexpr int kFade = 32;                       // taps of the raised-cosine fade at the end of a filter
constexpr float kPhaseScale = 127.0f / 128.0f;  // the phase is played 1/128 short, as the reference does
constexpr float kOutside = 5.0f * kTableStep;   // value the cab parameters read outside the table

constexpr int kConvertFft = 2048;               // points of the rate conversion (23 Hz apart at 48 kHz)
constexpr int kConvertExtra = 32;               // taps kept after the stretched length for the ringing of the band limit
constexpr double kBandLimitHz = 20500.0;        // corner of the band limit that hides the missing band above 22.05 kHz
constexpr int kBandLimitOrder = 12;             // Butterworth order: -0.3 dB at 20 kHz, about -70 dB of pre-ringing

// In-place radix-2 FFT on separate real and imaginary arrays (forward: e^(-j 2 pi k n / N))
class Fft {
public:
    explicit Fft(int size) : size_(size), cos_(static_cast<size_t>(size / 2)), sin_(static_cast<size_t>(size / 2)) {
        for (int k = 0; k < size / 2; ++k) {
            const double a = 2.0 * kPi * k / size;
            cos_[static_cast<size_t>(k)] = static_cast<float>(std::cos(a));
            sin_[static_cast<size_t>(k)] = static_cast<float>(std::sin(a));
        }
    }

    void forward(float* re, float* im) const { run(re, im, -1.0f); }

    // Scaled by 1 / N, so inverse(forward(x)) == x
    void inverse(float* re, float* im) const {
        run(re, im, 1.0f);
        const float scale = 1.0f / static_cast<float>(size_);
        for (int i = 0; i < size_; ++i) {
            re[i] *= scale;
            im[i] *= scale;
        }
    }

private:
    void run(float* re, float* im, float sign) const {
        for (int i = 1, j = 0; i < size_; ++i) {
            int bit = size_ >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) {
                std::swap(re[i], re[j]);
                std::swap(im[i], im[j]);
            }
        }
        for (int len = 2; len <= size_; len <<= 1) {
            const int half = len / 2;
            const int stride = size_ / len;
            for (int start = 0; start < size_; start += len) {
                for (int k = 0; k < half; ++k) {
                    const float wr = cos_[static_cast<size_t>(k * stride)];
                    const float wi = sign * sin_[static_cast<size_t>(k * stride)];
                    const int a = start + k, b = a + half;
                    const float vr = re[b] * wr - im[b] * wi;
                    const float vi = re[b] * wi + im[b] * wr;
                    re[b] = re[a] - vr;
                    im[b] = im[a] - vi;
                    re[a] += vr;
                    im[a] += vi;
                }
            }
        }
    }

    int size_;
    std::vector<float> cos_, sin_;
};

// Transforms of a real signal of N points through one complex FFT of N / 2 (even samples real, odd ones imaginary) and a
// split step: half the butterflies of the complex N-point transform. Bins 0..N/2 of the spectrum; the rest is their mirror
class RealFft {
public:
    explicit RealFft(int size) : half_(size / 2), fft_(size / 2), wr_(static_cast<size_t>(size / 2)), wi_(static_cast<size_t>(size / 2)),
                                 zr_(static_cast<size_t>(size / 2)), zi_(static_cast<size_t>(size / 2)) {
        for (int k = 0; k < half_; ++k) {
            const double a = 2.0 * kPi * k / size;
            wr_[static_cast<size_t>(k)] = static_cast<float>(std::cos(a));
            wi_[static_cast<size_t>(k)] = static_cast<float>(-std::sin(a));  // e^(-j 2 pi k / N)
        }
    }

    // Spectrum of x[0..N-1]: re/im[0..N/2]
    void forward(const float* x, float* re, float* im) {
        const int m = half_;
        for (int n = 0; n < m; ++n) {
            zr_[static_cast<size_t>(n)] = x[2 * n];
            zi_[static_cast<size_t>(n)] = x[2 * n + 1];
        }
        fft_.forward(zr_.data(), zi_.data());
        for (int k = 0; k <= m; ++k) {
            const int a = k % m, b = (m - k) % m;
            const float ar = zr_[static_cast<size_t>(a)], ai = zi_[static_cast<size_t>(a)];
            const float br = zr_[static_cast<size_t>(b)], bi = -zi_[static_cast<size_t>(b)];  // conj(Z[M-k])
            const float er = 0.5f * (ar + br), ei = 0.5f * (ai + bi);                     // even samples
            const float orr = 0.5f * (ai - bi), oi = -0.5f * (ar - br);                   // odd samples: (Z - conj) / 2j
            const float tr = k < m ? wr_[static_cast<size_t>(k)] : -1.0f, ti = k < m ? wi_[static_cast<size_t>(k)] : 0.0f;
            re[k] = er + orr * tr - oi * ti;
            im[k] = ei + orr * ti + oi * tr;
        }
    }

    // x[0..N-1] from the spectrum re/im[0..N/2] of a real signal, scaled by 1 / N like Fft::inverse
    void inverse(const float* re, const float* im, float* x) {
        const int m = half_;
        for (int k = 0; k < m; ++k) {
            const float ar = re[k], ai = im[k];
            const float br = re[m - k], bi = -im[m - k];  // conj(X[M-k])
            const float er = 0.5f * (ar + br), ei = 0.5f * (ai + bi);
            const float dr = 0.5f * (ar - br), di = 0.5f * (ai - bi);
            const float tr = wr_[static_cast<size_t>(k)], ti = -wi_[static_cast<size_t>(k)];  // e^(+j 2 pi k / N)
            const float orr = dr * tr - di * ti, oi = dr * ti + di * tr;
            zr_[static_cast<size_t>(k)] = er - oi;  // E + j O
            zi_[static_cast<size_t>(k)] = ei + orr;
        }
        fft_.inverse(zr_.data(), zi_.data());  // scaled by 2 / N
        for (int n = 0; n < m; ++n) {
            x[2 * n] = zr_[static_cast<size_t>(n)];
            x[2 * n + 1] = zi_[static_cast<size_t>(n)];
        }
    }

private:
    int half_;
    Fft fft_;
    std::vector<float> wr_, wi_, zr_, zi_;
};

// One FFT per size for the whole program: its twiddles (double precision sines, emulated in software on the ESP32-P4) are
// computed once
const Fft& fftOf(int size) {
    static const Fft small(kFftSize);
    static const Fft large(kConvertFft);
    return size == kFftSize ? small : large;
}

float stepSize(int call) { return std::max(kStepFirst * std::pow(kStepDecay, static_cast<float>(call - 1)), kStepLast); }

// Leaky smoothing of a work table from the top bin down, then from the bottom up; values never go below zero
void smooth(Table& x, float c) {
    float a = x[kBins - 1];
    for (int i = kBins - 2; i >= 1; --i) {
        a = std::max(x[static_cast<size_t>(i)] + c * (a - x[static_cast<size_t>(i)]), 0.0f);
        x[static_cast<size_t>(i)] = a;
    }
    a = x[1];
    for (int i = 2; i < kBins; ++i) {
        a = std::max(x[static_cast<size_t>(i)] + c * (a - x[static_cast<size_t>(i)]), 0.0f);
        x[static_cast<size_t>(i)] = a;
    }
}

// Cosine and sine of the minimum phase of a magnitude table (512-point cepstrum; bin 0 takes bin 1, bin 256 takes bin 255)
void minimumPhase(const Fft& fft, const Table& work, float* cosOut, float* sinOut) {
    std::vector<float> re(kFftSize), im(kFftSize, 0.0f);
    auto logAt = [&](int k) { return std::log(std::max(work[static_cast<size_t>(k)], kTableStep)); };
    re[0] = logAt(1);
    re[kBins] = logAt(kBins - 1);
    for (int k = 1; k < kBins; ++k) {
        const float v = logAt(k);
        re[static_cast<size_t>(k)] = v;
        re[static_cast<size_t>(kFftSize - k)] = v;
    }
    fft.inverse(re.data(), im.data());
    for (int k = 1; k < kBins; ++k) re[static_cast<size_t>(k)] *= 2.0f;
    for (int k = kBins + 1; k < kFftSize; ++k) re[static_cast<size_t>(k)] = 0.0f;
    std::fill(im.begin(), im.end(), 0.0f);
    fft.forward(re.data(), im.data());
    const float pi = static_cast<float>(kPi);
    for (int k = 0; k < kBins; ++k) {
        float phase = std::fmod(im[static_cast<size_t>(k)] + pi, 2.0f * pi);
        if (phase < 0.0f) phase += 2.0f * pi;
        phase = (phase - pi) * kPhaseScale;
        cosOut[k] = std::cos(phase);
        sinOut[k] = std::sin(phase);
    }
}

// Taps of a work table played with the given phase: inverse transform, optional removal of the constant that zeroes the
// last tap (`offset`, latched on the first call when `latch` is set), cut to `length` with a fade
void synthesize(RealFft& fft, const Table& work, const float* cosP, const float* sinP, int length, bool dcFree, bool latch,
                float& offset, float* re, float* im) {
    float sr[kBins + 1], si[kBins + 1];
    sr[0] = work[0];
    si[0] = 0.0f;
    for (int k = 1; k < kBins; ++k) {
        const float m = work[static_cast<size_t>(k)];
        sr[k] = m * cosP[k];
        si[k] = m * sinP[k];
    }
    sr[kBins] = work[kBins - 1] * cosP[kBins - 1];
    si[kBins] = 0.0f;
    fft.inverse(sr, si, re);
    (void)im;
    if (latch) offset = re[kFftSize - 1];
    const float shift = dcFree ? offset : 0.0f;
    for (int n = 0; n < length - kFade; ++n) re[n] -= shift;
    for (int n = length - kFade; n < length; ++n) {
        const float fade = 0.5f * (1.0f + std::cos(static_cast<float>(kPi) * static_cast<float>(n - (length - kFade)) / kFade));
        re[n] = (re[n] - shift) * fade;
    }
    for (int n = length; n < kFftSize; ++n) re[n] = 0.0f;
}

struct Complex {
    float re, im;
};

Complex mul(Complex a, Complex b) { return {a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re}; }

Complex div(Complex a, Complex b) {
    const float d = b.re * b.re + b.im * b.im;
    return {(a.re * b.re + a.im * b.im) / d, (a.im * b.re - a.re * b.im) / d};
}

// Response at `hz` of the Butterworth low-pass (bilinear, at `sampleRate`) that band-limits a converted filter
Complex bandLimit(double hz, double sampleRate) {
    const double w = 2.0 * kPi * hz / sampleRate;
    const Complex z{static_cast<float>(std::cos(w)), static_cast<float>(-std::sin(w))};
    const Complex up{1.0f + z.re, z.im}, down{1.0f - z.re, -z.im};
    const Complex up2 = mul(up, up), down2 = mul(down, down), cross = mul(up, down);
    const float k = static_cast<float>(std::tan(kPi * kBandLimitHz / sampleRate));
    Complex g{1.0f, 0.0f};
    for (int i = 0; i < kBandLimitOrder / 2; ++i) {
        const float damping = 2.0f * static_cast<float>(std::sin((2 * i + 1) * kPi / (2 * kBandLimitOrder)));  // 1 / Q
        const Complex num{k * k * up2.re, k * k * up2.im};
        const Complex den{down2.re + k * damping * cross.re + num.re, down2.im + k * damping * cross.im + num.im};
        g = mul(g, div(num, den));
    }
    return g;
}

// The bins of the rate conversion below the old Nyquist frequency at one device rate: the unit step of each frequency at the
// table rate and the band limit there. Computed once per rate (double precision trigonometry, slow on the ESP32-P4)
struct ConvertGrid {
    uint32_t sampleRate = 0;
    std::vector<Complex> z, band;
};

const ConvertGrid& convertGrid(uint32_t sampleRate) {
    static std::mutex mutex;
    static std::vector<std::unique_ptr<ConvertGrid>> grids;
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& g : grids) {
        if (g->sampleRate == sampleRate) return *g;
    }
    auto g = std::make_unique<ConvertGrid>();
    g->sampleRate = sampleRate;
    for (int k = 0; k < kConvertFft / 2; ++k) {
        const double hz = static_cast<double>(k) * sampleRate / kConvertFft;
        if (hz >= kTableRate / 2.0) break;
        const double w = 2.0 * kPi * hz / kTableRate;
        g->z.push_back({static_cast<float>(std::cos(w)), static_cast<float>(-std::sin(w))});
        g->band.push_back(bandLimit(hz, sampleRate));
    }
    grids.push_back(std::move(g));
    return *grids.back();
}

}  // namespace

Table shapeCab(const Table& cab, float highShift, float lowShift, float character) {
    const float step = std::pow(2.0f, 1.0f - 2.0f * highShift);  // one octave each way, the level follows the square root of the stretch
    const float level = std::sqrt(step);
    auto at = [&](int j) { return j >= 0 && j < kBins ? cab[static_cast<size_t>(j)] : kOutside; };
    Table x{};
    for (int k = 0; k < kBins; ++k) {
        const float pos = step * (static_cast<float>(k) - 8.0f * (lowShift - 0.5f));  // Low Shift: up to 4 bins each way
        const float base = std::floor(pos);
        const int i = static_cast<int>(base);
        x[static_cast<size_t>(k)] = level * (at(i) + (pos - base) * (at(i + 1) - at(i)));
    }
    for (size_t k = 1; k < 6; ++k) x[k] = std::max(x[k + 1] / 8.0f, x[k]);  // the low end never drops faster than 18 dB per bin
    if (character == 0.5f) return x;

    // Character: smoothing whose width grows with the frequency; below neutral it replaces the table, above it is subtracted
    const Table shaped = x;
    const float width = 64.0f * std::pow(1.0f - std::fabs(character - 0.5f), 4.0f);
    auto coef = [&](int n) { return std::min(width / static_cast<float>(n + 1), 1.0f); };
    float a = x[1];
    for (int k = 2; k < kBins; ++k) {
        a += coef(k - 2) * (x[static_cast<size_t>(k)] - a);
        x[static_cast<size_t>(k)] = a;
    }
    a = x[kBins - 1];
    for (int k = kBins - 2; k >= 1; --k) {
        a += coef(k + 1) * (x[static_cast<size_t>(k)] - a);
        x[static_cast<size_t>(k)] = a;
    }
    if (character > 0.5f) {
        for (size_t k = 1; k < kBins; ++k) x[k] = std::max(2.0f * shaped[k] - x[k], 0.0f);
    }
    return x;
}

std::vector<float> designFir(const Table& target, int length, int firstCall) {
    const Fft& fft = fftOf(kFftSize);
    RealFft real(kFftSize);
    std::vector<float> re(kFftSize), im(kFftSize), taps(kFftSize);
    float sr[kBins + 1], si[kBins + 1];
    float cosP[kBins], sinP[kBins];

    const bool dcFree = target[0] <= 2.0f * kTableStep;  // a table without DC gets a filter without DC
    Table work = target;
    smooth(work, stepSize(firstCall) / 128.0f);
    minimumPhase(fft, work, cosP, sinP);
    float offset = 0.0f;
    synthesize(real, work, cosP, sinP, length, dcFree, true, offset, re.data(), im.data());
    taps = re;

    for (int call = firstCall + kCallStride; call < kCalls; call += kCallStride) {
        const float mu = stepSize(call);
        real.forward(re.data(), sr, si);
        for (size_t k = 0; k < kBins; ++k) {
            const float magnitude = std::sqrt(sr[k] * sr[k] + si[k] * si[k]);
            work[k] = std::max(work[k] + mu * (target[k] - magnitude), 0.0f);
        }
        smooth(work, mu / 128.0f);
        synthesize(real, work, cosP, sinP, length, dcFree, false, offset, re.data(), im.data());
        taps = re;
    }
    return taps;
}

std::vector<float> convertTaps(const std::vector<float>& taps, int length, uint32_t sampleRate) {
    length = std::min(length, static_cast<int>(taps.size()));
    if (sampleRate == kTableRate) return std::vector<float>(taps.begin(), taps.begin() + length);

    // Spectrum on the grid of the new rate: the response of the taps below the old Nyquist frequency, band-limited by a
    // minimum-phase low-pass so that the cut at 22.05 kHz leaves no pre-ringing, and nothing above
    const Fft& fft = fftOf(kConvertFft);
    const ConvertGrid& grid = convertGrid(sampleRate);
    std::vector<float> re(kConvertFft, 0.0f), im(kConvertFft, 0.0f);
    for (int k = 0; k < static_cast<int>(grid.z.size()); ++k) {
        const Complex z = grid.z[static_cast<size_t>(k)];
        Complex h{0.0f, 0.0f};
        for (int n = length - 1; n >= 0; --n) {
            h = mul(h, z);
            h.re += taps[static_cast<size_t>(n)];
        }
        h = mul(h, grid.band[static_cast<size_t>(k)]);
        re[static_cast<size_t>(k)] = h.re;
        im[static_cast<size_t>(k)] = h.im;
        if (k > 0) {
            re[static_cast<size_t>(kConvertFft - k)] = h.re;
            im[static_cast<size_t>(kConvertFft - k)] = -h.im;
        }
    }
    fft.inverse(re.data(), im.data());
    const int stretched = static_cast<int>(std::ceil(static_cast<double>(length) * sampleRate / kTableRate)) + kConvertExtra;
    const int outLength = std::min(stretched, kConvertFft / 2);
    return std::vector<float>(re.begin(), re.begin() + outLength);
}

}  // namespace jamzero::guitar::firamp
