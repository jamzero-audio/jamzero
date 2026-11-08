#pragma once

#include <cstddef>
#include <vector>

namespace audionode::guitar {

// Weights of an LSTM(H) + dense(1) network in Keras layout (gate order i, f, c, o)
struct LstmWeights {
    std::vector<float> kernel;       // 4H input weights
    std::vector<float> recurrent;    // H x 4H, row m = contribution of previous hidden unit m
    std::vector<float> bias;         // 4H
    std::vector<float> denseKernel;  // H
    float denseBias = 0.0f;
};

// Single-layer LSTM + one-output dense layer with a fused, SIMD-friendly layout (Keras gate order i, f, c, o).
// The recurrent product is accumulated column by column (z += h[m] * row m of the recurrent matrix), which needs no
// reductions, so compilers vectorize it without fast-math. All storage is fixed-size: no allocation after construction.
template <int H, typename Maths>
class NativeLstm {
public:
    static constexpr int kGates = 4 * H;

    explicit NativeLstm(const LstmWeights& w) {
        for (int r = 0; r < kGates; ++r) {
            kernel_[r] = w.kernel[static_cast<size_t>(r)];
            bias_[r] = w.bias[static_cast<size_t>(r)];
        }
        for (int i = 0; i < H * kGates; ++i) recurrent_[i] = w.recurrent[static_cast<size_t>(i)];
        for (int j = 0; j < H; ++j) dense_[j] = w.denseKernel[static_cast<size_t>(j)];
        denseBias_ = w.denseBias;
        reset();
    }

    void reset() noexcept {
        for (int j = 0; j < H; ++j) h_[j] = c_[j] = 0.0f;
    }

    float forward(float x) noexcept {
        alignas(16) float z[kGates];
        for (int r = 0; r < kGates; ++r) z[r] = bias_[r] + kernel_[r] * x;
        for (int m = 0; m < H; ++m) {
            const float hm = h_[m];
            const float* row = recurrent_ + m * kGates;
            for (int r = 0; r < kGates; ++r) z[r] += row[r] * hm;
        }
        for (int j = 0; j < H; ++j) {
            const float i = Maths::sigmoid(z[j]);
            const float f = Maths::sigmoid(z[H + j]);
            const float g = Maths::tanh(z[2 * H + j]);
            const float o = Maths::sigmoid(z[3 * H + j]);
            c_[j] = f * c_[j] + i * g;
            h_[j] = o * Maths::tanh(c_[j]);
        }
        float y = denseBias_;
        for (int j = 0; j < H; ++j) y += h_[j] * dense_[j];
        return y;
    }

private:
    alignas(16) float kernel_[kGates];
    alignas(16) float bias_[kGates];
    alignas(16) float recurrent_[H * kGates];
    alignas(16) float dense_[H];
    alignas(16) float h_[H];
    alignas(16) float c_[H];
    float denseBias_ = 0.0f;
};

}  // namespace audionode::guitar
