#include "audionode/dsp/fft.hpp"

#include <cstring>
#include <new>
#include <stdexcept>
#include <utility>

#include "pffft/pffft.h"

namespace audionode::dsp {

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

}  // namespace audionode::dsp
