#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "design_cache.hpp"
#include "jamzero/fast_memory.hpp"
#include "native_wavenet.hpp"
#include "wavenet_int16_kernel.hpp"

namespace jamzero::guitar {

// Shift right with rounding to nearest (ties up); a negative shift multiplies
inline int64_t shiftRound(int64_t v, int s) noexcept {
    if (s > 0) return (v + (int64_t{1} << (s - 1))) >> s;
    return v * (int64_t{1} << (-s));
}

// A2 WaveNet in 16-bit integers, written the way the ESP32-P4 vector unit computes it: every sample is a row of 8 int16 lanes
// (channels beyond C stay zero), int16 weights and activations, wide accumulators, and every rescaling is a power-of-two
// shift, so a SIMD kernel can reproduce this arithmetic bit for bit. Scales come from calibration ranges measured on the
// float engine; each weight tensor absorbs the ratio between its neighbours' scales. Same network and block structure as
// NativeWaveNet. The head sum of the layer activations is accumulated in 16 bits (saturating).
// Planar (the default up to 4 channels): the layer histories, the residual stream and the head sums are kept per channel over
// time instead of per sample over channels, so a SIMD kernel fills its 8 lanes with 8 samples; outputs are identical.
template <int C, bool Planar = (C <= 4)>
class NativeWaveNetInt16 {
public:
    static constexpr uint32_t kChunk = 64;  // samples per internal block (also the mirrored tail length of every ring)
    static constexpr int kLanes = kWaveNetLanes;  // int16 lanes per row (one 128-bit vector)
    static_assert(C >= 1 && C <= kLanes, "a row holds at most 8 channels");

    NativeWaveNetInt16(const WaveNetSpec& spec, const WaveNetRanges& ranges) {
        const size_t layerCount = spec.kernelSizes.size();
        layers_.resize(layerCount);
        headKernel_ = spec.headKernel;
        slope_ = {static_cast<int16_t>(std::lround(static_cast<double>(spec.leakySlope) * 16384.0)), 14};
        buildPlan(spec, ranges);

        rings_.assign(ringElements_ + kLanes, 0);
        const size_t blockElements = Planar ? static_cast<size_t>(C) * kActStride : static_cast<size_t>(kChunk) * kLanes;
        act_.assign(blockElements + kLanes, 0);
        headAcc_.assign(blockElements + kLanes, 0);
        if constexpr (Planar) headRows_.assign(static_cast<size_t>(kChunk) * kLanes, 0);
        cond_.assign(kChunk + kLanes, 0);

        // Silence drives every history to a constant: run it once, keep one column per ring, and reset() replays that state
        steady_.assign((layerCount + 1) * kLanes, 0);
        int rf = headKernel_;
        for (const Layer& L : layers_) rf += L.lookback;
        std::vector<float> zeros(kChunk, 0.0f), sink(kChunk, 0.0f);
        for (int done = 0; done < rf + static_cast<int>(kChunk); done += static_cast<int>(kChunk)) {
            processChunk(zeros.data(), sink.data(), kChunk);
        }
        for (size_t li = 0; li < layerCount; ++li) captureLayerSteady(layers_[li].ring, steady_.data() + li * kLanes);
        captureSteady(head_, steady_.data() + layerCount * kLanes);
        reset();
        saturations_ = 0;

        // The shortest histories move to fast memory first: they are read as much as the long ones and take less of it
        for (size_t i = 0; i <= layerCount; ++i) moveOrder_.push_back(static_cast<uint8_t>(i));
        std::sort(moveOrder_.begin(), moveOrder_.end(), [this](uint8_t a, uint8_t b) { return ring(a).elements < ring(b).elements; });
    }

    // Restores the state reached after a long silence
    void reset() noexcept {
        for (size_t li = 0; li < layers_.size(); ++li) fillLayerRing(layers_[li].ring, steady_.data() + li * kLanes);
        fillRing(head_, steady_.data() + layers_.size() * kLanes);
    }

    void process(const float* in, float* out, uint32_t n) noexcept {
        useFastMemory();
        for (uint32_t pos = 0; pos < n; pos += kChunk) processChunk(in + pos, out + pos, std::min(kChunk, n - pos));
    }

    // Bytes of history and scratch memory held by one instance
    uint64_t stateBytes() const noexcept { return rings_.size() * sizeof(int16_t); }
    uint64_t scratchBytes() const noexcept { return (act_.size() + headAcc_.size() + headRows_.size() + cond_.size()) * 2; }

    // Times a value had to be clamped to the 16-bit range since construction (a calibration that is too tight shows up here)
    uint64_t saturations() const noexcept { return saturations_; }

private:
    struct Ring {
        int size = 0;       // logical rows
        int pos = 0;        // next row to write
        size_t offset = 0;  // first element inside rings_; storage holds size + kChunk rows (mirrored tail)
        size_t elements = 0;      // int16 of that storage
        int16_t* fast = nullptr;  // the storage once it moved to fast memory
        int plane = 0;      // planar layer rings: int16 per channel plane (size + mirrored tail + read margin, 8-aligned)
    };
    static constexpr int kActStride = static_cast<int>(kChunk) + kLanes;  // planar act and head: int16 per channel plane
    static constexpr int kPlanarTail = static_cast<int>(kChunk) + kLanes;  // planar rings mirror this many samples
    struct Layer {
        int kernel = 0, dilation = 0, lookback = 0;
        Ring ring;
        AlignedI16 conv;                            // [tap][input channel][8 outputs]
        AlignedI16 vec;                             // constant vectors, see WaveNetVector
        int shConv = 0;    // conv accumulator -> pre-activation
        int shW1 = 0;      // 1x1 accumulator -> next layer's residual scale
        MulShift res;      // residual stream rescale to the next layer's scale
        MulShift head;     // activation -> head sum grid
        int16_t* v(int index) noexcept { return vec.data() + static_cast<size_t>(index) * kLanes; }
    };

    static int ceilLog2(double v) noexcept { return static_cast<int>(std::ceil(std::log2(v))); }

    int16_t sat16(int64_t v) noexcept {
        if (v > 32767) { ++saturations_; return 32767; }
        if (v < -32768) { ++saturations_; return -32768; }
        return static_cast<int16_t>(v);
    }

    int16_t mulShift(int16_t a, MulShift m) noexcept { return sat16((static_cast<int32_t>(a) * m.f) >> m.sar); }

    // An accumulator offset written as c1 * c2 with c1 a power of two, the way the vector unit adds it (one multiply-accumulate)
    static void splitOffset(double v, int16_t& c1, int16_t& c2) noexcept {
        int p = 0;
        while (p < 14 && std::fabs(v) / std::ldexp(1.0, p) > 32767.0) ++p;
        c1 = static_cast<int16_t>(1 << p);
        c2 = static_cast<int16_t>(std::max(-32767.0, std::min(32767.0, std::nearbyint(v / std::ldexp(1.0, p)))));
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
        
        // Residual-stream and pre-activation scales: power-of-two ladders over the per-layer requirements
        std::vector<double> needX(n), needZ(n);
        for (size_t li = 0; li < n; ++li) {
            needX[li] = std::max(static_cast<double>(ranges.maxX[li]) * kHeadroom, 1e-6) / kQ;
            needZ[li] = std::max(static_cast<double>(ranges.maxZ[li]) * kHeadroom, 1e-6) / kQ;
        }
        const double sx0 = ladderBase(needX);
        const double sz0 = ladderBase(needZ);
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
            shRech_ = std::max(0, -ceilLog2(m * kIn / (kQ * sx[0])));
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
            if constexpr (Planar) {
                // A group of 8 samples may run past the last one, and an unaligned vector load reads one vector further
                L.ring.size += kLanes;
                L.ring.plane = (L.ring.size + kPlanarTail + 2 * kLanes + kLanes - 1) / kLanes * kLanes;
                ringElements += static_cast<size_t>(L.ring.plane) * C;
            } else {
                ringElements += static_cast<size_t>(L.ring.size + kChunk) * kLanes;
            }
            L.ring.elements = ringElements - L.ring.offset;

            const size_t convCount = static_cast<size_t>(L.kernel) * C * C;
            const float* convW = w;
            const float* biasW = convW + convCount;
            const float* mixW = biasW + C;
            const float* w1W = mixW + C;
            const float* b1W = w1W + C * C;
            w = b1W + C;

            // conv: accumulator (scale swc * sx) -> pre-activation (scale sz) by a right shift
            const double maxConv = maxAbs(convW, convCount);
            L.shConv = std::max(0, -ceilLog2(maxConv * sx[li] / (kQ * sz[li])));
            const double swc = sz[li] * std::ldexp(1.0, -L.shConv) / sx[li];
            const int stride = waveNetConvStride(C);
            L.conv.assign((static_cast<size_t>(L.kernel) * stride + 1) * kLanes, 0);
            L.vec.assign(static_cast<size_t>(waveNetVectorCount(C)) * kLanes, 0);
            // File order is [out][in][tap]; stored per tap and input channel as a vector over the outputs
            for (int i = 0; i < C; ++i) {
                for (int j = 0; j < C; ++j) {
                    for (int k = 0; k < L.kernel; ++k) {
                        L.conv[(static_cast<size_t>(k) * stride + j) * kLanes + i] = quantize(convW[(static_cast<size_t>(i) * C + j) * L.kernel + k], swc);
                    }
                }
            }

            // mixin: one more multiply-accumulate on the quantized input, with the weight written directly in accumulator units
            // (the whole contribution is a few LSBs of the pre-activation, so a 16-bit weight is plenty)
            for (int i = 0; i < C; ++i) L.v(kVecMix)[i] = quantize(mixW[i], swc * sx[li] / kIn);

            // The vector unit truncates: the conv offset carries the rounding half-LSB and the bias
            const double convHalf = L.shConv > 0 ? std::ldexp(1.0, L.shConv - 1) : 0.0;
            for (int i = 0; i < C; ++i) {
                const double biasAcc = static_cast<double>(biasW[i]) / (swc * sx[li]);
                splitOffset(biasAcc + convHalf, L.v(kVecConvC1)[i], L.v(kVecConvC2)[i]);
            }
            // lanes beyond C keep a zero offset so they stay zero
            L.head = mulShiftFor(0);  // set below once the head grid is known
            if (li + 1 < n) {
                // 1x1 accumulator (scale sw1 * sz) -> the next layer's residual scale by a right shift
                const double maxW1 = maxAbs(w1W, static_cast<size_t>(C) * C);
                L.shW1 = std::max(0, -ceilLog2(maxW1 * sz[li] / (kQ * sx[li + 1])));
                L.res = mulShiftFor(dx[li + 1] - dx[li]);
                for (int o = 0; o < kLanes; ++o) L.v(waveNetVecResF(C))[o] = L.res.f;
                const double sw1 = sx[li + 1] * std::ldexp(1.0, -L.shW1) / sz[li];
                const double w1Half = L.shW1 > 0 ? std::ldexp(1.0, L.shW1 - 1) : 0.0;
                for (int i = 0; i < C; ++i) {
                    for (int j = 0; j < C; ++j) L.v(kVecW1 + j)[i] = quantize(w1W[i * C + j], sw1);
                    // rounding half-LSB, the bias, and the half-LSB the truncated residual rescale loses
                    splitOffset(static_cast<double>(b1W[i]) / (sw1 * sz[li]) + w1Half * (1.0 + (dx[li + 1] > dx[li] ? 1.0 : 0.0)), L.v(waveNetVecW1C1(C))[i], L.v(waveNetVecW1C2(C))[i]);
                }
            }
        }

        // head: the sum of activations is kept on a grid that fits its measured range
        shHead_ = ceilLog2(std::max(static_cast<double>(ranges.maxHead) * kHeadroom, 1e-6) / (kQ * sz0));
        const double shh = sz0 * std::ldexp(1.0, shHead_);
        for (size_t li = 0; li < n; ++li) {
            Layer& L = layers_[li];
            L.head = mulShiftFor(shHead_ - kz[li]);
            for (int o = 0; o < kLanes; ++o) {
                L.v(kVecHeadF)[o] = L.head.f;
                L.v(kVecSlope)[o] = slope_.f;
            }
        }
        head_.size = headKernel_ - 1 + static_cast<int>(kChunk);
        head_.offset = ringElements;
        head_.elements = static_cast<size_t>(head_.size + kChunk) * kLanes;
        ringElements += head_.elements;
        ringElements_ = ringElements;

        const size_t headCount = static_cast<size_t>(headKernel_) * C;
        const float* headW = w;
        const double swh = maxAbs(headW, headCount) / kQ;
        headQ_.assign(static_cast<size_t>(headKernel_) * kLanes, 0);
        // File order is [in][tap]; stored per tap as a vector over the inputs
        for (int j = 0; j < C; ++j) {
            for (int k = 0; k < headKernel_; ++k) headQ_[static_cast<size_t>(k) * kLanes + j] = quantize(headW[static_cast<size_t>(j) * headKernel_ + k], swh);
        }
        const double headBias = headW[headCount];
        const double headScale = headW[headCount + 1];
        outScale_ = swh * shh * headScale;
        outBias_ = headBias * headScale;
        // Each right-shifting head term truncates and so loses half an LSB on average; the output offset takes it back
        int truncating = 0;
        for (const Layer& L : layers_) truncating += (L.head.sar == 14 && L.head.f < 16384) ? 1 : 0;
        double sumQ = 0.0;
        for (const int16_t q : headQ_) sumQ += q;
        outBias_ += 0.5 * truncating * sumQ * outScale_;
        inputScale_ = static_cast<float>(1.0 / kIn);
        outScaleF_ = static_cast<float>(outScale_);
        outBiasF_ = static_cast<float>(outBias_);
    }

    int16_t* ringData(const Ring& r) noexcept { return r.fast != nullptr ? r.fast : rings_.data() + r.offset; }

    // The history of a layer, or of the head after the last one
    Ring& ring(size_t index) noexcept { return index < layers_.size() ? layers_[index].ring : head_; }

    // Audio thread, once per call: takes the platform's fast memory over (if it has one) and moves one history into it, so
    // no block pays for the whole copy. A model that lost it to another one restarts from silence in its own memory.
    void useFastMemory() noexcept {
        FastMemory& memory = fastMemory();
        if (memory.data == nullptr) return;
        if (memory.owner != this) {
            if (fastBytes_ > 0) {
                for (size_t i = 0; i <= layers_.size(); ++i) ring(i).fast = nullptr;
                reset();
            }
            memory.owner = this;
            moved_ = 0;
            fastBytes_ = 0;
        }
        if (moved_ >= moveOrder_.size()) return;
        Ring& r = ring(moveOrder_[moved_]);
        const size_t bytes = r.elements * sizeof(int16_t);  // whole vectors: the next one stays aligned
        if (fastBytes_ + bytes > memory.bytes) {
            moved_ = moveOrder_.size();  // the others are longer still
            return;
        }
        auto* to = reinterpret_cast<int16_t*>(static_cast<uint8_t*>(memory.data) + fastBytes_);
        std::memcpy(to, ringData(r), bytes);
        r.fast = to;
        fastBytes_ += bytes;
        ++moved_;
    }

    // Appends m rows and keeps the mirrored tail equal to the first kChunk rows
    void writeRing(Ring& r, const int16_t* src, int m) noexcept {
        int16_t* base = ringData(r);
        const int first = std::min(m, r.size - r.pos);
        std::memcpy(base + static_cast<size_t>(r.pos) * kLanes, src, static_cast<size_t>(first) * kLanes * sizeof(int16_t));
        mirror(base, r.size, r.pos, first);
        if (first < m) {
            std::memcpy(base, src + static_cast<size_t>(first) * kLanes, static_cast<size_t>(m - first) * kLanes * sizeof(int16_t));
            mirror(base, r.size, 0, m - first);
        }
        r.pos += m;
        if (r.pos >= r.size) r.pos -= r.size;
    }

    static void mirror(int16_t* base, int size, int from, int count) noexcept {
        const int end = std::min(from + count, static_cast<int>(kChunk));
        if (from < end) {
            std::memcpy(base + static_cast<size_t>(size + from) * kLanes, base + static_cast<size_t>(from) * kLanes,
                        static_cast<size_t>(end - from) * kLanes * sizeof(int16_t));
        }
    }

    // Pointers to the first row of each tap's window for the m samples just written (tap k looks (taps-1-k)*dilation back)
    void tapWindows(const Ring& r, int m, int taps, int dilation, const int16_t** out) noexcept {
        const int16_t* base = ringData(r);
        const int start = r.pos - m;
        for (int k = 0; k < taps; ++k) {
            int s = start - (taps - 1 - k) * dilation;
            while (s < 0) s += r.size;
            out[k] = base + static_cast<size_t>(s) * kLanes;
        }
    }

    void captureLayerSteady(const Ring& r, int16_t* dst) noexcept {
        if constexpr (Planar) {
            const int last = r.pos == 0 ? r.size - 1 : r.pos - 1;
            for (int c = 0; c < kLanes; ++c) dst[c] = c < C ? ringData(r)[static_cast<size_t>(c) * r.plane + last] : 0;
        } else {
            captureSteady(r, dst);
        }
    }

    void fillLayerRing(Ring& r, const int16_t* row) noexcept {
        if constexpr (Planar) {
            for (int c = 0; c < C; ++c) std::fill_n(ringData(r) + static_cast<size_t>(c) * r.plane, r.plane, row[c]);
            r.pos = 0;
        } else {
            fillRing(r, row);
        }
    }

    void captureSteady(const Ring& r, int16_t* dst) noexcept {
        const int last = r.pos == 0 ? r.size - 1 : r.pos - 1;
        std::memcpy(dst, ringData(r) + static_cast<size_t>(last) * kLanes, kLanes * sizeof(int16_t));
    }

    void fillRing(Ring& r, const int16_t* row) noexcept {
        int16_t* base = ringData(r);
        const size_t rows = static_cast<size_t>(r.size) + kChunk;
        for (size_t c = 0; c < rows; ++c) std::memcpy(base + c * kLanes, row, kLanes * sizeof(int16_t));
        r.pos = 0;
    }

    // Planar ring of a layer: appends m samples of every channel plane of src (kActStride apart), keeps each mirrored tail
    void writePlanar(Ring& r, const int16_t* src, int m) noexcept {
        int16_t* base = ringData(r);
        const int first = std::min(m, r.size - r.pos);
        for (int c = 0; c < C; ++c) {
            int16_t* plane = base + static_cast<size_t>(c) * r.plane;
            const int16_t* from = src + static_cast<size_t>(c) * kActStride;
            std::memcpy(plane + r.pos, from, static_cast<size_t>(first) * sizeof(int16_t));
            mirrorPlanar(plane, r.size, r.pos, first);
            if (first < m) {
                std::memcpy(plane, from + first, static_cast<size_t>(m - first) * sizeof(int16_t));
                mirrorPlanar(plane, r.size, 0, m - first);
            }
        }
        r.pos += m;
        if (r.pos >= r.size) r.pos -= r.size;
    }

    static void mirrorPlanar(int16_t* plane, int size, int from, int count) noexcept {
        const int end = std::min(from + count, kPlanarTail);
        if (from < end) std::memcpy(plane + size + from, plane + from, static_cast<size_t>(end - from) * sizeof(int16_t));
    }

    void tapWindowsPlanar(const Ring& r, int m, int taps, int dilation, const int16_t** out) noexcept {
        const int16_t* base = ringData(r);
        const int start = r.pos - m;
        for (int k = 0; k < taps; ++k) {
            int s = start - (taps - 1 - k) * dilation;
            while (s < 0) s += r.size;
            out[k] = base + s;
        }
    }

    void processChunk(const float* in, float* out, uint32_t m) noexcept {
        int16_t* const act = act_.data();
        int16_t* const head = headAcc_.data();
        int16_t* const cond = cond_.data();
        for (uint32_t f = 0; f < m; ++f) {
            // Single-precision, 32-bit integer path: the P4 has no double FPU and 64-bit math is several instructions per op
            float scaled = in[f] * inputScale_;
            scaled = scaled > 32767.0f ? 32767.0f : (scaled >= -32768.0f ? scaled : (scaled != scaled ? 0.0f : -32768.0f));
            const int32_t inq = static_cast<int32_t>(scaled + (scaled >= 0.0f ? 0.5f : -0.5f));  // rounds half away from zero
            cond[f] = static_cast<int16_t>(inq);
            if constexpr (Planar) {
                for (int c = 0; c < C; ++c) {
                    const int32_t v = (static_cast<int32_t>(rechQ_[c]) * inq) >> shRech_;
                    act[c * kActStride + f] = static_cast<int16_t>(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
                    head[c * kActStride + f] = 0;
                }
            } else {
                int16_t* row = act + f * kLanes;
                for (int c = 0; c < C; ++c) {
                    const int32_t v = (static_cast<int32_t>(rechQ_[c]) * inq) >> shRech_;
                    row[c] = static_cast<int16_t>(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
                }
                for (int c = C; c < kLanes; ++c) row[c] = 0;
                std::memset(head + f * kLanes, 0, kLanes * sizeof(int16_t));
            }
        }

        for (Layer& L : layers_) runLayer(L, m, &L == &layers_.back());

        // Head: the sum of activations goes through a 16-bit ring, then a causal convolution with kHeadKernel taps
        if constexpr (Planar) {
            int16_t* rows = headRows_.data();
            for (uint32_t f = 0; f < m; ++f) {
                for (int c = 0; c < C; ++c) rows[f * kLanes + c] = head[c * kActStride + f];
            }
            writeRing(head_, rows, static_cast<int>(m));
        } else {
            writeRing(head_, head, static_cast<int>(m));
        }
        const int16_t* win[kWaveNetMaxKernel];
        tapWindows(head_, static_cast<int>(m), headKernel_, 1, win);
        int64_t sums[kChunk];
        WaveNetInt16Head hk;
        hk.taps = headKernel_;
        hk.samples = m;
        hk.windows = win;
        hk.weights = headQ_.data();
        hk.sums = sums;
        headFn_(hk);
        for (uint32_t f = 0; f < m; ++f) {
            // 64-bit to float without the soft-float helper: split into a signed high part and a 20-bit low part
            const int64_t v = sums[f];
            const float vf = static_cast<float>(static_cast<int32_t>(v >> 20)) * 1048576.0f + static_cast<float>(static_cast<uint32_t>(v) & 0xFFFFFu);
            out[f] = vf * outScaleF_ + outBiasF_;
        }
    }

    // One layer over m samples, by the portable or the platform's kernel
    void runLayer(Layer& L, uint32_t m, bool last) noexcept {
        if constexpr (Planar) {
            writePlanar(L.ring, act_.data(), static_cast<int>(m));
            const int16_t* win[kWaveNetMaxKernel];
            tapWindowsPlanar(L.ring, static_cast<int>(m), L.kernel, L.dilation, win);
            WaveNetInt16PlanarLayer args;
            args.channels = C;
            args.taps = L.kernel;
            args.shConv = L.shConv;
            args.shW1 = L.shW1;
            args.samples = m;
            args.last = last;
            args.slopeSar = slope_.sar;
            args.headSar = L.head.sar;
            args.resSar = L.res.sar;
            args.windows = win;
            args.planeStride = L.ring.plane;
            args.conv = L.conv.data();
            args.vectors = L.vec.data();
            args.cond = cond_.data();
            args.act = act_.data();
            args.head = headAcc_.data();
            args.actStride = kActStride;
            planar_(args, &saturations_);
            return;
        }
        writeRing(L.ring, act_.data(), static_cast<int>(m));
        const int16_t* win[kWaveNetMaxKernel];
        tapWindows(L.ring, static_cast<int>(m), L.kernel, L.dilation, win);
        WaveNetInt16Layer args;
        args.channels = C;
        args.taps = L.kernel;
        args.shConv = L.shConv;
        args.shW1 = L.shW1;
        args.samples = m;
        args.last = last;
        args.slopeSar = slope_.sar;
        args.headSar = L.head.sar;
        args.resSar = L.res.sar;
        args.windows = win;
        args.conv = L.conv.data();
        args.vectors = L.vec.data();
        args.cond = cond_.data();
        args.act = act_.data();
        args.head = headAcc_.data();
        kernel_(args, &saturations_);
    }

    std::vector<Layer> layers_;
    Ring head_;
    int headKernel_ = 16;
    int shRech_ = 0, shHead_ = 0;
    MulShift slope_{164, 14};
    int16_t rechQ_[C] = {};
    AlignedI16 headQ_;  // [tap][8 inputs]
    double outScale_ = 1.0, outBias_ = 0.0;
    float inputScale_ = 32767.0f, outScaleF_ = 1.0f, outBiasF_ = 0.0f;
    size_t ringElements_ = 0;
    AlignedI16 rings_, act_, headAcc_, headRows_, cond_;
    std::vector<int16_t> steady_;
    std::vector<uint8_t> moveOrder_;  // histories, shortest first
    size_t moved_ = 0;                // of them, those in fast memory
    size_t fastBytes_ = 0;
    WaveNetInt16LayerFn kernel_ = waveNetInt16Kernel(C);
    WaveNetInt16PlanarFn planar_ = waveNetInt16Planar(C);
    WaveNetInt16HeadFn headFn_ = waveNetInt16HeadKernel();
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

// Ranges of the network's activations on the calibration signal, from the float engine (load time only); kept in the
// calibration cache, so the same network loaded again (another preset, the same preset chosen again) is not run again
template <int C>
WaveNetRanges calibrateWaveNet(const WaveNetSpec& spec, uint32_t sampleRate) {
    ContentKey key;
    key.value(C).value(sampleRate).value(spec.channels).value(spec.headKernel).value(spec.leakySlope);
    key.add(spec.kernelSizes).add(spec.dilations).add(spec.weights);
    return waveNetCalibrationCache().get(key, [&] {
        NativeWaveNet<C> net(spec);
        const std::vector<float> signal = makeWaveNetCalibrationSignal(sampleRate);
        WaveNetRanges ranges;
        net.measureRanges(signal.data(), static_cast<uint32_t>(signal.size()), ranges);
        return ranges;
    });
}

}  // namespace jamzero::guitar
