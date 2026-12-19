#include "jamzero/config/prepared_preset.hpp"

#include <algorithm>
#include <string_view>

namespace jamzero::config {

namespace {

bool fail(std::string* error, const std::string& msg) {
    if (error) *error = msg;
    return false;
}

}  // namespace

bool loadSequence(IFileSource& source, const PackageLimits& limits, const std::string& path, Sequence& out, std::string& text, std::string* error) {
    std::vector<uint8_t> bytes;
    std::string why;
    if (!readPackageFile(source, limits, path, kMaxSequenceBytes, bytes, error)) return false;
    text.assign(bytes.begin(), bytes.end());
    return parseSequence(text, out, &why) || fail(error, path + ": " + why);
}

bool preparePreset(IFileSource& source, const LoadedPackage& package, size_t index, PreparedPreset& out, std::string* error,
                   guitar::ModelLoad load) {
    if (index >= package.presets.size()) return fail(error, "preset index out of range");
    return preparePresetDoc(source, package, package.presets[index], out, error, load);
}

bool preparePresetDoc(IFileSource& source, const LoadedPackage& package, const PresetDoc& doc, PreparedPreset& out, std::string* error,
                      guitar::ModelLoad load) {
    const uint32_t rate = package.config.audio.sampleRate;

    PreparedPreset p;
    p.id = doc.id;
    p.name = doc.name;
    p.settings = doc.settings;

    std::vector<uint8_t> bytes;
    std::string err;
    if (!doc.modelPath.empty()) {
        if (!readPackageFile(source, package.limits, doc.modelPath, package.limits.maxModelBytes, bytes, &err)) return fail(error, err);
        p.model = guitar::loadNeuralModel(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), &err,
                                          guitar::WaveNetPrecision::BuildDefault, rate, load);
        if (!p.model) return fail(error, doc.modelPath + ": " + err);
        const uint32_t trained = p.model->info().trainedSampleRate;
        if (trained != 0 && trained != rate) {
            return fail(error, doc.modelPath + ": model was trained at " + std::to_string(trained) + " Hz, device runs at " +
                                   std::to_string(rate) + " Hz");
        }
        // Knobs: the preset's values where it sets them, the model file's values elsewhere
        guitar::AmpKnobs& amp = p.settings.amp;
        const std::shared_ptr<guitar::ModelControls> controls = p.model->controls();
        if (!controls && amp.fromPreset != 0) return fail(error, doc.modelPath + ": the preset sets knobs, this model has none");
        amp.count = controls ? std::min(controls->count(), guitar::kMaxAmpKnobs) : 0;
        for (int i = 0; i < amp.count; ++i) {
            if (!(amp.fromPreset >> i & 1u)) amp.values[static_cast<size_t>(i)] = controls->value(i);
        }
        amp.fromPreset |= (1u << amp.count) - 1u;  // every knob now has its value: preparing these settings again keeps them
    }
    if (!doc.impulsePath.empty()) {
        if (!readPackageFile(source, package.limits, doc.impulsePath, package.limits.maxImpulseBytes, bytes, &err)) return fail(error, err);
        if (!decodeImpulseWav(bytes.data(), bytes.size(), package.limits.maxImpulseSamples, p.impulse, &err)) {
            return fail(error, doc.impulsePath + ": " + err);
        }
        if (p.impulse.sampleRate != rate) {
            return fail(error, doc.impulsePath + ": impulse response is " + std::to_string(p.impulse.sampleRate) +
                                   " Hz, device runs at " + std::to_string(rate) + " Hz");
        }
        p.hasImpulse = true;
        p.impulseNormalize = doc.impulseNormalize;
    }
    if (!doc.sequencePath.empty() && !loadSequence(source, package.limits, doc.sequencePath, p.sequence, p.sequenceText, &err)) return fail(error, err);
    out = std::move(p);
    return true;
}

bool installPreset(guitar::GuitarChain& chain, PreparedPreset&& preset, uint32_t sampleRate, std::string* error) {
    // Checks first: once the model is queued it cannot be taken back
    if (preset.model) {
        const uint32_t trained = preset.model->info().trainedSampleRate;
        if (trained != 0 && trained != sampleRate) return fail(error, "model sample rate does not match the chain");
    }
    if (preset.hasImpulse) {
        if (preset.impulse.sampleRate != sampleRate) return fail(error, "impulse response sample rate does not match the chain");
        if (preset.impulse.samples.empty() || preset.impulse.samples.size() > chain.cabinet().maxImpulseLength()) {
            return fail(error, "impulse response length is not supported by the cabinet");
        }
    }

    std::string err;
    if (preset.model && !chain.installModel(std::move(preset.model), &err)) return fail(error, "model: " + err);
    if (preset.hasImpulse &&
        !chain.installImpulseResponse(preset.impulse.samples.data(), preset.impulse.samples.size(), preset.impulse.sampleRate,
                                      &err, preset.impulseNormalize)) {
        return fail(error, "impulse response: " + err);
    }
    chain.installSong(preset.sequence.steps.empty() ? nullptr : makeSongMap(preset.sequence, sampleRate));
    chain.applyPreset(preset.settings);
    chain.reclaim();
    return true;
}

}  // namespace jamzero::config
