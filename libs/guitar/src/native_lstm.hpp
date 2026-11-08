#pragma once

#include <cstddef>
#include <vector>

#include "audionode/guitar/fast_math.hpp"

namespace audionode::guitar {

// Weights of an LSTM(H) + dense(1) network in Keras layout (gate order i, f, c, o)
struct LstmWeights {
    std::vector<float> kernel;       // 4H input weights
    std::vector<float> recurrent;    // H x 4H, row m = contribution of previous hidden unit m
    std::vector<float> bias;         // 4H
    std::vector<float> denseKernel;  // H
    float denseBias = 0.0f;
};

// Single-layer LSTM + one-output dense layer (Keras gate order i, f, c, o), laid out for in-order scalar cores such as
// the ESP32-P4 and for SIMD hosts alike:
//  - The 4H gate pre-activations are computed in register blocks of kBlock outputs: the accumulators stay in registers
//    across all H recurrent steps, so a multiply-accumulate costs one weight load plus one fused multiply-add. Weights are
//    repacked block-major so every block streams through memory linearly.
//  - Sigmoid gates take pre-halved weights (sigmoid(x) = 0.5 + 0.5 tanh(x / 2) with the 1/2 folded into the weights, an
//    exact power-of-two scaling), which removes a multiplication per sigmoid.
//  - The activations run on groups of kLanes independent units so their dependency chains interleave.
// All storage is fixed-size: no allocation after construction.
template <int H, typename Maths>
class NativeLstm {
public:
    static_assert(H % 4 == 0, "hidden size must be a multiple of 4");
    static constexpr int kGates = 4 * H;
    static constexpr int kBlock = (kGates % 12 == 0 && kGates % 8 != 0) ? 12 : 8;
    static constexpr int kBlocks = kGates / kBlock;
    static constexpr int kLanes = 4;
    static_assert(kGates % kBlock == 0, "gate count must be a multiple of the register block");

    explicit NativeLstm(const LstmWeights& w) {
        // Gate g of a hidden unit j sits at row g * H + j; sigmoid gates are i (0), f (1) and o (3)
        auto scale = [](int row) { return (row / H) == 2 ? 1.0f : Maths::kSigmoidInputScale; };
        for (int r = 0; r < kGates; ++r) {
            kernel_[r] = w.kernel[static_cast<size_t>(r)] * scale(r);
            bias_[r] = w.bias[static_cast<size_t>(r)] * scale(r);
        }
        for (int blk = 0; blk < kBlocks; ++blk) {
            for (int m = 0; m < H; ++m) {
                for (int k = 0; k < kBlock; ++k) {
                    const int r = blk * kBlock + k;
                    recurrent_[(blk * H + m) * kBlock + k] = w.recurrent[static_cast<size_t>(m * kGates + r)] * scale(r);
                }
            }
        }
        for (int j = 0; j < H; ++j) dense_[j] = w.denseKernel[static_cast<size_t>(j)];
        denseBias_ = w.denseBias;
        reset();
    }

    void reset() noexcept {
        for (int j = 0; j < H; ++j) h_[j] = c_[j] = 0.0f;
    }

    float forward(float x) noexcept {
        alignas(16) float z[kGates];

        // Gate pre-activations, one register block at a time
        for (int blk = 0; blk < kBlocks; ++blk) {
            const int r0 = blk * kBlock;
            float acc[kBlock];
            for (int k = 0; k < kBlock; ++k) acc[k] = bias_[r0 + k] + kernel_[r0 + k] * x;
            const float* w = recurrent_ + blk * H * kBlock;
#pragma GCC unroll 16
            for (int m = 0; m < H; ++m) {
                const float hm = h_[m];
                for (int k = 0; k < kBlock; ++k) acc[k] += w[m * kBlock + k] * hm;
            }
            for (int k = 0; k < kBlock; ++k) z[r0 + k] = acc[k];
        }

        // Cell update, kLanes hidden units at a time
        for (int j = 0; j < H; j += kLanes) {
            float gi[kLanes], gf[kLanes], gg[kLanes], go[kLanes];
            for (int l = 0; l < kLanes; ++l) {
                gi[l] = z[j + l];
                gf[l] = z[H + j + l];
                gg[l] = z[2 * H + j + l];
                go[l] = z[3 * H + j + l];
            }
            Maths::template sigmoidLanes<kLanes>(gi);
            Maths::template sigmoidLanes<kLanes>(gf);
            Maths::template tanhLanes<kLanes>(gg);
            Maths::template sigmoidLanes<kLanes>(go);
            float c[kLanes];
            for (int l = 0; l < kLanes; ++l) {
                c[l] = gf[l] * c_[j + l] + gi[l] * gg[l];
                c_[j + l] = c[l];
            }
            Maths::template tanhLanes<kLanes>(c);
            for (int l = 0; l < kLanes; ++l) h_[j + l] = go[l] * c[l];
        }

        float y = denseBias_;
        for (int j = 0; j < H; ++j) y += h_[j] * dense_[j];
        return y;
    }

private:
    alignas(16) float kernel_[kGates];
    alignas(16) float bias_[kGates];
    alignas(16) float recurrent_[H * kGates];  // block-major: [block][m][k]
    alignas(16) float dense_[H];
    alignas(16) float h_[H];
    alignas(16) float c_[H];
    float denseBias_ = 0.0f;
};

}  // namespace audionode::guitar
