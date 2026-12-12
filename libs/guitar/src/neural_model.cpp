#include "jamzero/guitar/neural_model.hpp"

#include <exception>

#include "jamzero/json.hpp"

#include "fir_amp.hpp"
#include "nam_model.hpp"
#include "native_wavenet.hpp"
#include "wavenet_int16.hpp"

namespace jamzero::guitar {

namespace {

using json = jamzero::Json;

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

void fail(std::string* error, const std::string& message) {
    if (error) *error = message;
}

}  // namespace

std::unique_ptr<NeuralModel> loadNeuralModel(std::string_view text, std::string* error, WaveNetPrecision precision,
                                             uint32_t sampleRate, ModelLoad load) {
    if (text.size() > kMaxModelJsonBytes) {
        fail(error, "model file is larger than " + std::to_string(kMaxModelJsonBytes) + " bytes");
        return nullptr;
    }
    try {
        bool firAmp = false, nam = false;
        {
            // Only the kind of document here, freed before the model's own parser reads it again: never two in memory
            const json root = json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
            if (root.is_discarded()) {
                fail(error, "model is not valid JSON");
                return nullptr;
            }
            firAmp = root.is_object() && root.contains("format") && root["format"].is_string() &&
                     root["format"].get<std::string>() == kFirAmpFormat;
            nam = root.is_object() && root.contains("architecture");
        }
        NeuralModelInfo info;
        if (firAmp) {
            // FIR amp profile
            return makeFirAmpModel(text, sampleRate, error, load);
        }
        if (nam) {
            // Neural Amp Modeler document
            WaveNetSpec spec;
            if (!parseNamModel(text, spec, info, error)) return nullptr;
            if (spec.channels == 3) return makeWaveNet<3>(spec, info, precision, load);
            if (spec.channels == 8) return makeWaveNet<8>(spec, info, precision, load);
            fail(error, "unsupported NAM channel count");
            return nullptr;
        }
        fail(error, "unsupported model: expected a Neural Amp Modeler (.nam) document or a FIR amp profile");
    } catch (const std::exception& e) {
        fail(error, std::string("model rejected: ") + e.what());
    }
    return nullptr;
}

CostEstimate estimateNeuralModelCost(const NeuralModelInfo& info) { return info.engineCost; }

}  // namespace jamzero::guitar
