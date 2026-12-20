#pragma once

#include <cstddef>

struct PFFFT_Setup;

namespace jamzero::dsp {

// Heap array of floats aligned for SIMD loads (FFT buffers must be 16-byte aligned)
class AlignedFloats {
public:
    AlignedFloats() = default;
    explicit AlignedFloats(size_t count) { resize(count); }
    ~AlignedFloats();

    AlignedFloats(const AlignedFloats&) = delete;
    AlignedFloats& operator=(const AlignedFloats&) = delete;
    AlignedFloats(AlignedFloats&& other) noexcept;
    AlignedFloats& operator=(AlignedFloats&& other) noexcept;

    // Reallocates zero-filled storage (not real-time safe)
    void resize(size_t count);

    float* data() noexcept { return data_; }
    const float* data() const noexcept { return data_; }
    size_t size() const noexcept { return size_; }
    float& operator[](size_t i) noexcept { return data_[i]; }
    const float& operator[](size_t i) const noexcept { return data_[i]; }

private:
    float* data_ = nullptr;
    size_t size_ = 0;
};

// Real-input FFT of a fixed size backed by PFFFT (SSE/NEON/RVV where available, portable C otherwise).
// The spectrum layout is backend specific: it is only meant for multiplyAccumulate() and inverse().
// This is the single seam where an ESP32-P4 specific backend (ESP-DSP) can replace PFFFT.
class RealFft {
public:
    // size must be a power of two >= 32; throws std::invalid_argument otherwise
    explicit RealFft(size_t size);
    ~RealFft();

    RealFft(const RealFft&) = delete;
    RealFft& operator=(const RealFft&) = delete;

    static bool isValidSize(size_t size) noexcept;

    size_t size() const noexcept { return size_; }

    // Time domain (size floats) to spectrum (size floats); all buffers aligned, work holds size floats
    void forward(const float* time, float* spectrum, float* work) const noexcept;

    // Spectrum to time domain, unnormalized: inverse(forward(x)) == size * x.
    // Spectra built by multiplyAccumulate() already carry the 1/size factor.
    void inverse(const float* spectrum, float* time, float* work) const noexcept;

    // acc += a * b in the spectral domain, scaled so inverse(acc) is the circular convolution
    void multiplyAccumulate(const float* a, const float* b, float* acc) const noexcept;

    // Partitioned convolution: multiplyAccumulate() of `count` spectra of a ring of `ringCount` (one after the other, from
    // index `first` on, back to 0 at the end) with as many successive spectra of `kernel`
    void multiplyAccumulateRing(const float* ring, size_t ringCount, size_t first, const float* kernel, size_t count, float* acc) const noexcept;

private:
    PFFFT_Setup* setup_ = nullptr;
    size_t size_;
};

}  // namespace jamzero::dsp
