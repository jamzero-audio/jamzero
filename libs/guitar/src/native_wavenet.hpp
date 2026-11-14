#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace audionode::guitar {

// Largest kernel (taps) the engine supports in a layer or in the head
constexpr int kWaveNetMaxKernel = 32;

// Shape and weights of a validated A2-style WaveNet (Neural Amp Modeler): one layer array of dilated causal convolutions
// followed by a causal head convolution
struct WaveNetSpec {
    uint32_t channels = 0;
    std::vector<int> kernelSizes;  // one per layer
    std::vector<int> dilations;    // one per layer
    int headKernel = 16;
    float leakySlope = 0.01f;
    // NAM stream order: rechannel [C]; per layer conv [C out][C in][K], conv bias [C], mixin [C], 1x1 [C out][C in], 1x1 bias [C];
    // head conv [C in][K], head bias, head scale
    std::vector<float> weights;
};

// Number of weights a spec must carry (the loader checks the stream against it)
inline size_t waveNetWeightCount(const WaveNetSpec& s) {
    const size_t c = s.channels;
    size_t n = c;
    for (const int k : s.kernelSizes) n += static_cast<size_t>(k) * c * c + c + c + c * c + c;
    return n + c * static_cast<size_t>(s.headKernel) + 1 + 1;
}

// Largest magnitudes seen per layer while a calibration signal runs: the input of the layer, its pre-activation and the head sum
struct WaveNetRanges {
    std::vector<float> maxX, maxZ;
    float maxHead = 0.0f;
};

// A2 WaveNet inference for C channels (the model input, the condition and the output are single-channel):
//   x = rechannel(in); for each layer: a = leaky(conv(x) + mixin * in + bias); head += a; x += 1x1(a) + bias
//   out = headScale * (headConv(head) + headBias)
// Processing is block-wise and layer-major: every layer runs over a whole chunk of samples before the next one, so a layer's
// weights are loaded once per chunk and the tap loops are long. Each convolution reads its history from a ring buffer with a
// mirrored tail, so a window of consecutive columns is always contiguous. All storage is allocated at construction.
template <int C, int Tile = 8>
class NativeWaveNet {
public:
    static constexpr uint32_t kChunk = 64;  // samples per internal block (also the mirrored tail length of every ring)
    static constexpr uint32_t kTile = Tile;  // samples per register tile in the convolution kernel

    explicit NativeWaveNet(const WaveNetSpec& spec) {
        const size_t layerCount = spec.kernelSizes.size();
        layers_.resize(layerCount);
        const float* w = spec.weights.data();
        for (int c = 0; c < C; ++c) rechannel_[c] = *w++;

        size_t ringFloats = 0;
        for (size_t li = 0; li < layerCount; ++li) {
            Layer& L = layers_[li];
            L.kernel = spec.kernelSizes[li];
            L.dilation = spec.dilations[li];
            L.lookback = (L.kernel - 1) * L.dilation;
            L.ring.size = L.lookback + static_cast<int>(kChunk);
            L.ring.offset = ringFloats;
            ringFloats += static_cast<size_t>(L.ring.size + kChunk) * C;

            L.convOffset = weights_.size();
            weights_.resize(weights_.size() + static_cast<size_t>(L.kernel) * C * C);
            // File order is [out][in][tap]; stored per tap as [out][in]
            for (int i = 0; i < C; ++i) {
                for (int j = 0; j < C; ++j) {
                    for (int k = 0; k < L.kernel; ++k) weights_[L.convOffset + (static_cast<size_t>(k) * C + i) * C + j] = *w++;
                }
            }
            L.biasOffset = weights_.size();
            weights_.resize(weights_.size() + 3 * C + C * C);
            float* extra = weights_.data() + L.biasOffset;  // bias[C], mixin[C], 1x1 bias[C], 1x1 [C][C]
            for (int i = 0; i < C; ++i) extra[i] = *w++;
            for (int i = 0; i < C; ++i) extra[C + i] = *w++;
            for (int i = 0; i < C * C; ++i) extra[3 * C + i] = *w++;
            for (int i = 0; i < C; ++i) extra[2 * C + i] = *w++;
        }

        headKernel_ = spec.headKernel;
        head_.size = headKernel_ - 1 + static_cast<int>(kChunk);
        head_.offset = ringFloats;
        ringFloats += static_cast<size_t>(head_.size + kChunk) * C;
        headWeights_.resize(static_cast<size_t>(headKernel_) * C);
        // File order is [in][tap]; stored per tap as [in]
        for (int j = 0; j < C; ++j) {
            for (int k = 0; k < headKernel_; ++k) headWeights_[static_cast<size_t>(k) * C + j] = *w++;
        }
        const float headBias = *w++;
        const float headScale = *w++;
        // The output scale is folded into the head
        for (float& v : headWeights_) v *= headScale;
        headBias_ = headBias * headScale;

        slope_ = spec.leakySlope;
        rings_.assign(ringFloats, 0.0f);
        act_.assign(static_cast<size_t>(kChunk) * C, 0.0f);
        headSum_.assign(static_cast<size_t>(kChunk) * C, 0.0f);
        cond_.assign(kChunk, 0.0f);

        // Silence drives every history to a constant: run it once, keep one column per ring, and reset() replays that state
        steady_.assign((layerCount + 1) * C, 0.0f);
        int rf = headKernel_;
        for (const Layer& L : layers_) rf += L.lookback;
        std::vector<float> zeros(kChunk, 0.0f), sink(kChunk, 0.0f);
        for (int done = 0; done < rf + static_cast<int>(kChunk); done += static_cast<int>(kChunk)) {
            processChunk(zeros.data(), sink.data(), kChunk);
        }
        for (size_t li = 0; li < layerCount; ++li) captureSteady(layers_[li].ring, steady_.data() + li * C);
        captureSteady(head_, steady_.data() + layerCount * C);
        reset();
    }

    // Restores the state reached after a long silence
    void reset() noexcept {
        for (size_t li = 0; li < layers_.size(); ++li) fillRing(layers_[li].ring, steady_.data() + li * C);
        fillRing(head_, steady_.data() + layers_.size() * C);
    }

    void process(const float* in, float* out, uint32_t n) noexcept {
        for (uint32_t pos = 0; pos < n; pos += kChunk) processChunk(in + pos, out + pos, std::min(kChunk, n - pos));
    }

    // Runs a calibration signal and records the activation ranges (load time only; the audio path never calls it)
    void measureRanges(const float* in, uint32_t n, WaveNetRanges& r) {
        r.maxX.assign(layers_.size(), 0.0f);
        r.maxZ.assign(layers_.size(), 0.0f);
        r.maxHead = 0.0f;
        std::vector<float> sink(kChunk);
        ranges_ = &r;
        for (uint32_t pos = 0; pos < n; pos += kChunk) processChunk(in + pos, sink.data(), std::min(kChunk, n - pos));
        ranges_ = nullptr;
    }

    // Bytes of history and scratch memory held by one instance
    uint64_t stateBytes() const noexcept { return rings_.size() * sizeof(float); }
    uint64_t scratchBytes() const noexcept { return (act_.size() + headSum_.size() + cond_.size()) * sizeof(float); }

private:
    struct Ring {
        int size = 0;       // logical columns
        int pos = 0;        // next column to write
        size_t offset = 0;  // first float inside rings_; storage holds size + kChunk columns (mirrored tail)
    };
    struct Layer {
        int kernel = 0;
        int dilation = 0;
        int lookback = 0;
        size_t convOffset = 0;
        size_t biasOffset = 0;
        Ring ring;
    };

    float* ringData(const Ring& r) noexcept { return rings_.data() + r.offset; }

    // Appends m columns (C floats each) and keeps the mirrored tail equal to the first kChunk columns
    void writeRing(Ring& r, const float* src, int m) noexcept {
        float* base = ringData(r);
        const int first = std::min(m, r.size - r.pos);
        std::memcpy(base + static_cast<size_t>(r.pos) * C, src, static_cast<size_t>(first) * C * sizeof(float));
        mirror(base, r.size, r.pos, first);
        if (first < m) {
            std::memcpy(base, src + static_cast<size_t>(first) * C, static_cast<size_t>(m - first) * C * sizeof(float));
            mirror(base, r.size, 0, m - first);
        }
        r.pos += m;
        if (r.pos >= r.size) r.pos -= r.size;
    }

    // Copies the part of columns [from, from + count) that lies inside the first kChunk columns to the tail
    static void mirror(float* base, int size, int from, int count) noexcept {
        const int end = std::min(from + count, static_cast<int>(kChunk));
        if (from < end) {
            std::memcpy(base + static_cast<size_t>(size + from) * C, base + static_cast<size_t>(from) * C,
                        static_cast<size_t>(end - from) * C * sizeof(float));
        }
    }

    // Pointers to the first column of each tap's window for the m samples just written (tap k looks (taps-1-k)*dilation back)
    void tapWindows(const Ring& r, int m, int taps, int dilation, const float** out) noexcept {
        const float* base = ringData(r);
        const int start = r.pos - m;
        for (int k = 0; k < taps; ++k) {
            int s = start - (taps - 1 - k) * dilation;
            while (s < 0) s += r.size;
            out[k] = base + static_cast<size_t>(s) * C;
        }
    }

    void captureSteady(const Ring& r, float* dst) noexcept {
        const int last = r.pos == 0 ? r.size - 1 : r.pos - 1;
        std::memcpy(dst, ringData(r) + static_cast<size_t>(last) * C, C * sizeof(float));
    }

    void fillRing(Ring& r, const float* column) noexcept {
        float* base = ringData(r);
        const size_t columns = static_cast<size_t>(r.size) + kChunk;
        for (size_t c = 0; c < columns; ++c) std::memcpy(base + c * C, column, C * sizeof(float));
        r.pos = 0;
    }

    void processChunk(const float* in, float* out, uint32_t m) noexcept {
        float* const act = act_.data();
        float* const headSum = headSum_.data();
        float* const cond = cond_.data();
        for (uint32_t f = 0; f < m; ++f) {
            const float x = in[f];
            cond[f] = x;
            for (int c = 0; c < C; ++c) act[f * C + c] = rechannel_[c] * x;
        }
        std::memset(headSum, 0, static_cast<size_t>(m) * C * sizeof(float));

        for (size_t li = 0; li < layers_.size(); ++li) runLayer(layers_[li], li, m);
        if (ranges_) {
            for (uint32_t i = 0; i < m * C; ++i) ranges_->maxHead = std::max(ranges_->maxHead, std::fabs(headSum[i]));
        }

        writeRing(head_, headSum, static_cast<int>(m));
        const float* win[kWaveNetMaxKernel];
        tapWindows(head_, static_cast<int>(m), headKernel_, 1, win);
        for (uint32_t f = 0; f < m; ++f) {
            float y = headBias_;
            for (int k = 0; k < headKernel_; ++k) {
                const float* h = win[k] + static_cast<size_t>(f) * C;
                const float* wk = headWeights_.data() + static_cast<size_t>(k) * C;
                for (int j = 0; j < C; ++j) y += wk[j] * h[j];
            }
            out[f] = y;
        }
    }

    void runLayer(Layer& L, size_t li, uint32_t m) noexcept {
        if (ranges_) {
            for (uint32_t i = 0; i < m * C; ++i) ranges_->maxX[li] = std::max(ranges_->maxX[li], std::fabs(act_[i]));
        }
        writeRing(L.ring, act_.data(), static_cast<int>(m));
        const float* win[kWaveNetMaxKernel];
        tapWindows(L.ring, static_cast<int>(m), L.kernel, L.dilation, win);
        float* act = act_.data();
        float* headSum = headSum_.data();
        const float* cond = cond_.data();
        uint32_t f = 0;
        // Windows, activations and conditions advance with the tile, so the kernel addresses them with constant offsets
        float zMax = 0.0f;
        float* const zOut = ranges_ ? &zMax : nullptr;
        for (; f + kTile <= m; f += kTile) {
            if (zOut) layerTile<kTile, true>(L, win, cond, act, headSum, zOut);
            else layerTile<kTile, false>(L, win, cond, act, headSum, nullptr);
            for (int k = 0; k < L.kernel; ++k) win[k] += kTile * C;
            cond += kTile;
            act += kTile * C;
            headSum += kTile * C;
        }
        for (; f < m; ++f) {
            if (zOut) layerTile<1, true>(L, win, cond, act, headSum, zOut);
            else layerTile<1, false>(L, win, cond, act, headSum, nullptr);
            for (int k = 0; k < L.kernel; ++k) win[k] += C;
            cond += 1;
            act += C;
            headSum += C;
        }
        if (ranges_) ranges_->maxZ[li] = std::max(ranges_->maxZ[li], zMax);
    }

    // One layer over T consecutive samples. The T x C pre-activations stay in registers across all taps, so each weight is
    // loaded once per T samples and each history value once per tap, and the T x C independent chains hide the FMA latency.
    template <int T, bool Measure>
    void layerTile(const Layer& L, const float* const* win, const float* __restrict cond, float* __restrict act,
                   float* __restrict headSum, float* zMax) noexcept {
        const float* __restrict conv = weights_.data() + L.convOffset;
        const float* __restrict bias = weights_.data() + L.biasOffset;
        const float* __restrict mixin = bias + C;
        const float* __restrict bias1x1 = bias + 2 * C;
        const float* __restrict w1x1 = bias + 3 * C;

        float z[T][C];
        for (int t = 0; t < T; ++t) {
            const float x = cond[t];
            for (int i = 0; i < C; ++i) z[t][i] = bias[i] + mixin[i] * x;
        }
        for (int k = 0; k < L.kernel; ++k) {
            const float* __restrict h = win[k];
            const float* __restrict wk = conv + static_cast<size_t>(k) * C * C;
            for (int i = 0; i < C; ++i) {
                for (int j = 0; j < C; ++j) {
                    const float w = wk[i * C + j];
                    for (int t = 0; t < T; ++t) z[t][i] += w * h[t * C + j];
                }
            }
        }

        if constexpr (Measure) {
            for (int t = 0; t < T; ++t) {
                for (int i = 0; i < C; ++i) *zMax = std::max(*zMax, std::fabs(z[t][i]));
            }
        }
        for (int t = 0; t < T; ++t) {
            for (int i = 0; i < C; ++i) {
                z[t][i] = std::fmax(z[t][i], slope_ * z[t][i]);
                headSum[t * C + i] += z[t][i];
            }
        }
        for (int t = 0; t < T; ++t) {
            for (int i = 0; i < C; ++i) {
                float r = bias1x1[i];
                for (int j = 0; j < C; ++j) r += w1x1[i * C + j] * z[t][j];
                act[t * C + i] += r;
            }
        }
    }

    std::vector<Layer> layers_;
    Ring head_;
    int headKernel_ = 16;
    float rechannel_[C] = {};
    float slope_ = 0.01f;
    float headBias_ = 0.0f;
    std::vector<float> weights_;
    std::vector<float> headWeights_;
    std::vector<float> rings_;
    std::vector<float> steady_;
    std::vector<float> act_;
    std::vector<float> headSum_;
    std::vector<float> cond_;
    WaveNetRanges* ranges_ = nullptr;  // set only while a calibration signal runs
};

}  // namespace audionode::guitar
