#include "audionode/config/package.hpp"

#include <algorithm>
#include <string_view>

#include "audionode/config/paths.hpp"
#include "audionode/config/prepared_preset.hpp"

namespace audionode::config {

std::string PackageReport::message() const {
    std::string out;
    for (const auto& e : errors) {
        if (!out.empty()) out += "; ";
        out += e;
    }
    return out;
}

bool readPackageFile(IFileSource& source, const PackageLimits& limits, const std::string& path, uint64_t maxBytes,
                     std::vector<uint8_t>& out, std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = path + ": " + msg;
        return false;
    };
    std::string why;
    if (!validatePackagePath(path, limits.maxPathLength, &why)) return fail(why);
    if (!hasExtension(path, ".json") && !hasExtension(path, ".wav") && !hasExtension(path, ".nam")) {
        return fail("only .json, .nam and .wav files are allowed in a package");
    }
    std::string err;
    if (!source.read(path, maxBytes, out, &err)) return fail(err.empty() ? "cannot read file" : err);
    return true;
}

bool loadPackage(IFileSource& source, const PackageLimits& limits, LoadedPackage& out, PackageReport& report) {
    report = PackageReport{};
    LoadedPackage pkg;
    pkg.limits = limits;
    std::string err;
    std::vector<uint8_t> bytes;

    auto text = [&]() { return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()); };

    // Configuration and preset documents
    if (!readPackageFile(source, limits, "config.json", limits.maxJsonBytes, bytes, &err)) {
        report.errors.push_back(err);
        return false;
    }
    if (!parseDeviceConfig(text(), limits, pkg.config, &err)) {
        report.errors.push_back("config.json: " + err);
        return false;
    }

    for (const PresetRef& ref : pkg.config.presets) {
        PresetDoc doc;
        if (!readPackageFile(source, limits, ref.path, limits.maxJsonBytes, bytes, &err)) {
            report.errors.push_back(err);
            continue;
        }
        if (!parsePreset(text(), limits, doc, &err)) {
            report.errors.push_back(ref.path + ": " + err);
            continue;
        }
        if (doc.id != ref.id) {
            report.errors.push_back(ref.path + ": preset id '" + doc.id + "' does not match the id '" + ref.id + "' in config.json");
            continue;
        }
        pkg.presets.push_back(std::move(doc));
    }
    if (!report.ok()) return false;

    // Backing tracks are only listed here; the player reads and decodes them when asked
    {
        std::vector<std::string> names;
        if (source.list("tracks", names, nullptr)) {
            for (const std::string& name : names) {
                if (!hasExtension(name, ".mp3") || name.size() <= 4) continue;
                if (pkg.tracks.size() >= limits.maxTracks) {
                    report.warnings.push_back("tracks: only the first " + std::to_string(limits.maxTracks) + " files are listed");
                    break;
                }
                pkg.tracks.push_back({"tracks/" + name, name.substr(0, name.size() - 4)});
            }
        }
    }

    // Mode requirements
    const bool needsPreset = pkg.config.mode == domain::DeviceMode::Guitar || pkg.config.mode == domain::DeviceMode::Jam;
    if (needsPreset && pkg.config.presets.empty()) {
        report.errors.push_back(std::string("config.json: ") + domain::deviceModeName(pkg.config.mode) + " mode needs at least one preset");
        return false;
    }

    // 5-7. Models, impulse responses and memory: a dry run of the real preparation path for every preset
    const AudioSettings& audio = pkg.config.audio;
    std::vector<uint64_t> sizes;
    for (size_t i = 0; i < pkg.presets.size(); ++i) {
        PreparedPreset prepared;
        if (!preparePreset(source, pkg, i, prepared, &err)) {
            report.errors.push_back(pkg.presets[i].id + ": " + err);
            continue;
        }
        pkg.presets[i].settings.amp = prepared.settings.amp;  // the knobs the preset does not set now hold the model file's values
        guitar::GuitarChain scratch;
        scratch.prepare(audio.sampleRate, audio.blockFrames);
        if (!installPreset(scratch, std::move(prepared), audio.sampleRate, &err)) {
            report.errors.push_back(pkg.presets[i].id + ": " + err);
            continue;
        }
        PresetEstimate est;
        est.id = pkg.presets[i].id;
        est.cost = scratch.estimateCost();
        est.budgetFraction = CycleModel{}.budgetFraction(est.cost, audio.blockFrames, audio.sampleRate);
        sizes.push_back(est.cost.totalBytes());
        if (est.budgetFraction > 0.9) {
            report.warnings.push_back(est.id + ": estimated to use " + std::to_string(static_cast<int>(est.budgetFraction * 100.0)) +
                                      "% of the block deadline (estimate, not a measurement)");
        }
        report.presets.push_back(std::move(est));
    }
    std::sort(sizes.begin(), sizes.end(), std::greater<uint64_t>());
    for (size_t i = 0; i < sizes.size() && i < 2; ++i) report.peakBytes += sizes[i];
    if (report.peakBytes > limits.memoryBudgetBytes) {
        report.errors.push_back("presets need " + std::to_string(report.peakBytes) + " bytes while switching, budget is " +
                                std::to_string(limits.memoryBudgetBytes));
    }

    if (!report.ok()) return false;
    out = std::move(pkg);
    return true;
}

}  // namespace audionode::config
