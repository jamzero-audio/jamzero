#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "jamzero/cost_model.hpp"

namespace jamzero::guitar {

// Gate activation implementation: libm (exact) or a vectorizable rational approximation (~1e-7 error)
enum class ActivationMode { Accurate, Fast };

// Inference engine: our fused LSTM (default, runs everywhere) or RTNeural (host reference, optional at build time)
enum class NeuralEngine { Native, RTNeural };

// Arithmetic of the native WaveNet engine: the build default (int16 with JAMZERO_WAVENET_INT16, else float32) or float32 as reference
enum class WaveNetPrecision { BuildDefault, Float32 };

// Run: a model ready to play. Check: validated and costed the same way, but not playable (a NAM network is not calibrated,
// a FIR amp's filters are not designed), for a package check that must not spend seconds per preset
enum class ModelLoad { Run, Check };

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

// One knob of a model that has knobs, as a control surface shows it
struct ModelParamInfo {
    const char* key;   // name in files
    const char* name;
    const char* unit;
    float min;
    float max;
    float step;
};

// Control-thread handle to the knobs of a model. It stays usable after the model went to the audio thread and after the
// model was replaced (the values then go nowhere).
class ModelControls {
public:
    virtual ~ModelControls() = default;

    virtual int count() const noexcept = 0;
    virtual const ModelParamInfo& info(int index) const noexcept = 0;
    virtual float value(int index) const noexcept = 0;
    // Sets the first `count` knobs (clamped to their range). The audio thread takes the change at its next block, without
    // a gap in the sound; nothing happens when no value differs. Not real-time safe (filters may be designed again).
    virtual void set(const float* values, int count) = 0;
    // Frees what the audio thread has finished with and sends a change that could not be queued earlier
    virtual void reclaim() = 0;
};

// Streaming mono neural amplifier; one instance holds the recurrent state of one signal path.
// Created and loaded outside the audio thread; process() never allocates.
class NeuralModel {
public:
    virtual ~NeuralModel() = default;

    virtual const NeuralModelInfo& info() const noexcept = 0;

    // Control thread: the knobs of the model, nullptr when it has none (the networks)
    virtual std::shared_ptr<ModelControls> controls() { return nullptr; }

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
//     "jamzero" metadata {"name": str, "residual": bool, "sample_rate": int};
//   - a Neural Amp Modeler (.nam) A2 WaveNet with 3 channels ("A2-Lite"), plain or inside a SlimmableContainer (the smallest
//     submodel is used); native engine only, int16 arithmetic unless the build option JAMZERO_WAVENET_INT16 is off or
//     `precision` asks for float32;
//   - a FIR amp profile ("format": "fir-amp-profile"): gain tables and knobs of an amp + cab, played by the FIR amp engine
//     (not a network: two designed FIR filters around an oversampled tube stage); native engine only, built for
//     `sampleRate` (44100 or 48000), the only kind of model that uses it, and the only kind with knobs (controls()).
// Every dimension and weight is checked before the network is built; returns nullptr and sets `error` otherwise.
std::unique_ptr<NeuralModel> loadNeuralModel(std::string_view json, std::string* error = nullptr,
                                             ActivationMode activation = ActivationMode::Fast,
                                             NeuralEngine engine = NeuralEngine::Native,
                                             WaveNetPrecision precision = WaveNetPrecision::BuildDefault,
                                             uint32_t sampleRate = 48000, ModelLoad load = ModelLoad::Run);

// Load-time results reused (NAM calibrations, FIR amp filters, kept by the content they come from) and computed, since start
struct ModelCacheStats {
    uint64_t hits = 0;
    uint64_t misses = 0;
};
ModelCacheStats modelCacheStats() noexcept;

// True when the RTNeural engine was compiled in (JAMZERO_WITH_RTNEURAL)
bool rtneuralEngineAvailable() noexcept;

// Analytical operation and memory estimate per processed sample
CostEstimate estimateNeuralModelCost(const NeuralModelInfo& info);

}  // namespace jamzero::guitar
