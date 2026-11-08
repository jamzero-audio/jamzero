#include "audionode/config/package.hpp"

#include <algorithm>
#include <set>
#include <string_view>

#include "audionode/config/paths.hpp"
#include "audionode/config/prepared_preset.hpp"
#include "audionode/config/sha256.hpp"

namespace audionode::config {

std::string PackageReport::message() const {
    std::string out;
    for (const auto& e : errors) {
        if (!out.empty()) out += "; ";
        out += e;
    }
    return out;
}

bool readVerifiedFile(IFileSource& source, const Manifest& manifest, const std::string& path, uint64_t maxBytes,
                      std::vector<uint8_t>& out, std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = path + ": " + msg;
        return false;
    };
    const ManifestFile* entry = manifest.find(path);
    if (entry == nullptr) return fail("not listed in the manifest");

    if (entry->size > maxBytes) return fail("declared size " + std::to_string(entry->size) + " exceeds the limit of " + std::to_string(maxBytes));

    std::string err;
    if (!source.read(path, entry->size, out, &err)) return fail(err.empty() ? "cannot read file" : err);
    if (out.size() != entry->size) return fail("size " + std::to_string(out.size()) + " differs from the manifest (" + std::to_string(entry->size) + ")");
    if (sha256Hex(out.data(), out.size()) != entry->sha256) return fail("SHA-256 does not match the manifest");
    return true;
}

bool loadPackage(IFileSource& source, const PackageLimits& limits, LoadedPackage& out, PackageReport& report) {
    report = PackageReport{};
    LoadedPackage pkg;
    pkg.limits = limits;
    std::string err;
    std::vector<uint8_t> bytes;

    auto text = [&]() { return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()); };

    // 1-3. Manifest: discovery, schema version, paths
    if (!source.read("manifest.json", limits.maxJsonBytes, bytes, &err)) {
        report.errors.push_back(err.empty() ? "manifest.json: cannot read" : err);
        return false;
    }
    if (!parseManifest(text(), limits, pkg.manifest, &err)) {
        report.errors.push_back("manifest.json: " + err);
        return false;
    }

    // 4. Hash every listed file once, so corruption is reported before anything is interpreted. The role of a
    // file is not known yet, so the loosest limit of its type applies here and the exact one when it is used.
    for (const ManifestFile& f : pkg.manifest.files) {
        const uint64_t cap = hasExtension(f.path, ".wav") ? limits.maxImpulseBytes : std::max(limits.maxModelBytes, limits.maxJsonBytes);
        if (!readVerifiedFile(source, pkg.manifest, f.path, cap, bytes, &err)) report.errors.push_back(err);
    }
    if (!report.ok()) return false;

    // Configuration and preset documents
    if (!readVerifiedFile(source, pkg.manifest, "config.json", limits.maxJsonBytes, bytes, &err)) {
        report.errors.push_back(err);
        return false;
    }
    if (!parseDeviceConfig(text(), limits, pkg.config, &err)) {
        report.errors.push_back("config.json: " + err);
        return false;
    }

    std::set<std::string> used = {"config.json"};
    for (const PresetRef& ref : pkg.config.presets) {
        PresetDoc doc;
        used.insert(ref.path);
        if (!readVerifiedFile(source, pkg.manifest, ref.path, limits.maxJsonBytes, bytes, &err)) {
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
        if (!doc.modelPath.empty()) used.insert(doc.modelPath);
        if (!doc.impulsePath.empty()) used.insert(doc.impulsePath);
        pkg.presets.push_back(std::move(doc));
    }
    if (!report.ok()) return false;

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

    for (const ManifestFile& f : pkg.manifest.files) {
        if (used.count(f.path) == 0) report.warnings.push_back(f.path + ": listed in the manifest but never referenced");
    }

    if (!report.ok()) return false;
    out = std::move(pkg);
    return true;
}

}  // namespace audionode::config
