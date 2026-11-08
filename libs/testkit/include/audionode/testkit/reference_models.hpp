#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "audionode/testkit/signals.hpp"

namespace audionode::testkit {

// Weights of an LSTM(H) + dense(1) network in Keras layout (gate order i, f, c, o)
struct LstmReferenceWeights {
    uint32_t hidden = 0;
    std::vector<double> kernel;       // 4H input weights
    std::vector<double> recurrent;    // H x 4H, row-major (row = previous hidden unit)
    std::vector<double> bias;         // 4H
    std::vector<double> denseKernel;  // H
    double denseBias = 0.0;
    bool residual = false;
    uint32_t sampleRate = 48000;
    std::string name;
};

// Independent double-precision implementation of the network equations; does not use RTNeural
Signal referenceLstm(const LstmReferenceWeights& weights, const Signal& input);

// Direct-form double-precision convolution truncated to the input length
Signal referenceFir(const Signal& input, const Signal& impulseResponse);

// Serializes to the RTNeural/Keras JSON layout with audionode metadata (floats at round-trip precision)
std::string lstmWeightsToJson(const LstmReferenceWeights& weights);

// Parses the same layout without going through RTNeural
bool lstmWeightsFromJson(const std::string& json, LstmReferenceWeights& out, std::string* error = nullptr);

}  // namespace audionode::testkit
