#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "audionode/cost_model.hpp"

namespace audionode::guitar {

// Gate activation implementation: libm (exact) or a vectorizable rational approximation (~1e-7 error)
enum class ActivationMode { Accurate, Fast };

// Inference engine: our fused LSTM (default, runs everywhere) or RTNeural (host reference, optional at build time)
enum class NeuralEngine { Native, RTNeural };

// Arithmetic of the native WaveNet engine: the build default (int16 with AUDIONODE_WAVENET_INT16, else float32) or float32 as reference
enum class WaveNetPrecision { BuildDefault, Float32 };

// Describes a loaded network; every supported shape is listed explicitly
struct NeuralModelInfo {
    std::string name;
    std::string architecture = "lstm";
    uint32_t inputSize = 1;
    uint32_t hiddenUnits = 0;
    uint32_t layers = 1;           // recurrent layers
    uint32_t outputSize = 1;
    bool residual = false;         // output = network(x) + x
    uint32_t trainedSampleRate = 0;  // 0 = not declared by the model file
    uint32_t receptiveField = 0;     // samples of past input the output depends on (0 = recurrent, unbounded)
    uint64_t parameterCount = 0;
    CostEstimate engineCost;         // filled by architectures without a closed formula in estimateNeuralModelCost
    ActivationMode activation = ActivationMode::Fast;
    NeuralEngine engine = NeuralEngine::Native;
    bool quantized = false;          // WaveNet running on the int16 engine
};

// Streaming mono neural amplifier; one instance holds the recurrent state of one signal path.
// Created and loaded outside the audio thread; process() never allocates.
class NeuralModel {
public:
    virtual ~NeuralModel() = default;

    virtual const NeuralModelInfo& info() const noexcept = 0;

    // Clears the recurrent state
    virtual void reset() noexcept = 0;

    // Processes n samples sample-by-sample, keeping state between calls; in == out is allowed
    virtual void process(const float* in, float* out, uint32_t n) noexcept = 0;
};

// LSTM hidden sizes the engine is built for
const std::vector<uint32_t>& supportedHiddenUnits();

// Largest model file accepted, in bytes
constexpr size_t kMaxModelJsonBytes = 1u << 20;

// Parses and validates a JSON model, either:
//   - an RTNeural (Keras export) LSTM: in_shape [.., 1], layers = [lstm (8|12|16|32 units), dense (1 output)], optional
//     "audionode" metadata {"name": str, "residual": bool, "sample_rate": int};
//   - a Neural Amp Modeler (.nam) A2 WaveNet with 3 channels ("A2-Lite"), plain or inside a SlimmableContainer (the smallest
//     submodel is used); native engine only, int16 arithmetic unless the build option AUDIONODE_WAVENET_INT16 is off or
//     `precision` asks for float32;
//   - a FIR amp profile ("format": "fir-amp-profile"): gain tables and knobs of an amp + cab, played by the FIR amp engine
//     (not a network: two designed FIR filters around an oversampled tube stage); native engine only, built for
//     `sampleRate` (44100 or 48000), the only kind of model that uses it.
// Every dimension and weight is checked before the network is built; returns nullptr and sets `error` otherwise.
std::unique_ptr<NeuralModel> loadNeuralModel(std::string_view json, std::string* error = nullptr,
                                             ActivationMode activation = ActivationMode::Fast,
                                             NeuralEngine engine = NeuralEngine::Native,
                                             WaveNetPrecision precision = WaveNetPrecision::BuildDefault,
                                             uint32_t sampleRate = 48000);

// True when the RTNeural engine was compiled in (AUDIONODE_WITH_RTNEURAL)
bool rtneuralEngineAvailable() noexcept;

// Analytical operation and memory estimate per processed sample
CostEstimate estimateNeuralModelCost(const NeuralModelInfo& info);

}  // namespace audionode::guitar
