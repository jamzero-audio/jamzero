#include "audionode/testkit/reference_models.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <nlohmann/json.hpp>

namespace audionode::testkit {

namespace {

double sigmoid(double x) { return 1.0 / (1.0 + std::exp(-x)); }

void appendNumber(std::string& out, double v) {
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%.9g", static_cast<double>(static_cast<float>(v)));
    out += buf;
}

void appendArray(std::string& out, const std::vector<double>& v, size_t begin, size_t count) {
    out += '[';
    for (size_t i = 0; i < count; ++i) {
        if (i) out += ',';
        appendNumber(out, v[begin + i]);
    }
    out += ']';
}

}  // namespace

Signal referenceLstm(const LstmReferenceWeights& w, const Signal& input) {
    const size_t h = w.hidden;
    std::vector<double> hState(h, 0.0), cState(h, 0.0), hNext(h, 0.0);
    Signal out(input.size());
    for (size_t n = 0; n < input.size(); ++n) {
        const double x = input[n];
        for (size_t j = 0; j < h; ++j) {
            double z[4];
            for (size_t gate = 0; gate < 4; ++gate) {
                const size_t col = gate * h + j;
                double acc = x * w.kernel[col] + w.bias[col];
                for (size_t m = 0; m < h; ++m) acc += hState[m] * w.recurrent[m * 4 * h + col];
                z[gate] = acc;
            }
            const double i = sigmoid(z[0]);
            const double f = sigmoid(z[1]);
            const double g = std::tanh(z[2]);
            const double o = sigmoid(z[3]);
            cState[j] = f * cState[j] + i * g;
            hNext[j] = o * std::tanh(cState[j]);
        }
        hState = hNext;
        double y = w.denseBias;
        for (size_t j = 0; j < h; ++j) y += hState[j] * w.denseKernel[j];
        if (w.residual) y += x;
        out[n] = static_cast<float>(y);
    }
    return out;
}

Signal referenceFir(const Signal& input, const Signal& ir) {
    Signal out(input.size());
    for (size_t n = 0; n < input.size(); ++n) {
        double acc = 0.0;
        const size_t taps = std::min(ir.size(), n + 1);
        for (size_t t = 0; t < taps; ++t) acc += static_cast<double>(ir[t]) * input[n - t];
        out[n] = static_cast<float>(acc);
    }
    return out;
}

std::string lstmWeightsToJson(const LstmReferenceWeights& w) {
    const size_t h = w.hidden;
    std::string s = "{\"in_shape\":[null,null,1],\"layers\":[";
    s += "{\"type\":\"lstm\",\"activation\":\"\",\"shape\":[null,null," + std::to_string(h) + "],\"weights\":[";
    s += '[';
    appendArray(s, w.kernel, 0, 4 * h);
    s += "],[";
    for (size_t m = 0; m < h; ++m) {
        if (m) s += ',';
        appendArray(s, w.recurrent, m * 4 * h, 4 * h);
    }
    s += "],";
    appendArray(s, w.bias, 0, 4 * h);
    s += "]},";
    s += "{\"type\":\"dense\",\"activation\":\"\",\"shape\":[null,null,1],\"weights\":[[";
    for (size_t j = 0; j < h; ++j) {
        if (j) s += ',';
        s += '[';
        appendNumber(s, w.denseKernel[j]);
        s += ']';
    }
    s += "],[";
    appendNumber(s, w.denseBias);
    s += "]]}],\"audionode\":{\"name\":\"" + w.name + "\",\"residual\":" + (w.residual ? "true" : "false") +
         ",\"sample_rate\":" + std::to_string(w.sampleRate) + "}}\n";
    return s;
}

bool lstmWeightsFromJson(const std::string& text, LstmReferenceWeights& out, std::string* error) {
    using nlohmann::json;
    try {
        const json root = json::parse(text);
        const json& lstm = root.at("layers").at(0);
        const json& dense = root.at("layers").at(1);
        const size_t h = lstm.at("shape").back().get<size_t>();
        out = LstmReferenceWeights{};
        out.hidden = static_cast<uint32_t>(h);
        out.kernel = lstm.at("weights").at(0).at(0).get<std::vector<double>>();
        for (const auto& row : lstm.at("weights").at(1)) {
            const auto r = row.get<std::vector<double>>();
            out.recurrent.insert(out.recurrent.end(), r.begin(), r.end());
        }
        out.bias = lstm.at("weights").at(2).get<std::vector<double>>();
        for (const auto& row : dense.at("weights").at(0)) out.denseKernel.push_back(row.at(0).get<double>());
        out.denseBias = dense.at("weights").at(1).at(0).get<double>();
        if (root.contains("audionode")) {
            const json& meta = root["audionode"];
            out.name = meta.value("name", "");
            out.residual = meta.value("residual", false);
            out.sampleRate = meta.value("sample_rate", 48000u);
        }
        if (out.kernel.size() != 4 * h || out.recurrent.size() != 4 * h * h || out.bias.size() != 4 * h ||
            out.denseKernel.size() != h) {
            if (error) *error = "inconsistent weight sizes";
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return false;
    }
}

}  // namespace audionode::testkit
