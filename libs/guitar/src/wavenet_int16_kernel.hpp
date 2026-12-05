#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <new>
#include <vector>

namespace jamzero::guitar {

// Allocator giving vectors 16-byte alignment, as the 128-bit vector loads of the ESP32-P4 need
template <typename T>
struct Aligned16 {
    using value_type = T;
    Aligned16() noexcept = default;
    template <typename U>
    Aligned16(const Aligned16<U>&) noexcept {}
    T* allocate(size_t n) { return static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t(16))); }
    void deallocate(T* p, size_t) noexcept { ::operator delete(p, std::align_val_t(16)); }
    template <typename U>
    struct rebind {
        using other = Aligned16<U>;
    };
    bool operator==(const Aligned16&) const noexcept { return true; }
    bool operator!=(const Aligned16&) const noexcept { return false; }
};

using AlignedI16 = std::vector<int16_t, Aligned16<int16_t>>;

// A right shift (negative: left shift) written as the vector multiplier computes it: (a * f) >> sar with f a power of two
struct MulShift {
    int16_t f = 1;
    int sar = 0;
};

inline MulShift mulShiftFor(int rightShift) noexcept {
    if (rightShift >= 0) return {static_cast<int16_t>(1 << (14 - std::min(rightShift, 14))), 14};
    return {static_cast<int16_t>(1 << std::min(-rightShift, 14)), 0};
}

constexpr int kWaveNetLanes = 8;  // int16 lanes of a row (one 128-bit vector)

// Per-layer constant vectors (8 int16 each), in the order a SIMD kernel consumes them; the 1x1 part depends on the channel count
enum WaveNetVector : int {
    kVecMix = 0,     // input mixin weights, in accumulator units
    kVecConvC1,      // conv accumulator offset (rounding + bias) = c1 * c2
    kVecConvC2,
    kVecSlope,       // leaky slope multiplier, broadcast
    kVecHeadF,       // head term multiplier, broadcast
    kVecW1           // then one vector per input channel (1x1 weights over the outputs), then W1C1, W1C2, ResF
};
inline int waveNetVecW1C1(int channels) noexcept { return kVecW1 + channels; }       // 1x1 accumulator offset (rounding + bias + residual truncation) = c1 * c2
inline int waveNetVecW1C2(int channels) noexcept { return kVecW1 + channels + 1; }
inline int waveNetVecResF(int channels) noexcept { return kVecW1 + channels + 2; }   // residual rescale multiplier, broadcast
inline int waveNetVectorCount(int channels) noexcept { return kVecW1 + channels + 3; }
// Vectors per tap in the conv weights
inline int waveNetConvStride(int channels) noexcept { return channels; }

// One layer over a block of samples. Rows are 8 int16 lanes (channels beyond `channels` are zero) and 16-byte aligned.
// Per sample and lane: z = sat16(acc >> shConv) with acc = c1*c2 + mix*cond + sum over taps and channels of conv * input;
// a = max(z, 0) + (min(z, 0) * slope) >> slopeSar; head = sat16(head + (a * headF) >> headSar);
// x = sat16((x * resF) >> resSar + sat16((c1*c2 + sum of w1 * a) >> shW1)) unless this is the last layer. Shifts truncate.
struct WaveNetInt16Layer {
    int channels = 0;
    int taps = 0;
    int shConv = 0;
    int shW1 = 0;
    uint32_t samples = 0;
    bool last = false;
    int slopeSar = 14, headSar = 0, resSar = 0;
    const int16_t* const* windows = nullptr;  // per tap: row of sample 0 (row f of the tap is windows[k] + 8 * f)
    const int16_t* conv = nullptr;            // [tap][waveNetConvStride(channels)] vectors over the outputs (one spare vector at the end)
    const int16_t* vectors = nullptr;         // see WaveNetVector
    const int16_t* cond = nullptr;            // one int16 per sample
    int16_t* act = nullptr;                   // residual stream rows, updated in place
    int16_t* head = nullptr;                  // head sum rows, updated in place
};

// Counts int16 clamps (portable kernel only); may be null
using WaveNetInt16LayerFn = void (*)(const WaveNetInt16Layer& layer, uint64_t* saturations);

inline int16_t waveNetSat16(int64_t v, uint64_t* counter) noexcept {
    if (v > 32767) {
        if (counter) ++*counter;
        return 32767;
    }
    if (v < -32768) {
        if (counter) ++*counter;
        return -32768;
    }
    return static_cast<int16_t>(v);
}

// Reference kernel: plain C++, defines the arithmetic that SIMD kernels must reproduce bit for bit
inline void waveNetInt16LayerPortable(const WaveNetInt16Layer& L, uint64_t* sat) {
    constexpr int kLanes = kWaveNetLanes;
    const int16_t* v = L.vectors;
    const int16_t* mix = v + kVecMix * kLanes;
    const int16_t* convC1 = v + kVecConvC1 * kLanes;
    const int16_t* convC2 = v + kVecConvC2 * kLanes;
    const int16_t* w1C1 = v + waveNetVecW1C1(L.channels) * kLanes;
    const int16_t* w1C2 = v + waveNetVecW1C2(L.channels) * kLanes;
    const int16_t slope = v[kVecSlope * kLanes];
    const int16_t headF = v[kVecHeadF * kLanes];
    const int16_t resF = v[waveNetVecResF(L.channels) * kLanes];
    const int stride = waveNetConvStride(L.channels);
    for (uint32_t f = 0; f < L.samples; ++f) {
        int64_t acc[kLanes];
        for (int o = 0; o < kLanes; ++o) acc[o] = static_cast<int64_t>(convC1[o]) * convC2[o] + static_cast<int64_t>(mix[o]) * L.cond[f];
        for (int k = 0; k < L.taps; ++k) {
            const int16_t* h = L.windows[k] + static_cast<size_t>(f) * kLanes;
            for (int j = 0; j < L.channels; ++j) {
                const int16_t* wv = L.conv + (static_cast<size_t>(k) * stride + j) * kLanes;
                for (int o = 0; o < kLanes; ++o) acc[o] += static_cast<int64_t>(wv[o]) * h[j];
            }
        }
        int16_t a[kLanes];
        int16_t* headRow = L.head + static_cast<size_t>(f) * kLanes;
        for (int o = 0; o < kLanes; ++o) {
            const int16_t z = waveNetSat16(acc[o] >> L.shConv, sat);
            const int16_t neg = waveNetSat16((static_cast<int32_t>(std::min<int16_t>(z, 0)) * slope) >> L.slopeSar, sat);
            a[o] = static_cast<int16_t>(std::max<int16_t>(z, 0) + neg);
            headRow[o] = waveNetSat16(static_cast<int32_t>(headRow[o]) + waveNetSat16((static_cast<int32_t>(a[o]) * headF) >> L.headSar, sat), sat);
        }
        if (L.last) continue;  // the last residual output is not used
        int64_t acc1[kLanes];
        for (int o = 0; o < kLanes; ++o) acc1[o] = static_cast<int64_t>(w1C1[o]) * w1C2[o];
        for (int j = 0; j < L.channels; ++j) {
            const int16_t* wv = v + (kVecW1 + j) * kLanes;
            for (int o = 0; o < kLanes; ++o) acc1[o] += static_cast<int64_t>(wv[o]) * a[j];
        }
        int16_t* x = L.act + static_cast<size_t>(f) * kLanes;
        for (int o = 0; o < kLanes; ++o) {
            const int16_t y = waveNetSat16(acc1[o] >> L.shW1, sat);
            const int16_t xs = waveNetSat16((static_cast<int32_t>(x[o]) * resF) >> L.resSar, sat);
            x[o] = waveNetSat16(static_cast<int32_t>(xs) + y, sat);
        }
    }
}

// Kernel used for a channel count: the one registered by the platform (SIMD) or the portable one
inline WaveNetInt16LayerFn& waveNetInt16KernelSlot(int channels) {
    static WaveNetInt16LayerFn slots[kWaveNetLanes + 1] = {};
    return slots[channels];
}

inline void registerWaveNetInt16Kernel(int channels, WaveNetInt16LayerFn fn) { waveNetInt16KernelSlot(channels) = fn; }

inline WaveNetInt16LayerFn waveNetInt16Kernel(int channels) {
    WaveNetInt16LayerFn fn = waveNetInt16KernelSlot(channels);
    return fn ? fn : &waveNetInt16LayerPortable;
}

// One layer over a block of samples, vectorised over time: each channel is a plane of consecutive samples, so a vector holds 8
// samples of one channel (for small channel counts, where rows of 8 channels would leave most lanes zero). Same arithmetic
// per sample and channel as WaveNetInt16Layer, same weight and vector layouts. Planes are 16-byte aligned; a kernel may compute
// up to 7 samples past `samples` (into padding) and read up to 16 samples past the end of a window.
struct WaveNetInt16PlanarLayer {
    int channels = 0;
    int taps = 0;
    int shConv = 0;
    int shW1 = 0;
    uint32_t samples = 0;
    bool last = false;
    int slopeSar = 14, headSar = 0, resSar = 0;
    const int16_t* const* windows = nullptr;  // per tap: channel 0, sample 0 (channel j is planeStride further)
    int planeStride = 0;                      // int16 between two channel planes of a ring
    const int16_t* conv = nullptr;            // as WaveNetInt16Layer
    const int16_t* vectors = nullptr;         // as WaveNetInt16Layer
    const int16_t* cond = nullptr;            // one int16 per sample
    int16_t* act = nullptr;                   // residual stream planes, updated in place
    int16_t* head = nullptr;                  // head sum planes, updated in place
    int actStride = 0;                        // int16 between two planes of act and head
};

using WaveNetInt16PlanarFn = void (*)(const WaveNetInt16PlanarLayer& layer, uint64_t* saturations);

// Reference planar kernel: plain C++, bit for bit the arithmetic of waveNetInt16LayerPortable on channels below C
inline void waveNetInt16PlanarPortable(const WaveNetInt16PlanarLayer& L, uint64_t* sat) {
    constexpr int kLanes = kWaveNetLanes;
    const int C = L.channels;
    const int16_t* v = L.vectors;
    const int16_t slope = v[kVecSlope * kLanes];
    const int16_t headF = v[kVecHeadF * kLanes];
    const int16_t resF = v[waveNetVecResF(C) * kLanes];
    const int stride = waveNetConvStride(C);
    for (uint32_t f = 0; f < L.samples; ++f) {
        int16_t a[kLanes];
        for (int o = 0; o < C; ++o) {
            int64_t acc = static_cast<int64_t>(v[kVecConvC1 * kLanes + o]) * v[kVecConvC2 * kLanes + o] +
                          static_cast<int64_t>(v[kVecMix * kLanes + o]) * L.cond[f];
            for (int k = 0; k < L.taps; ++k) {
                for (int j = 0; j < C; ++j) {
                    acc += static_cast<int64_t>(L.conv[(static_cast<size_t>(k) * stride + j) * kLanes + o]) *
                           L.windows[k][static_cast<size_t>(j) * L.planeStride + f];
                }
            }
            const int16_t z = waveNetSat16(acc >> L.shConv, sat);
            const int16_t neg = waveNetSat16((static_cast<int32_t>(std::min<int16_t>(z, 0)) * slope) >> L.slopeSar, sat);
            a[o] = static_cast<int16_t>(std::max<int16_t>(z, 0) + neg);
            int16_t& h = L.head[static_cast<size_t>(o) * L.actStride + f];
            h = waveNetSat16(static_cast<int32_t>(h) + waveNetSat16((static_cast<int32_t>(a[o]) * headF) >> L.headSar, sat), sat);
        }
        if (L.last) continue;
        for (int o = 0; o < C; ++o) {
            int64_t acc1 = static_cast<int64_t>(v[waveNetVecW1C1(C) * kLanes + o]) * v[waveNetVecW1C2(C) * kLanes + o];
            for (int j = 0; j < C; ++j) acc1 += static_cast<int64_t>(v[(kVecW1 + j) * kLanes + o]) * a[j];
            int16_t& x = L.act[static_cast<size_t>(o) * L.actStride + f];
            const int16_t y = waveNetSat16(acc1 >> L.shW1, sat);
            const int16_t xs = waveNetSat16((static_cast<int32_t>(x) * resF) >> L.resSar, sat);
            x = waveNetSat16(static_cast<int32_t>(xs) + y, sat);
        }
    }
}

inline WaveNetInt16PlanarFn& waveNetInt16PlanarSlot(int channels) {
    static WaveNetInt16PlanarFn slots[kWaveNetLanes + 1] = {};
    return slots[channels];
}

inline void registerWaveNetInt16Planar(int channels, WaveNetInt16PlanarFn fn) { waveNetInt16PlanarSlot(channels) = fn; }

inline WaveNetInt16PlanarFn waveNetInt16Planar(int channels) {
    WaveNetInt16PlanarFn fn = waveNetInt16PlanarSlot(channels);
    return fn ? fn : &waveNetInt16PlanarPortable;
}

// Head convolution over m samples: per sample, the dot product of every tap's 8-lane row with the head weight rows
struct WaveNetInt16Head {
    int taps = 0;
    uint32_t samples = 0;
    const int16_t* const* windows = nullptr;  // taps pointers to the first row of each tap's window
    const int16_t* weights = nullptr;         // taps rows of 8 lanes
    int64_t* sums = nullptr;                  // one exact sum per sample (the PIE accumulator is 40 bits wide)
};

using WaveNetInt16HeadFn = void (*)(const WaveNetInt16Head& head);

// Reference head kernel: plain C++
inline void waveNetInt16HeadPortable(const WaveNetInt16Head& H) {
    for (uint32_t f = 0; f < H.samples; ++f) {
        int64_t acc = 0;
        for (int k = 0; k < H.taps; ++k) {
            const int16_t* h = H.windows[k] + static_cast<size_t>(f) * kWaveNetLanes;
            const int16_t* wk = H.weights + static_cast<size_t>(k) * kWaveNetLanes;
            for (int j = 0; j < kWaveNetLanes; ++j) acc += static_cast<int32_t>(wk[j]) * h[j];
        }
        H.sums[f] = acc;
    }
}

inline WaveNetInt16HeadFn& waveNetInt16HeadSlot() {
    static WaveNetInt16HeadFn slot = nullptr;
    return slot;
}

inline void registerWaveNetInt16Head(WaveNetInt16HeadFn fn) { waveNetInt16HeadSlot() = fn; }

inline WaveNetInt16HeadFn waveNetInt16HeadKernel() {
    WaveNetInt16HeadFn fn = waveNetInt16HeadSlot();
    return fn ? fn : &waveNetInt16HeadPortable;
}

}  // namespace jamzero::guitar
