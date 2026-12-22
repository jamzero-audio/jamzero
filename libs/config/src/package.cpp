#include "jamzero/config/package.hpp"

#include <algorithm>
#include <string>
#include <string_view>

#include "jamzero/config/paths.hpp"
#include "jamzero/config/prepared_preset.hpp"

namespace jamzero::config {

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
    if (!hasExtension(path, ".json") && !hasExtension(path, ".wav") && !hasExtension(path, ".nam") && !hasExtension(path, ".seq")) {
        return fail("only .json, .nam, .seq and .wav files are allowed in a package");
    }
    std::string err;
    if (!source.read(path, maxBytes, out, &err)) return fail(err.empty() ? "cannot read file" : err);
    return true;
}

namespace {

// Whether a file comes with JamZero
bool isFactory(IFileSource& source, const std::string& path) {
    uint64_t size = 0;
    return source.factory() && source.factory()->fileSize(path, size);
}

// listLibrary with the factory's files always in it, however many the user has
std::vector<LibraryFile> listWithFactory(IFileSource& source, const std::string& root, const std::vector<std::string>& extensions, size_t maxFiles, bool* cut) {
    std::vector<LibraryFile> files = listLibrary(source, root, extensions, maxFiles, cut);
    if (!*cut || !source.factory()) return files;
    std::vector<LibraryFile> all = listLibrary(*source.factory(), root, extensions, maxFiles, nullptr);
    for (LibraryFile& f : files) {
        if (all.size() < maxFiles && !isFactory(source, f.path)) all.push_back(std::move(f));
    }
    std::stable_sort(all.begin(), all.end(), [](const LibraryFile& a, const LibraryFile& b) {
        return a.folder != b.folder ? a.folder < b.folder : a.name < b.name;
    });
    return all;
}

// The model and impulse response files of the library
void listModelsAndCabinets(IFileSource& source, LoadedPackage& pkg, std::vector<std::string>& warnings) {
    bool cut = false;
    pkg.models = listWithFactory(source, kModelsFolder, {".nam", ".json"}, pkg.limits.maxLibraryFiles, &cut);
    if (cut) warnings.push_back("models: only the first " + std::to_string(pkg.limits.maxLibraryFiles) + " files are listed");
    pkg.cabinets = listWithFactory(source, kImpulsesFolder, {".wav"}, pkg.limits.maxLibraryFiles, &cut);
    if (cut) warnings.push_back("impulses: only the first " + std::to_string(pkg.limits.maxLibraryFiles) + " files are listed");
}

bool sameFiles(const std::vector<LibraryFile>& a, const std::vector<LibraryFile>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].path != b[i].path) return false;
    }
    return true;
}

}  // namespace

size_t discoverPresets(IFileSource& source, LoadedPackage& pkg, std::vector<std::string>& warnings) {
    // The factory's first: the user's files never take their place in the list
    std::vector<LibraryFile> files;
    if (source.factory()) files = listLibrary(*source.factory(), kPresetsFolder, {".json"}, pkg.limits.maxPresets);
    for (LibraryFile& f : listLibrary(source, kPresetsFolder, {".json"}, pkg.limits.maxPresets * 2)) {
        if (!isFactory(source, f.path)) files.push_back(std::move(f));
    }
    size_t added = 0;
    std::vector<uint8_t> bytes;
    std::string err;
    for (const LibraryFile& f : files) {
        const bool known = std::any_of(pkg.config.presets.begin(), pkg.config.presets.end(), [&](const PresetRef& r) { return r.path == f.path; });
        if (known) continue;
        if (pkg.config.presets.size() >= pkg.limits.maxPresets) {
            warnings.push_back("presets: only " + std::to_string(pkg.limits.maxPresets) + " presets are loaded");
            break;
        }
        PresetDoc doc;
        if (!readPackageFile(source, pkg.limits, f.path, pkg.limits.maxJsonBytes, bytes, &err)) {
            warnings.push_back(err);
            continue;
        }
        if (!parsePreset(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), pkg.limits, doc, &err)) {
            warnings.push_back(f.path + ": " + err);
            continue;
        }
        // A file copied from another preset holds its id: both are kept
        const std::string id = doc.id;
        for (int n = 2; pkg.config.presetIndex(doc.id) >= 0; ++n) doc.id = id + "-" + std::to_string(n);
        PresetRef ref;
        ref.id = doc.id;
        ref.path = f.path;
        ref.folder = f.folder;
        ref.discovered = true;
        ref.factory = isFactory(source, f.path);
        pkg.config.presets.push_back(std::move(ref));
        pkg.presets.push_back(std::move(doc));
        ++added;
    }
    return added;
}

bool refreshLibrary(IFileSource& source, LoadedPackage& pkg, const std::string& keepId, std::vector<std::string>& warnings) {
    bool changed = false;
    const std::vector<LibraryFile> models = pkg.models, cabinets = pkg.cabinets;
    listModelsAndCabinets(source, pkg, warnings);
    changed = !sameFiles(models, pkg.models) || !sameFiles(cabinets, pkg.cabinets);

    // Found presets whose file is gone; the active one stays until another is chosen
    for (size_t i = pkg.config.presets.size(); i-- > 0;) {
        const PresetRef& ref = pkg.config.presets[i];
        uint64_t size = 0;
        if (!ref.discovered || ref.id == keepId || source.fileSize(ref.path, size)) continue;
        pkg.config.presets.erase(pkg.config.presets.begin() + static_cast<std::ptrdiff_t>(i));
        pkg.presets.erase(pkg.presets.begin() + static_cast<std::ptrdiff_t>(i));
        changed = true;
    }
    if (discoverPresets(source, pkg, warnings) > 0) changed = true;
    return changed;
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

    for (PresetRef& ref : pkg.config.presets) {
        ref.factory = isFactory(source, ref.path);
        PresetDoc doc;
        if (!readPackageFile(source, limits, ref.path, limits.maxJsonBytes, bytes, &err)) {
            report.errors.push_back(err);
            continue;
        }
        if (!parsePreset(text(), limits, doc, &err)) {
            report.errors.push_back(ref.path + ": " + err);
            continue;
        }
        if (doc.id != ref.id && ref.factory) doc.id = ref.id;  // the user's config.json named a file of its own there
        if (doc.id != ref.id) {
            report.errors.push_back(ref.path + ": preset id '" + doc.id + "' does not match the id '" + ref.id + "' in config.json");
            continue;
        }
        pkg.presets.push_back(std::move(doc));
    }
    if (!report.ok()) return false;
    for (PresetRef& ref : pkg.config.presets) ref.folder = libraryFolderOf(ref.path, kPresetsFolder);
    discoverPresets(source, pkg, report.warnings);
    listModelsAndCabinets(source, pkg, report.warnings);

    // Audio files are only listed here; the player reads and decodes them when asked
    {
        bool truncated = false;
        for (LibraryFile& f : listMedia(source, limits.maxTracks, &truncated)) pkg.tracks.push_back({f.path, f.name, f.folder});
        if (truncated) report.warnings.push_back("audio files: only the first " + std::to_string(limits.maxTracks) + " are listed");
    }

    // Mode requirements
    const bool needsPreset = pkg.config.mode == domain::DeviceMode::Guitar;
    if (needsPreset && pkg.config.presets.empty()) {
        report.errors.push_back(std::string("config.json: ") + domain::deviceModeName(pkg.config.mode) + " mode needs at least one preset");
        return false;
    }

    // 5-7. Models, impulse responses and memory: a dry run of the real preparation path for every preset, without what makes a
    // model playable (calibration, filter design: seconds per preset on the ESP32-P4), which runs when a preset is chosen
    const AudioSettings& audio = pkg.config.audio;
    std::vector<uint64_t> sizes;
    for (size_t i = 0; i < pkg.presets.size(); ++i) {
        if (pkg.config.presets[i].discovered) continue;  // checked when chosen
        PreparedPreset prepared;
        if (!preparePreset(source, pkg, i, prepared, &err, guitar::ModelLoad::Check)) {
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

}  // namespace jamzero::config
