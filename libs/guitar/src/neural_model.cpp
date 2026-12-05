#include "jamzero/guitar/neural_model.hpp"

#include <cmath>
#include <cstdlib>
#include <exception>

#if JAMZERO_WITH_RTNEURAL
#include <RTNeural.h>
#else
#include <nlohmann/json.hpp>
#endif

#include "jamzero/guitar/fast_math.hpp"
#include "fir_amp.hpp"
#include "nam_model.hpp"
#include "native_lstm.hpp"
#include "native_wavenet.hpp"
#include "wavenet_int16.hpp"

namespace jamzero::guitar {

namespace {

using json = nlohmann::json;

// Neural Amp Modeler WaveNet on the native block engine
template <int C>
class WaveNetModel final : public NeuralModel {
public:
    WaveNetModel(const WaveNetSpec& spec, NeuralModelInfo info) : net_(spec), info_(std::move(info)) {
        info_.engineCost.name = "native_wavenet" + std::to_string(C);
        info_.engineCost.stateBytes = net_.stateBytes();
        info_.engineCost.scratchBytes = net_.scratchBytes();
    }

    const NeuralModelInfo& info() const noexcept override { return info_; }

    void reset() noexcept override { net_.reset(); }

    void process(const float* in, float* out, uint32_t n) noexcept override { net_.process(in, out, n); }

private:
    NativeWaveNet<C> net_;
    NeuralModelInfo info_;
};

// Neural Amp Modeler WaveNet on the int16 engine; scales come from the float engine run on a built-in calibration signal
template <int C>
class WaveNetInt16Model final : public NeuralModel {
public:
    WaveNetInt16Model(const WaveNetSpec& spec, NeuralModelInfo info, ModelLoad load)
        : net_(spec, load == ModelLoad::Run ? calibrateWaveNet<C>(spec, kCalibrationRate) : uncalibrated(spec)), info_(std::move(info)) {
        info_.engineCost.name = "native_wavenet" + std::to_string(C) + "_int16";
        info_.engineCost.stateBytes = net_.stateBytes();
        info_.engineCost.scratchBytes = net_.scratchBytes();
        info_.engineCost.modelBytes = info_.parameterCount * sizeof(int16_t);
    }

    const NeuralModelInfo& info() const noexcept override { return info_; }

    void reset() noexcept override { net_.reset(); }

    void process(const float* in, float* out, uint32_t n) noexcept override { net_.process(in, out, n); }

private:
    static constexpr uint32_t kCalibrationRate = 48000;
    // Unit ranges: the engine's shape and memory, scales that are not meant to play
    static WaveNetRanges uncalibrated(const WaveNetSpec& spec) {
        WaveNetRanges r;
        r.maxX.assign(spec.kernelSizes.size(), 1.0f);
        r.maxZ.assign(spec.kernelSizes.size(), 1.0f);
        r.maxHead = 1.0f;
        return r;
    }
    NativeWaveNetInt16<C> net_;
    NeuralModelInfo info_;
};

// Builds the NAM engine selected at build time (JAMZERO_WAVENET_INT16) unless float32 is requested
template <int C>
std::unique_ptr<NeuralModel> makeWaveNet(const WaveNetSpec& spec, NeuralModelInfo info, WaveNetPrecision precision, ModelLoad load) {
#if JAMZERO_WAVENET_INT16
    if (precision == WaveNetPrecision::BuildDefault) {
        info.quantized = true;
        return std::make_unique<WaveNetInt16Model<C>>(spec, info, load);
    }
#else
    (void)precision;
    (void)load;
#endif
    return std::make_unique<WaveNetModel<C>>(spec, info);
}

// Native engine: weights are repacked from the validated JSON into the fused layout
template <int H, typename Maths>
class NativeModel final : public NeuralModel {
public:
    NativeModel(const LstmWeights& weights, NeuralModelInfo info)
        : net_(weights), info_(std::move(info)) {}

    const NeuralModelInfo& info() const noexcept override { return info_; }

    void reset() noexcept override { net_.reset(); }

    void process(const float* in, float* out, uint32_t n) noexcept override {
        if (info_.residual) {
            for (uint32_t i = 0; i < n; ++i) {
                const float x = in[i];
                out[i] = net_.forward(x) + x;
            }
        } else {
            for (uint32_t i = 0; i < n; ++i) out[i] = net_.forward(in[i]);
        }
    }

private:
    NativeLstm<H, Maths> net_;
    NeuralModelInfo info_;
};

template <int H, typename Maths>
std::unique_ptr<NeuralModel> makeNative(const LstmWeights& weights, const NeuralModelInfo& info) {
    return std::make_unique<NativeModel<H, Maths>>(weights, info);
}

#if JAMZERO_WITH_RTNEURAL
// The Eigen backend vectorizes its own activations, so the scalar approximations only apply to the STL backend
#if defined(RTNEURAL_USE_EIGEN)
using FastProvider = RTNeural::DefaultMathsProvider;
#else
using FastProvider = FastMathsProvider;
#endif

// Network shapes compiled into the engine: LSTM(H) followed by a one-output dense layer
template <int H, typename Maths>
class LstmModel final : public NeuralModel {
public:
    LstmModel(const json& root, NeuralModelInfo info) : info_(std::move(info)) {
        net_.parseJson(root);
        net_.reset();
    }

    const NeuralModelInfo& info() const noexcept override { return info_; }

    void reset() noexcept override { net_.reset(); }

    void process(const float* in, float* out, uint32_t n) noexcept override {
        if (info_.residual) {
            for (uint32_t i = 0; i < n; ++i) {
                const float x = in[i];
                out[i] = net_.forward(&x) + x;
            }
        } else {
            for (uint32_t i = 0; i < n; ++i) {
                const float x = in[i];
                out[i] = net_.forward(&x);
            }
        }
    }

private:
    RTNeural::ModelT<float, 1, 1, RTNeural::LSTMLayerT<float, 1, H, RTNeural::SampleRateCorrectionMode::None, Maths>, RTNeural::DenseT<float, H, 1>> net_;
    NeuralModelInfo info_;
};

template <int H, typename Maths>
std::unique_ptr<NeuralModel> makeModel(const json& root, const NeuralModelInfo& info) {
    return std::make_unique<LstmModel<H, Maths>>(root, info);
}
#endif

// Copies the weights of an already validated document into the engine layout
LstmWeights extractWeights(const json& root, size_t h) {
    LstmWeights w;
    const json& lw = root["layers"][0]["weights"];
    const json& dw = root["layers"][1]["weights"];
    for (const auto& v : lw[0][0]) w.kernel.push_back(v.get<float>());
    for (const auto& row : lw[1]) {
        for (const auto& v : row) w.recurrent.push_back(v.get<float>());
    }
    for (const auto& v : lw[2]) w.bias.push_back(v.get<float>());
    for (const auto& row : dw[0]) w.denseKernel.push_back(row[0].get<float>());
    w.denseBias = dw[1][0].get<float>();
    (void)h;
    return w;
}

bool fail(std::string* error, const std::string& message) {
    if (error) *error = message;
    return false;
}

// True if `j` is an array of exactly `count` finite numbers
bool isNumberArray(const json& j, size_t count) {
    if (!j.is_array() || j.size() != count) return false;
    for (const auto& v : j) {
        if (!v.is_number()) return false;
        const double d = v.get<double>();
        if (!std::isfinite(d) || std::fabs(d) > 1.0e6) return false;
    }
    return true;
}

// True if `j` is `rows` arrays of `cols` finite numbers
bool isMatrix(const json& j, size_t rows, size_t cols) {
    if (!j.is_array() || j.size() != rows) return false;
    for (const auto& row : j) {
        if (!isNumberArray(row, cols)) return false;
    }
    return true;
}

bool lastDimIs(const json& shape, int64_t expected) {
    if (!shape.is_array() || shape.empty()) return false;
    const json& last = shape.back();
    return last.is_number_integer() && last.get<int64_t>() == expected;
}

// Checks the whole document against the supported shape; fills `info` on success
bool validate(const json& root, NeuralModelInfo& info, std::string* error) {
    if (!root.is_object()) return fail(error, "model root must be a JSON object");
    if (!root.contains("in_shape") || !lastDimIs(root["in_shape"], 1)) {
        return fail(error, "in_shape must end with 1 (single input per sample)");
    }
    if (!root.contains("layers") || !root["layers"].is_array() || root["layers"].size() != 2) {
        return fail(error, "layers must contain exactly an lstm layer followed by a dense layer");
    }
    const json& lstm = root["layers"][0];
    const json& dense = root["layers"][1];

    if (!lstm.is_object() || lstm.value("type", "") != "lstm") return fail(error, "layer 0 must be of type lstm");
    if (!lstm.contains("shape") || !lstm["shape"].is_array() || lstm["shape"].empty() ||
        !lstm["shape"].back().is_number_integer()) {
        return fail(error, "layer 0 has no valid shape");
    }
    const int64_t hidden = lstm["shape"].back().get<int64_t>();
    bool supported = false;
    for (const uint32_t h : supportedHiddenUnits()) supported = supported || static_cast<int64_t>(h) == hidden;
    if (!supported) return fail(error, "unsupported LSTM size " + std::to_string(hidden) + " (supported: 8, 12, 16, 32)");
    const size_t h = static_cast<size_t>(hidden);

    if (lstm.contains("activation") && lstm["activation"].is_string() && !lstm["activation"].get<std::string>().empty()) {
        return fail(error, "layer 0: lstm activation is fixed (tanh/sigmoid), none may be declared");
    }
    if (!lstm.contains("weights") || !lstm["weights"].is_array() || lstm["weights"].size() != 3) {
        return fail(error, "layer 0: lstm needs weights [kernel, recurrent, bias]");
    }
    const json& lw = lstm["weights"];
    if (!isMatrix(lw[0], 1, 4 * h)) return fail(error, "layer 0: kernel weights must be 1 x " + std::to_string(4 * h));
    if (!isMatrix(lw[1], h, 4 * h)) {
        return fail(error, "layer 0: recurrent weights must be " + std::to_string(h) + " x " + std::to_string(4 * h));
    }
    if (!isNumberArray(lw[2], 4 * h)) return fail(error, "layer 0: bias must have " + std::to_string(4 * h) + " values");

    if (!dense.is_object()) return fail(error, "layer 1 must be an object");
    const std::string denseType = dense.value("type", "");
    if (denseType != "dense" && denseType != "time-distributed-dense") return fail(error, "layer 1 must be of type dense");
    if (!dense.contains("shape") || !lastDimIs(dense["shape"], 1)) return fail(error, "layer 1: dense output must be 1");
    if (dense.contains("activation") && dense["activation"].is_string() &&
        !dense["activation"].get<std::string>().empty()) {
        return fail(error, "layer 1: dense activation is not supported");
    }
    if (!dense.contains("weights") || !dense["weights"].is_array() || dense["weights"].size() != 2) {
        return fail(error, "layer 1: dense needs weights [kernel, bias]");
    }
    if (!isMatrix(dense["weights"][0], h, 1)) return fail(error, "layer 1: dense kernel must be " + std::to_string(h) + " x 1");
    if (!isNumberArray(dense["weights"][1], 1)) return fail(error, "layer 1: dense bias must have 1 value");

    info = NeuralModelInfo{};
    info.hiddenUnits = static_cast<uint32_t>(h);
    info.parameterCount = 4 * h + 4 * h * h + 4 * h + h + 1;
    if (root.contains("jamzero")) {
        const json& meta = root["jamzero"];
        if (!meta.is_object()) return fail(error, "jamzero metadata must be an object");
        for (auto it = meta.begin(); it != meta.end(); ++it) {
            const std::string& key = it.key();
            if (key == "name" && it->is_string()) info.name = it->get<std::string>();
            else if (key == "residual" && it->is_boolean()) info.residual = it->get<bool>();
            else if (key == "sample_rate" && it->is_number_unsigned()) info.trainedSampleRate = it->get<uint32_t>();
            else return fail(error, "jamzero metadata: unknown or mistyped key '" + key + "'");
        }
    }
    // Free-form training metadata written by common capture tools; our own keys win
    if (root.contains("metadata") && root["metadata"].is_object()) {
        const json& meta = root["metadata"];
        if (info.name.empty() && meta.contains("name") && meta["name"].is_string()) info.name = meta["name"].get<std::string>();
        if (info.trainedSampleRate == 0 && meta.contains("samplerate")) {
            const json& sr = meta["samplerate"];
            unsigned long rate = 0;
            if (sr.is_number_unsigned()) rate = sr.get<unsigned long>();
            else if (sr.is_string()) rate = std::strtoul(sr.get<std::string>().c_str(), nullptr, 10);
            if (rate >= 8000 && rate <= 384000) info.trainedSampleRate = static_cast<uint32_t>(rate);
        }
    }
    return true;
}

}  // namespace

const std::vector<uint32_t>& supportedHiddenUnits() {
    static const std::vector<uint32_t> sizes{8, 12, 16, 32};
    return sizes;
}

bool rtneuralEngineAvailable() noexcept { return JAMZERO_WITH_RTNEURAL != 0; }

std::unique_ptr<NeuralModel> loadNeuralModel(std::string_view text, std::string* error, ActivationMode activation,
                                             NeuralEngine engine, WaveNetPrecision precision, uint32_t sampleRate, ModelLoad load) {
    if (text.size() > kMaxModelJsonBytes) {
        fail(error, "model file is larger than " + std::to_string(kMaxModelJsonBytes) + " bytes");
        return nullptr;
    }
    if (engine == NeuralEngine::RTNeural && !rtneuralEngineAvailable()) {
        fail(error, "the RTNeural engine is not compiled in (JAMZERO_WITH_RTNEURAL=OFF)");
        return nullptr;
    }
    try {
        const json root = json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
        if (root.is_discarded()) {
            fail(error, "model is not valid JSON");
            return nullptr;
        }
        NeuralModelInfo info;
        if (root.is_object() && root.contains("format") && root["format"].is_string() &&
            root["format"].get<std::string>() == kFirAmpFormat) {
            // FIR amp profile
            if (engine != NeuralEngine::Native) {
                fail(error, "FIR amp profiles run on the native engine only");
                return nullptr;
            }
            return makeFirAmpModel(text, sampleRate, error, load);
        }
        if (root.is_object() && root.contains("architecture")) {
            // Neural Amp Modeler document
            if (engine != NeuralEngine::Native) {
                fail(error, "NAM models run on the native engine only");
                return nullptr;
            }
            WaveNetSpec spec;
            if (!parseNamModel(text, spec, info, error)) return nullptr;
            info.activation = activation;
            info.engine = engine;
            if (spec.channels == 3) return makeWaveNet<3>(spec, info, precision, load);
            if (spec.channels == 8) return makeWaveNet<8>(spec, info, precision, load);
            fail(error, "unsupported NAM channel count");
            return nullptr;
        }
        if (!validate(root, info, error)) return nullptr;

        info.activation = activation;
        info.engine = engine;
        const bool fast = activation == ActivationMode::Fast;

        if (engine == NeuralEngine::Native) {
            const LstmWeights weights = extractWeights(root, info.hiddenUnits);
            switch (info.hiddenUnits) {
                case 8: return fast ? makeNative<8, FastMathsProvider>(weights, info) : makeNative<8, LibmMathsProvider>(weights, info);
                case 12: return fast ? makeNative<12, FastMathsProvider>(weights, info) : makeNative<12, LibmMathsProvider>(weights, info);
                case 16: return fast ? makeNative<16, FastMathsProvider>(weights, info) : makeNative<16, LibmMathsProvider>(weights, info);
                case 32: return fast ? makeNative<32, FastMathsProvider>(weights, info) : makeNative<32, LibmMathsProvider>(weights, info);
                default: break;
            }
        }
#if JAMZERO_WITH_RTNEURAL
        else {
            switch (info.hiddenUnits) {
                case 8: return fast ? makeModel<8, FastProvider>(root, info) : makeModel<8, RTNeural::DefaultMathsProvider>(root, info);
                case 12: return fast ? makeModel<12, FastProvider>(root, info) : makeModel<12, RTNeural::DefaultMathsProvider>(root, info);
                case 16: return fast ? makeModel<16, FastProvider>(root, info) : makeModel<16, RTNeural::DefaultMathsProvider>(root, info);
                case 32: return fast ? makeModel<32, FastProvider>(root, info) : makeModel<32, RTNeural::DefaultMathsProvider>(root, info);
                default: break;
            }
        }
#endif
        fail(error, "unsupported LSTM size");
    } catch (const std::exception& e) {
        fail(error, std::string("model rejected: ") + e.what());
    }
    return nullptr;
}

CostEstimate estimateNeuralModelCost(const NeuralModelInfo& info) {
    if (info.architecture == "wavenet" || info.architecture == "fir_amp") return info.engineCost;
    CostEstimate c;
    c.name = std::string(info.engine == NeuralEngine::Native ? "native_lstm" : "rtneural_lstm") + std::to_string(info.hiddenUnits);
    const double h = info.hiddenUnits;
    const double in = info.inputSize;
    // Gate pre-activations: 4 gates x h units x (input + recurrent) MACs, dense output h MACs,
    // cell update (f*c + i*g) and output (o*tanh(c)) 3h MACs
    c.macsPerSample = 4.0 * h * (in + h) + h + 3.0 * h;
    // 3h sigmoids (f, i, o) and 2h tanh (candidate, cell output)
    if (info.activation == ActivationMode::Fast) c.fastActivationsPerSample = 5.0 * h;
    else c.transcendentalsPerSample = 5.0 * h;
    c.otherOpsPerSample = 4.0 * h + (info.residual ? 1.0 : 0.0);  // bias additions
    c.modelBytes = info.parameterCount * sizeof(float);
    c.stateBytes = static_cast<uint64_t>(2.0 * h) * sizeof(float);    // h and c vectors
    c.scratchBytes = static_cast<uint64_t>(6.0 * h) * sizeof(float);  // gate temporaries
    return c;
}

}  // namespace jamzero::guitar
