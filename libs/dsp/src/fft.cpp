#include "jamzero/dsp/fft.hpp"

#include <algorithm>
#include <cstring>
#include <new>
#include <stdexcept>
#include <utility>

#include "pffft/pffft.h"

namespace jamzero::dsp {

AlignedFloats::~AlignedFloats() { pffft_aligned_free(data_); }

AlignedFloats::AlignedFloats(AlignedFloats&& other) noexcept : data_(other.data_), size_(other.size_) {
    other.data_ = nullptr;
    other.size_ = 0;
}

AlignedFloats& AlignedFloats::operator=(AlignedFloats&& other) noexcept {
    if (this != &other) {
        pffft_aligned_free(data_);
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
    }
    return *this;
}

void AlignedFloats::resize(size_t count) {
    pffft_aligned_free(data_);
    data_ = nullptr;
    size_ = 0;
    if (count == 0) return;
    data_ = static_cast<float*>(pffft_aligned_malloc(count * sizeof(float)));
    if (data_ == nullptr) throw std::bad_alloc();
    std::memset(data_, 0, count * sizeof(float));
    size_ = count;
}

bool RealFft::isValidSize(size_t size) noexcept {
    return size >= 32 && (size & (size - 1)) == 0 && pffft_is_valid_size(static_cast<int>(size), PFFFT_REAL) != 0;
}

RealFft::RealFft(size_t size) : size_(size) {
    if (!isValidSize(size)) throw std::invalid_argument("RealFft size must be a power of two >= 32");
    setup_ = pffft_new_setup(static_cast<int>(size), PFFFT_REAL);
    if (setup_ == nullptr) throw std::bad_alloc();
}

RealFft::~RealFft() { pffft_destroy_setup(setup_); }

void RealFft::forward(const float* time, float* spectrum, float* work) const noexcept {
    pffft_transform(setup_, time, spectrum, work, PFFFT_FORWARD);
}

void RealFft::inverse(const float* spectrum, float* time, float* work) const noexcept {
    pffft_transform(setup_, spectrum, time, work, PFFFT_BACKWARD);
}

void RealFft::multiplyAccumulate(const float* a, const float* b, float* acc) const noexcept {
    pffft_zconvolve_accumulate(setup_, a, b, acc, 1.0f / static_cast<float>(size_));
}

namespace {

#if defined(__riscv) && !defined(__riscv_vector)
// PFFFT's portable vectors are four floats: a spectrum is made of groups of eight, four real parts then four imaginary ones
// (the very first bin holds two real values instead: 0 Hz and half the rate). PFFFT's own loop goes through memory for every
// product; here a group is summed over the partitions in registers, eight chains side by side (the P4 waits for its FPU
// otherwise). 28% less time on the P4 (measured).
constexpr bool kOwnProduct = true;
void sumProducts(const float* a, const float* b, size_t size, size_t count, float scale, float* acc) noexcept {
    for (size_t g = 0; g < size; g += 8) {
        float r0 = 0.0f, r1 = 0.0f, r2 = 0.0f, r3 = 0.0f, i0 = 0.0f, i1 = 0.0f, i2 = 0.0f, i3 = 0.0f;
        const float *x = a + g, *y = b + g;
        for (size_t p = 0; p < count; ++p, x += size, y += size) {
            const float xr0 = x[0], xr1 = x[1], xr2 = x[2], xr3 = x[3], xi0 = x[4], xi1 = x[5], xi2 = x[6], xi3 = x[7];
            const float yr0 = y[0], yr1 = y[1], yr2 = y[2], yr3 = y[3], yi0 = y[4], yi1 = y[5], yi2 = y[6], yi3 = y[7];
            r0 += xr0 * yr0; r1 += xr1 * yr1; r2 += xr2 * yr2; r3 += xr3 * yr3;
            i0 += xr0 * yi0; i1 += xr1 * yi1; i2 += xr2 * yi2; i3 += xr3 * yi3;
            r0 -= xi0 * yi0; r1 -= xi1 * yi1; r2 -= xi2 * yi2; r3 -= xi3 * yi3;
            i0 += xi0 * yr0; i1 += xi1 * yr1; i2 += xi2 * yr2; i3 += xi3 * yr3;
        }
        if (g == 0) {
            r0 = i0 = 0.0f;
            for (size_t p = 0; p < count; ++p) {
                r0 += a[p * size] * b[p * size];
                i0 += a[p * size + 4] * b[p * size + 4];
            }
        }
        float* out = acc + g;
        out[0] += scale * r0; out[1] += scale * r1; out[2] += scale * r2; out[3] += scale * r3;
        out[4] += scale * i0; out[5] += scale * i1; out[6] += scale * i2; out[7] += scale * i3;
    }
}
#else
constexpr bool kOwnProduct = false;
void sumProducts(const float*, const float*, size_t, size_t, float, float*) noexcept {}
#endif

}  // namespace

void RealFft::multiplyAccumulateRing(const float* ring, size_t ringCount, size_t first, const float* kernel, size_t count, float* acc) const noexcept {
    while (count > 0) {
        const size_t run = std::min(count, ringCount - first);
        const float* a = ring + first * size_;
        if (kOwnProduct) {
            sumProducts(a, kernel, size_, run, 1.0f / static_cast<float>(size_), acc);
        } else {
            for (size_t p = 0; p < run; ++p) multiplyAccumulate(a + p * size_, kernel + p * size_, acc);
        }
        kernel += run * size_;
        count -= run;
        first = 0;
    }
}

}  // namespace jamzero::dsp
