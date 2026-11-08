#pragma once

#include <cmath>

namespace audionode::guitar {

// Rational minimax tanh (13th degree over 6th degree), absolute error ~1e-7 on float; branch free so loops vectorize
inline float fastTanh(float x) noexcept {
    constexpr float kClamp = 7.90531110763549805f;
    x = x < -kClamp ? -kClamp : (x > kClamp ? kClamp : x);
    const float x2 = x * x;
    float p = -2.76076847742355e-16f;
    p = p * x2 + 2.00018790482477e-13f;
    p = p * x2 - 8.60467152213735e-11f;
    p = p * x2 + 5.12229709037114e-08f;
    p = p * x2 + 1.48572235717979e-05f;
    p = p * x2 + 6.37261928875436e-04f;
    p = p * x2 + 4.89352455891786e-03f;
    p *= x;
    float q = 1.19825839466702e-06f;
    q = q * x2 + 1.18534705686654e-04f;
    q = q * x2 + 2.26843463243900e-03f;
    q = q * x2 + 4.89352518554385e-03f;
    return p / q;
}

// Logistic function through the tanh identity sigmoid(x) = 0.5 + 0.5 * tanh(x / 2)
inline float fastSigmoid(float x) noexcept { return 0.5f + 0.5f * fastTanh(0.5f * x); }

// RTNeural maths provider backed by the approximations above
struct FastMathsProvider {
    template <typename T>
    static T tanh(T x) {
        return static_cast<T>(fastTanh(static_cast<float>(x)));
    }
    template <typename T>
    static T sigmoid(T x) {
        return static_cast<T>(fastSigmoid(static_cast<float>(x)));
    }
    template <typename T>
    static T exp(T x) {
        return static_cast<T>(std::exp(static_cast<float>(x)));
    }
};

// Exact maths provider backed by libm
struct LibmMathsProvider {
    template <typename T>
    static T tanh(T x) {
        return static_cast<T>(std::tanh(static_cast<float>(x)));
    }
    template <typename T>
    static T sigmoid(T x) {
        return static_cast<T>(1.0f / (1.0f + std::exp(-static_cast<float>(x))));
    }
    template <typename T>
    static T exp(T x) {
        return static_cast<T>(std::exp(static_cast<float>(x)));
    }
};

}  // namespace audionode::guitar
