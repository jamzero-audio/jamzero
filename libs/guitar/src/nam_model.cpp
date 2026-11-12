#include "nam_model.hpp"

#include <cmath>

#include <nlohmann/json.hpp>

namespace audionode::guitar {

namespace {

using json = nlohmann::json;

constexpr size_t kMaxWeights = 100000;
constexpr size_t kMaxLayers = 32;
constexpr int kMaxDilation = 4096;
constexpr uint64_t kMaxHistoryBytes = 1u << 20;

bool fail(std::string* error, const std::string& message) {
    if (error) *error = message;
    return false;
}

bool isFinite(const json& j) {
    if (!j.is_number()) return false;
    const double d = j.get<double>();
    return std::isfinite(d) && std::fabs(d) <= 1.0e6;
}

// True when a FiLM / feature block is absent, null, false or declared inactive
bool inactive(const json& layer, const char* key) {
    const auto it = layer.find(key);
    if (it == layer.end() || it->is_null()) return true;
    if (it->is_boolean()) return !it->get<bool>();
    if (it->is_object()) return it->contains("active") && (*it)["active"].is_boolean() && !(*it)["active"].get<bool>();
    return false;
}

// True when `key` is absent, null or an array of `count` entries accepted by `ok`
template <typename Pred>
bool optionalArray(const json& layer, const char* key, size_t count, Pred ok) {
    const auto it = layer.find(key);
    if (it == layer.end() || it->is_null()) return true;
    if (!it->is_array() || it->size() != count) return false;
    for (const auto& e : *it) {
        if (!ok(e)) return false;
    }
    return true;
}

bool intIn(const json& j, int lo, int hi) {
    return j.is_number_integer() && j.get<int64_t>() >= lo && j.get<int64_t>() <= hi;
}

bool parseWaveNet(const json& doc, WaveNetSpec& spec, NeuralModelInfo& info, std::string* error) {
    if (!doc.contains("config") || !doc["config"].is_object()) return fail(error, "NAM model has no config object");
    const json& config = doc["config"];

    const auto layersIt = config.find("layers");
    if (layersIt == config.end() || !layersIt->is_array() || layersIt->size() != 1) {
        return fail(error, "NAM WaveNet must have exactly one layer array");
    }
    if (config.contains("head") && !config["head"].is_null()) return fail(error, "NAM post-stack head is not supported");
    if (config.contains("condition_dsp") && !config["condition_dsp"].is_null()) {
        return fail(error, "NAM condition_dsp is not supported");
    }
    if (config.value("in_channels", 1) != 1) return fail(error, "NAM in_channels must be 1");
    if (!config.contains("head_scale") || !config["head_scale"].is_number()) return fail(error, "NAM head_scale is missing");

    const json& la = (*layersIt)[0];
    if (!la.is_object()) return fail(error, "NAM layer array must be an object");
    if (la.value("input_size", 0) != 1 || la.value("condition_size", 0) != 1) {
        return fail(error, "NAM input_size and condition_size must be 1");
    }
    const int64_t channels = la.value("channels", 0);
    if (la.value("bottleneck", 0) != channels || channels < 1 || !isSupportedWaveNetChannels(static_cast<uint32_t>(channels))) {
        return fail(error, "unsupported NAM channel count " + std::to_string(channels) + " (supported: 3 or 8, bottleneck equal to channels)");
    }

    const auto ks = la.find("kernel_sizes");
    const auto dl = la.find("dilations");
    if (ks == la.end() || dl == la.end() || !ks->is_array() || !dl->is_array() || ks->empty() || ks->size() > kMaxLayers ||
        ks->size() != dl->size()) {
        return fail(error, "NAM kernel_sizes and dilations must be arrays of the same length (1 to 32 layers)");
    }
    const size_t layerCount = ks->size();
    for (size_t i = 0; i < layerCount; ++i) {
        if (!intIn((*ks)[i], 1, kWaveNetMaxKernel) || !intIn((*dl)[i], 1, kMaxDilation)) {
            return fail(error, "NAM layer " + std::to_string(i) + ": kernel size must be 1 to 32 and dilation 1 to 4096");
        }
        spec.kernelSizes.push_back((*ks)[i].get<int>());
        spec.dilations.push_back((*dl)[i].get<int>());
    }

    const auto act = la.find("activation");
    if (act == la.end() || !act->is_array() || act->size() != layerCount) {
        return fail(error, "NAM activation must list one entry per layer");
    }
    float slope = 0.0f;
    for (size_t i = 0; i < layerCount; ++i) {
        const json& a = (*act)[i];
        if (!a.is_object() || a.value("type", "") != "LeakyReLU" || !a.contains("negative_slope") || !isFinite(a["negative_slope"])) {
            return fail(error, "NAM layer " + std::to_string(i) + ": only LeakyReLU activations are supported");
        }
        const float s = a["negative_slope"].get<float>();
        if (!(s > 0.0f && s < 1.0f)) return fail(error, "NAM LeakyReLU slope must be inside (0, 1)");
        if (i > 0 && s != slope) return fail(error, "NAM LeakyReLU slope must be the same in every layer");
        slope = s;
    }
    spec.leakySlope = slope;

    if (!optionalArray(la, "gating_mode", layerCount, [](const json& e) { return e.is_string() && e.get<std::string>() == "none"; })) {
        return fail(error, "NAM gated layers are not supported");
    }
    if (la.contains("gated") && la["gated"].is_boolean() && la["gated"].get<bool>()) return fail(error, "NAM gated layers are not supported");
    if (!optionalArray(la, "secondary_activation", layerCount, [](const json& e) { return e.is_null(); })) {
        return fail(error, "NAM secondary activations are not supported");
    }
    if (la.contains("head1x1") && la["head1x1"].is_object() && la["head1x1"].value("active", false)) {
        return fail(error, "NAM head1x1 is not supported");
    }
    if (!la.contains("layer1x1") || !la["layer1x1"].is_object() || !la["layer1x1"].value("active", false) ||
        la["layer1x1"].value("groups", 1) != 1) {
        return fail(error, "NAM layer1x1 must be active with one group");
    }
    for (const char* key : {"conv_pre_film", "conv_post_film", "input_mixin_pre_film", "input_mixin_post_film", "activation_pre_film",
                            "activation_post_film", "layer1x1_post_film", "head1x1_post_film"}) {
        if (!inactive(la, key)) return fail(error, std::string("NAM FiLM is not supported (") + key + ")");
    }
    if (la.value("groups_input", 1) != 1 || la.value("groups_input_mixin", 1) != 1) return fail(error, "NAM grouped convolutions are not supported");
    if (la.contains("slimmable") && !la["slimmable"].is_null()) return fail(error, "NAM slimmable layer arrays are not supported");

    if (!la.contains("head") || !la["head"].is_object()) return fail(error, "NAM layer array has no head");
    const json& head = la["head"];
    if (head.value("out_channels", 0) != 1 || head.value("head_dilation", 1) != 1 || !head.value("bias", false) ||
        !head.contains("kernel_size") || !intIn(head["kernel_size"], 1, kWaveNetMaxKernel)) {
        return fail(error, "NAM head must be a single-output convolution (kernel 1 to 32, dilation 1, with bias)");
    }
    spec.channels = static_cast<uint32_t>(channels);
    spec.headKernel = head["kernel_size"].get<int>();

    if (!doc.contains("weights") || !doc["weights"].is_array()) return fail(error, "NAM model has no weights array");
    const json& w = doc["weights"];
    const size_t expected = waveNetWeightCount(spec);
    if (w.size() > kMaxWeights || w.size() != expected) {
        return fail(error, "NAM weight count is " + std::to_string(w.size()) + ", this shape needs " + std::to_string(expected));
    }
    spec.weights.reserve(w.size());
    for (const auto& v : w) {
        if (!isFinite(v)) return fail(error, "NAM weights must be finite numbers");
        spec.weights.push_back(v.get<float>());
    }

    // History memory per instance: (lookback + chunk + mirrored tail) columns of C floats per layer
    uint64_t columns = 0;
    uint64_t receptive = 1;
    double macs = static_cast<double>(channels);
    for (size_t i = 0; i < layerCount; ++i) {
        const uint64_t lookback = static_cast<uint64_t>(spec.kernelSizes[i] - 1) * static_cast<uint64_t>(spec.dilations[i]);
        columns += lookback + 2 * NativeWaveNet<3>::kChunk;
        receptive += lookback;
        macs += static_cast<double>(spec.kernelSizes[i] * channels * channels + channels * channels + channels);
    }
    columns += static_cast<uint64_t>(spec.headKernel) + 2 * NativeWaveNet<3>::kChunk;
    receptive += static_cast<uint64_t>(spec.headKernel - 1);
    macs += static_cast<double>(spec.headKernel * channels);
    if (columns * static_cast<uint64_t>(channels) * sizeof(float) > kMaxHistoryBytes) {
        return fail(error, "NAM model needs more than 1 MiB of convolution history");
    }

    info = NeuralModelInfo{};
    info.architecture = "wavenet";
    info.hiddenUnits = spec.channels;
    info.layers = static_cast<uint32_t>(layerCount);
    info.parameterCount = w.size();
    info.receptiveField = static_cast<uint32_t>(receptive);
    info.engineCost.macsPerSample = macs;
    // Per layer and sample: activation, head accumulation, residual and tile bookkeeping (about 60 instructions measured on the
    // ESP32-P4 emulator, where the tap loops are not the only cost)
    info.engineCost.otherOpsPerSample = 60.0 * static_cast<double>(layerCount);
    info.engineCost.modelBytes = info.parameterCount * sizeof(float);

    if (doc.contains("sample_rate")) {
        if (!isFinite(doc["sample_rate"])) return fail(error, "NAM sample_rate must be a number");
        const double rate = doc["sample_rate"].get<double>();
        if (rate < 8000.0 || rate > 384000.0 || rate != std::floor(rate)) return fail(error, "NAM sample_rate is out of range");
        info.trainedSampleRate = static_cast<uint32_t>(rate);
    }
    if (doc.contains("metadata") && doc["metadata"].is_object() && doc["metadata"].contains("name") && doc["metadata"]["name"].is_string()) {
        info.name = doc["metadata"]["name"].get<std::string>();
    }
    return true;
}

}  // namespace

bool isSupportedWaveNetChannels(uint32_t channels) { return channels == 3 || channels == 8; }

bool parseNamModel(std::string_view text, WaveNetSpec& spec, NeuralModelInfo& info, std::string* error) {
    const json doc = json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded()) return fail(error, "model is not valid JSON");
    if (!doc.is_object()) return fail(error, "NAM root must be a JSON object");
    const std::string arch = doc.value("architecture", "");
    if (arch == "WaveNet") return parseWaveNet(doc, spec, info, error);
    if (arch != "SlimmableContainer") return fail(error, "unsupported NAM architecture '" + arch + "' (supported: WaveNet, SlimmableContainer)");

    // The container holds the same network at several sizes, each valid up to a slimming ratio; the smallest one is the target
    if (!doc.contains("config") || !doc["config"].is_object() || !doc["config"].contains("submodels") ||
        !doc["config"]["submodels"].is_array() || doc["config"]["submodels"].empty() || doc["config"]["submodels"].size() > 8) {
        return fail(error, "NAM container needs 1 to 8 submodels");
    }
    const json* smallest = nullptr;
    double smallestValue = 0.0;
    for (const auto& sub : doc["config"]["submodels"]) {
        if (!sub.is_object() || !sub.contains("max_value") || !isFinite(sub["max_value"]) || !sub.contains("model") ||
            !sub["model"].is_object()) {
            return fail(error, "NAM container submodel needs max_value and model");
        }
        const double v = sub["max_value"].get<double>();
        if (!(v > 0.0 && v <= 1.0)) return fail(error, "NAM container max_value must be inside (0, 1]");
        if (smallest == nullptr || v < smallestValue) {
            smallest = &sub["model"];
            smallestValue = v;
        }
    }
    if (smallest->value("architecture", "") != "WaveNet") return fail(error, "NAM container submodels must be WaveNet models");
    if (!parseWaveNet(*smallest, spec, info, error)) return false;
    if (info.trainedSampleRate == 0 && doc.contains("sample_rate") && isFinite(doc["sample_rate"])) {
        const double rate = doc["sample_rate"].get<double>();
        if (rate >= 8000.0 && rate <= 384000.0 && rate == std::floor(rate)) info.trainedSampleRate = static_cast<uint32_t>(rate);
    }
    return true;
}

}  // namespace audionode::guitar
