#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "native_wavenet.hpp"

namespace audionode::guitar {

// Shift right with rounding to nearest (ties up); a negative shift multiplies
inline int64_t shiftRound(int64_t v, int s) noexcept {
    if (s > 0) return (v + (int64_t{1} << (s - 1))) >> s;
    return v * (int64_t{1} << (-s));
}

// A2 WaveNet in 16-bit integers: int16 weights and activations, 64-bit accumulators (the P4 SIMD accumulators are 40 bit and the
// bound on a sum is far below that), every rescaling is a power-of-two shift. The scales come from calibration ranges measured on
// the float engine, and each weight tensor absorbs the ratio between its neighbours' scales (weights tolerate it, see quant-study),
// so activations lose at most one bit to the power-of-two grid. Same network and block structure as NativeWaveNet.
template <int C>
class NativeWaveNetInt16 {
public:
    static constexpr uint32_t kChunk = 64;  // samples per internal block (also the mirrored tail length of every ring)

    NativeWaveNetInt16(const WaveNetSpec& spec, const WaveNetRanges& ranges) {
        const size_t layerCount = spec.kernelSizes.size();
        layers_.resize(layerCount);
        headKernel_ = spec.headKernel;
        slopeQ15_ = static_cast<int32_t>(std::lround(static_cast<double>(spec.leakySlope) * 32768.0));
        buildPlan(spec, ranges);

        rings_.assign(ringElements_, 0);
        act_.assign(static_cast<size_t>(kChunk) * C, 0);
        headSum_.assign(static_cast<size_t>(kChunk) * C, 0);
        cond_.assign(kChunk, 0);

        // Silence drives every history to a constant: run it once, keep one column per ring, and reset() replays that state
        steady_.assign((layerCount + 1) * C, 0);
        int rf = headKernel_;
        for (const Layer& L : layers_) rf += L.lookback;
        std::vector<float> zeros(kChunk, 0.0f), sink(kChunk, 0.0f);
        for (int done = 0; done < rf + static_cast<int>(kChunk); done += static_cast<int>(kChunk)) {
            processChunk(zeros.data(), sink.data(), kChunk);
        }
        for (size_t li = 0; li < layerCount; ++li) captureSteady(layers_[li].ring, steady_.data() + li * C);
        captureSteady(head_, steady_.data() + layerCount * C);
        reset();
        saturations_ = 0;
    }

    // Restores the state reached after a long silence
    void reset() noexcept {
        for (size_t li = 0; li < layers_.size(); ++li) fillRing(layers_[li].ring, steady_.data() + li * C);
        fillRing(head_, steady_.data() + layers_.size() * C);
    }

    void process(const float* in, float* out, uint32_t n) noexcept {
        for (uint32_t pos = 0; pos < n; pos += kChunk) processChunk(in + pos, out + pos, std::min(kChunk, n - pos));
    }

    // Bytes of history and scratch memory held by one instance
    uint64_t stateBytes() const noexcept { return rings_.size() * sizeof(int16_t); }
    uint64_t scratchBytes() const noexcept { return act_.size() * 2 + headSum_.size() * 4 + cond_.size() * 4; }

    // Times a value had to be clamped to the 16-bit range since construction (a calibration that is too tight shows up here)
    uint64_t saturations() const noexcept { return saturations_; }

private:
    struct Ring {
        int size = 0;       // logical columns
        int pos = 0;        // next column to write
        size_t offset = 0;  // first element inside rings_; storage holds size + kChunk columns (mirrored tail)
    };
    struct Layer {
        int kernel = 0, dilation = 0, lookback = 0;
        Ring ring;
        std::vector<int16_t> conv;  // [tap][out][in]
        int16_t mixin[C] = {}, w1[C * C] = {};
        int64_t biasAcc[C] = {}, b1Acc[C] = {};
        int shConv = 0;   // acc -> pre-activation
        int shMix = 0;    // mixin product -> acc units (negative: multiply)
        int shRes = 0;    // residual stream rescale to the next layer's scale
        int shW1 = 0;     // 1x1 accumulator -> next layer's residual scale
        int shHead = 0;   // activation -> head sum (left shift)
    };

    static int ceilLog2(double v) noexcept { return static_cast<int>(std::ceil(std::log2(v))); }

    int16_t sat16(int64_t v) noexcept {
        if (v > 32767) { ++saturations_; return 32767; }
        if (v < -32767) { ++saturations_; return -32767; }
        return static_cast<int16_t>(v);
    }

    static int16_t quantize(double v, double scale) noexcept {
        const double q = std::nearbyint(v / scale);
        return static_cast<int16_t>(std::max(-32767.0, std::min(32767.0, q)));
    }

    // Base of a power-of-two ladder (grid_l = base * 2^k_l >= need_l) that minimises the summed relative noise power of all layers
    static double ladderBase(const std::vector<double>& need) noexcept {
        const double lowest = *std::min_element(need.begin(), need.end());
        double best = lowest, bestCost = 1e300;
        for (int step = 0; step < 32; ++step) {
            const double candidate = lowest * std::exp2(-static_cast<double>(step) / 32.0);
            double cost = 0.0;
            for (const double v : need) {
                const double grid = candidate * std::ldexp(1.0, std::max(0, ceilLog2(v / candidate)));
                cost += (grid / v) * (grid / v);
            }
            if (cost < bestCost) {
                bestCost = cost;
                best = candidate;
            }
        }
        return best;
    }

    void buildPlan(const WaveNetSpec& spec, const WaveNetRanges& ranges) {
        constexpr double kHeadroom = 1.5, kQ = 32767.0, kIn = 1.0 / 32767.0;
        const size_t n = layers_.size();
        const float* w = spec.weights.data();
        auto maxAbs = [](const float* p, size_t count) {
            double m = 0.0;
            for (size_t i = 0; i < count; ++i) m = std::max(m, static_cast<double>(std::fabs(p[i])));
            return std::max(m, 1e-12);
        };

        // Residual-stream scales: a power-of-two ladder over the finest requirement
        std::vector<double> needX(n), needZ(n);
        double sx0 = 1e30, sz0 = 1e30;
        for (size_t li = 0; li < n; ++li) {
            needX[li] = std::max(static_cast<double>(ranges.maxX[li]) * kHeadroom, 1e-6) / kQ;
            needZ[li] = std::max(static_cast<double>(ranges.maxZ[li]) * kHeadroom, 1e-6) / kQ;
        }
        sx0 = ladderBase(needX);
        sz0 = ladderBase(needZ);
        std::vector<int> dx(n), kz(n);
        std::vector<double> sx(n), sz(n);
        for (size_t li = 0; li < n; ++li) {
            dx[li] = std::max(0, ceilLog2(needX[li] / sx0));
            kz[li] = std::max(0, ceilLog2(needZ[li] / sz0));
            sx[li] = sx0 * std::ldexp(1.0, dx[li]);
            sz[li] = sz0 * std::ldexp(1.0, kz[li]);
        }

        // rechannel: x0 = (rechQ * inq) >> shRech
        {
            const double m = maxAbs(w, C);
            shRech_ = -ceilLog2(m * kIn / (kQ * sx[0]));
            const double sw = sx[0] * std::ldexp(1.0, -shRech_) / kIn;
            for (int c = 0; c < C; ++c) rechQ_[c] = quantize(w[c], sw);
            w += C;
        }

        size_t ringElements = 0;
        for (size_t li = 0; li < n; ++li) {
            Layer& L = layers_[li];
            L.kernel = spec.kernelSizes[li];
            L.dilation = spec.dilations[li];
            L.lookback = (L.kernel - 1) * L.dilation;
            L.ring.size = L.lookback + static_cast<int>(kChunk);
            L.ring.offset = ringElements;
            ringElements += static_cast<size_t>(L.ring.size + kChunk) * C;

            const size_t convCount = static_cast<size_t>(L.kernel) * C * C;
            const float* convW = w;
            const float* biasW = convW + convCount;
            const float* mixW = biasW + C;
            const float* w1W = mixW + C;
            const float* b1W = w1W + C * C;
            w = b1W + C;

            // conv: acc (scale swc * sx) -> pre-activation (scale sz) by a shift
            const double maxConv = maxAbs(convW, convCount);
            L.shConv = -ceilLog2(maxConv * sx[li] / (kQ * sz[li]));
            const double swc = sz[li] * std::ldexp(1.0, -L.shConv) / sx[li];
            L.conv.assign(convCount, 0);
            // File order is [out][in][tap]; stored per tap as [out][in]
            for (int i = 0; i < C; ++i) {
                for (int j = 0; j < C; ++j) {
                    for (int k = 0; k < L.kernel; ++k) {
                        L.conv[(static_cast<size_t>(k) * C + i) * C + j] = quantize(convW[(static_cast<size_t>(i) * C + j) * L.kernel + k], swc);
                    }
                }
            }
            for (int i = 0; i < C; ++i) L.biasAcc[i] = std::llround(static_cast<double>(biasW[i]) / (swc * sx[li]));

            // mixin: product with the quantized input lands in acc units after a shift
            const double maxMix = maxAbs(mixW, C);
            const int m = ceilLog2(maxMix * kIn / (kQ * swc * sx[li]));
            L.shMix = -m;
            const double swm = swc * sx[li] * std::ldexp(1.0, m) / kIn;
            for (int i = 0; i < C; ++i) L.mixin[i] = quantize(mixW[i], swm);

            L.shHead = kz[li];
            if (li + 1 < n) {
                // 1x1 accumulator (scale sw1 * sz) -> the next layer's residual scale by a shift
                const double maxW1 = maxAbs(w1W, static_cast<size_t>(C) * C);
                const int t = -ceilLog2(maxW1 * sz[li] / (kQ * sx[li + 1]));
                L.shW1 = t;
                L.shRes = dx[li + 1] - dx[li];
                const double sw1 = sx[li + 1] * std::ldexp(1.0, -t) / sz[li];
                for (int i = 0; i < C * C; ++i) L.w1[i] = quantize(w1W[i], sw1);
                for (int i = 0; i < C; ++i) L.b1Acc[i] = std::llround(static_cast<double>(b1W[i]) / (sw1 * sz[li]));
            }
        }

        // head: sum of activations at scale sz0, rescaled to a 16-bit ring
        shHead_ = ceilLog2(std::max(static_cast<double>(ranges.maxHead) * kHeadroom, 1e-6) / (kQ * sz0));
        const double shh = sz0 * std::ldexp(1.0, shHead_);
        head_.size = headKernel_ - 1 + static_cast<int>(kChunk);
        head_.offset = ringElements;
        ringElements += static_cast<size_t>(head_.size + kChunk) * C;
        ringElements_ = ringElements;

        const size_t headCount = static_cast<size_t>(headKernel_) * C;
        const float* headW = w;
        const double swh = maxAbs(headW, headCount) / kQ;
        headQ_.assign(headCount, 0);
        // File order is [in][tap]; stored per tap as [in]
        for (int j = 0; j < C; ++j) {
            for (int k = 0; k < headKernel_; ++k) headQ_[static_cast<size_t>(k) * C + j] = quantize(headW[static_cast<size_t>(j) * headKernel_ + k], swh);
        }
        const double headBias = headW[headCount];
        const double headScale = headW[headCount + 1];
        outScale_ = swh * shh * headScale;
        outBias_ = headBias * headScale;
        inputScale_ = static_cast<float>(1.0 / kIn);
    }

    int16_t* ringData(const Ring& r) noexcept { return rings_.data() + r.offset; }

    // Appends m columns (C values each) and keeps the mirrored tail equal to the first kChunk columns
    void writeRing(Ring& r, const int16_t* src, int m) noexcept {
        int16_t* base = ringData(r);
        const int first = std::min(m, r.size - r.pos);
        std::memcpy(base + static_cast<size_t>(r.pos) * C, src, static_cast<size_t>(first) * C * sizeof(int16_t));
        mirror(base, r.size, r.pos, first);
        if (first < m) {
            std::memcpy(base, src + static_cast<size_t>(first) * C, static_cast<size_t>(m - first) * C * sizeof(int16_t));
            mirror(base, r.size, 0, m - first);
        }
        r.pos += m;
        if (r.pos >= r.size) r.pos -= r.size;
    }

    static void mirror(int16_t* base, int size, int from, int count) noexcept {
        const int end = std::min(from + count, static_cast<int>(kChunk));
        if (from < end) {
            std::memcpy(base + static_cast<size_t>(size + from) * C, base + static_cast<size_t>(from) * C,
                        static_cast<size_t>(end - from) * C * sizeof(int16_t));
        }
    }

    // Pointers to the first column of each tap's window for the m samples just written (tap k looks (taps-1-k)*dilation back)
    void tapWindows(const Ring& r, int m, int taps, int dilation, const int16_t** out) noexcept {
        const int16_t* base = ringData(r);
        const int start = r.pos - m;
        for (int k = 0; k < taps; ++k) {
            int s = start - (taps - 1 - k) * dilation;
            while (s < 0) s += r.size;
            out[k] = base + static_cast<size_t>(s) * C;
        }
    }

    void captureSteady(const Ring& r, int16_t* dst) noexcept {
        const int last = r.pos == 0 ? r.size - 1 : r.pos - 1;
        std::memcpy(dst, ringData(r) + static_cast<size_t>(last) * C, C * sizeof(int16_t));
    }

    void fillRing(Ring& r, const int16_t* column) noexcept {
        int16_t* base = ringData(r);
        const size_t columns = static_cast<size_t>(r.size) + kChunk;
        for (size_t c = 0; c < columns; ++c) std::memcpy(base + c * C, column, C * sizeof(int16_t));
        r.pos = 0;
    }

    void processChunk(const float* in, float* out, uint32_t m) noexcept {
        int16_t* const act = act_.data();
        int32_t* const headSum = headSum_.data();
        int32_t* const cond = cond_.data();
        for (uint32_t f = 0; f < m; ++f) {
            const int16_t inq = sat16(std::llround(static_cast<double>(in[f]) * inputScale_));
            cond[f] = inq;
            for (int c = 0; c < C; ++c) act[f * C + c] = sat16(shiftRound(static_cast<int64_t>(rechQ_[c]) * inq, shRech_));
        }
        std::memset(headSum, 0, static_cast<size_t>(m) * C * sizeof(int32_t));

        for (Layer& L : layers_) runLayer(L, m);

        // Head: the sum of activations goes through a 16-bit ring, then a causal convolution with kHeadKernel taps
        int16_t* const headCols = headCols_;
        for (uint32_t f = 0; f < m; ++f) {
            for (int c = 0; c < C; ++c) headCols[f * C + c] = sat16(shiftRound(headSum[f * C + c], shHead_));
        }
        writeRing(head_, headCols, static_cast<int>(m));
        const int16_t* win[kWaveNetMaxKernel];
        tapWindows(head_, static_cast<int>(m), headKernel_, 1, win);
        for (uint32_t f = 0; f < m; ++f) {
            int64_t acc = 0;
            for (int k = 0; k < headKernel_; ++k) {
                const int16_t* h = win[k] + static_cast<size_t>(f) * C;
                const int16_t* wk = headQ_.data() + static_cast<size_t>(k) * C;
                for (int j = 0; j < C; ++j) acc += static_cast<int64_t>(wk[j]) * h[j];
            }
            out[f] = static_cast<float>(static_cast<double>(acc) * outScale_ + outBias_);
        }
    }

    void runLayer(Layer& L, uint32_t m) noexcept {
        writeRing(L.ring, act_.data(), static_cast<int>(m));
        const int16_t* win[kWaveNetMaxKernel];
        tapWindows(L.ring, static_cast<int>(m), L.kernel, L.dilation, win);
        int16_t* act = act_.data();
        int32_t* headSum = headSum_.data();
        const int32_t* cond = cond_.data();
        const bool hasNext = &L != &layers_.back();
        for (uint32_t f = 0; f < m; ++f) {
            int64_t acc[C];
            for (int i = 0; i < C; ++i) acc[i] = L.biasAcc[i] + shiftRound(static_cast<int64_t>(L.mixin[i]) * cond[f], L.shMix);
            for (int k = 0; k < L.kernel; ++k) {
                const int16_t* h = win[k] + static_cast<size_t>(f) * C;
                const int16_t* wk = L.conv.data() + static_cast<size_t>(k) * C * C;
                for (int i = 0; i < C; ++i) {
                    int64_t s = 0;
                    for (int j = 0; j < C; ++j) s += static_cast<int64_t>(wk[i * C + j]) * h[j];
                    acc[i] += s;
                }
            }
            int32_t a[C];
            for (int i = 0; i < C; ++i) {
                const int32_t z = sat16(shiftRound(acc[i], L.shConv));
                a[i] = z >= 0 ? z : static_cast<int32_t>((static_cast<int64_t>(z) * slopeQ15_ + 16384) >> 15);
                headSum[f * C + i] += a[i] * (1 << L.shHead);
            }
            if (!hasNext) continue;  // the last residual output is not used
            for (int i = 0; i < C; ++i) {
                int64_t acc1 = L.b1Acc[i];
                for (int j = 0; j < C; ++j) acc1 += static_cast<int64_t>(L.w1[i * C + j]) * a[j];
                act[f * C + i] = sat16(shiftRound(act[f * C + i], L.shRes) + shiftRound(acc1, L.shW1));
            }
        }
    }

    std::vector<Layer> layers_;
    Ring head_;
    int headKernel_ = 16;
    int shRech_ = 0, shHead_ = 0;
    int32_t slopeQ15_ = 328;
    int16_t rechQ_[C] = {};
    std::vector<int16_t> headQ_;  // [tap][in]
    double outScale_ = 1.0, outBias_ = 0.0;
    float inputScale_ = 32768.0f;
    size_t ringElements_ = 0;
    std::vector<int16_t> rings_, steady_, act_;
    std::vector<int32_t> headSum_, cond_;
    int16_t headCols_[kChunk * C] = {};
    uint64_t saturations_ = 0;
};

// A deterministic signal that reaches full scale in the ways a guitar can: a sweep, a noise burst, a hard square wave and a decaying chord
inline std::vector<float> makeWaveNetCalibrationSignal(uint32_t sampleRate) {
    const double fs = static_cast<double>(sampleRate);
    std::vector<float> x;
    auto seconds = [&](double t) { return static_cast<size_t>(t * fs); };
    // Sweep 80 Hz to 8 kHz at full scale
    {
        const size_t n = seconds(0.5);
        double phase = 0.0;
        for (size_t i = 0; i < n; ++i) {
            const double f = 80.0 * std::pow(100.0, static_cast<double>(i) / static_cast<double>(n));
            phase += 2.0 * 3.14159265358979323846 * f / fs;
            x.push_back(static_cast<float>(std::sin(phase)));
        }
    }
    // Noise burst at half scale with a smooth envelope
    {
        const size_t n = seconds(0.25);
        uint32_t s = 12345u;
        for (size_t i = 0; i < n; ++i) {
            s = s * 1664525u + 1013904223u;
            const double r = static_cast<double>(s >> 8) / 8388608.0 - 1.0;
            const double env = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * static_cast<double>(i) / static_cast<double>(n));
            x.push_back(static_cast<float>(0.5 * r * env));
        }
    }
    // Hard square wave at 110 Hz: the worst drive an amp stage can see
    {
        const size_t n = seconds(0.25);
        for (size_t i = 0; i < n; ++i) x.push_back(std::fmod(static_cast<double>(i) * 110.0 / fs, 1.0) < 0.5 ? 1.0f : -1.0f);
    }
    // Decaying chord, so quiet material is covered as well
    {
        const size_t n = seconds(0.5);
        for (size_t i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) / fs;
            double v = 0.0;
            for (int h = 1; h <= 8; ++h) v += (0.9 / h) * std::sin(2.0 * 3.14159265358979323846 * 110.0 * h * t) * std::exp(-t * (3.0 + h));
            x.push_back(static_cast<float>(std::max(-1.0, std::min(1.0, v))));
        }
    }
    x.resize(x.size() + seconds(0.1), 0.0f);
    return x;
}

// Ranges of the network's activations on the calibration signal, from the float engine (load time only)
template <int C>
WaveNetRanges calibrateWaveNet(const WaveNetSpec& spec, uint32_t sampleRate) {
    NativeWaveNet<C> net(spec);
    const std::vector<float> signal = makeWaveNetCalibrationSignal(sampleRate);
    WaveNetRanges ranges;
    net.measureRanges(signal.data(), static_cast<uint32_t>(signal.size()), ranges);
    return ranges;
}

}  // namespace audionode::guitar
