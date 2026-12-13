#pragma once

#include <array>
#include <cstddef>

namespace jamzero::dsp {

// Elliptic polyphase half-bands (Valenzuela and Constantinides). Steep: 63 dB from 0.29 of the higher rate; light: 44 dB from 0.4
inline constexpr std::array<float, 5> kHalfBandSteep{0.091568949f, 0.309729602f, 0.550548128f, 0.754282163f, 0.920493704f};
inline constexpr std::array<float, 2> kHalfBandLight{0.190465904f, 0.660093643f};

// The two allpass chains of a half-band, run at the lower rate: the even sections make one sample of each pair, the odd ones the other
template <size_t N>
class HalfBand {
public:
    explicit constexpr HalfBand(const std::array<float, N>& c) noexcept : c_(c) {}
    void reset() noexcept { x_ = {}, y_ = {}; }

    // One sample to two at twice the rate
    void up(float x, float& first, float& second) noexcept {
        first = chain<0>(x);
        second = chain<1>(x);
    }
    // Two samples to one at half the rate
    float down(float first, float second) noexcept { return 0.5f * (chain<0>(second) + chain<1>(first)); }
    // What up() then down() do to a sample that nothing touches in between: the same delay, for a signal mixed back afterwards
    float through(float x) noexcept { return chain<0>(chain<1>(x)); }

private:
    template <size_t I>
    float chain(float x) noexcept {
        if constexpr (I < N) {
            const float y = c_[I] * (x - y_[I]) + x_[I];
            x_[I] = x;
            y_[I] = y;
            return chain<I + 2>(y);
        } else {
            return x;
        }
    }

    std::array<float, N> c_;
    std::array<float, N> x_{}, y_{};
};

}  // namespace jamzero::dsp
