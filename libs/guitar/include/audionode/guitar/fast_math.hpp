#pragma once

#include <cmath>

namespace audionode::guitar {

// Rational minimax tanh (13th degree over 6th degree), absolute error ~1e-7 on float; branch free so loops vectorize
inline float fastTanh(float x) noexcept {
    constexpr float kClamp = 7.90531110763549805f;
    x = __builtin_fminf(__builtin_fmaxf(x, -kClamp), kClamp);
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

// fastTanh on N independent lanes, in place. The polynomial is evaluated coefficient by coefficient across the lanes so
// the lanes' dependency chains interleave (no stalls on an in-order core) and each coefficient is loaded once per N values.
// Results are bit-identical to fastTanh.
template <int N>
inline void fastTanhLanes(float* v) noexcept {
    constexpr float kClamp = 7.90531110763549805f;
    float x[N], x2[N], p[N], q[N];
    for (int l = 0; l < N; ++l) {
        x[l] = __builtin_fminf(__builtin_fmaxf(v[l], -kClamp), kClamp);
        x2[l] = x[l] * x[l];
        p[l] = -2.76076847742355e-16f;
        q[l] = 1.19825839466702e-06f;
    }
    for (int l = 0; l < N; ++l) p[l] = p[l] * x2[l] + 2.00018790482477e-13f;
    for (int l = 0; l < N; ++l) q[l] = q[l] * x2[l] + 1.18534705686654e-04f;
    for (int l = 0; l < N; ++l) p[l] = p[l] * x2[l] - 8.60467152213735e-11f;
    for (int l = 0; l < N; ++l) q[l] = q[l] * x2[l] + 2.26843463243900e-03f;
    for (int l = 0; l < N; ++l) p[l] = p[l] * x2[l] + 5.12229709037114e-08f;
    for (int l = 0; l < N; ++l) q[l] = q[l] * x2[l] + 4.89352518554385e-03f;
    for (int l = 0; l < N; ++l) p[l] = p[l] * x2[l] + 1.48572235717979e-05f;
    for (int l = 0; l < N; ++l) p[l] = p[l] * x2[l] + 6.37261928875436e-04f;
    for (int l = 0; l < N; ++l) p[l] = p[l] * x2[l] + 4.89352455891786e-03f;
    for (int l = 0; l < N; ++l) v[l] = (p[l] * x[l]) / q[l];
}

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

    // Batch interface of the native engine. Sigmoid inputs arrive pre-multiplied by kSigmoidInputScale
    static constexpr float kSigmoidInputScale = 0.5f;
    template <int N>
    static void tanhLanes(float* v) noexcept {
        fastTanhLanes<N>(v);
    }
    template <int N>
    static void sigmoidLanes(float* v) noexcept {
        fastTanhLanes<N>(v);
        for (int l = 0; l < N; ++l) v[l] = 0.5f + 0.5f * v[l];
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

    static constexpr float kSigmoidInputScale = 1.0f;
    template <int N>
    static void tanhLanes(float* v) noexcept {
        for (int l = 0; l < N; ++l) v[l] = std::tanh(v[l]);
    }
    template <int N>
    static void sigmoidLanes(float* v) noexcept {
        for (int l = 0; l < N; ++l) v[l] = 1.0f / (1.0f + std::exp(-v[l]));
    }
};

}  // namespace audionode::guitar
