#include "jamzero/config/authoring.hpp"

#include "jamzero/guitar/effect_table.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include <nlohmann/json.hpp>

#include "jamzero/config/library.hpp"
#include "jamzero/config/paths.hpp"
#include "jamzero/domain/preset_name.hpp"

namespace jamzero::config {

using ordered = nlohmann::ordered_json;

namespace {

// A float as a short decimal (6 significant digits) so files stay readable
double shortNumber(float value) {
    char text[32];
    std::snprintf(text, sizeof text, "%.6g", static_cast<double>(value));
    return std::strtod(text, nullptr);
}

std::vector<uint8_t> toBytes(const std::string& text) { return std::vector<uint8_t>(text.begin(), text.end()); }

}  // namespace

std::string serializePreset(const PresetDoc& doc) {
    const guitar::GuitarPreset& s = doc.settings;
    ordered j;
    j["schema_version"] = kSchemaVersion;
    j["id"] = doc.id;
    j["name"] = doc.name;
    if (!doc.modelPath.empty()) {
        j["model"]["path"] = doc.modelPath;
        // Every knob of a loaded model, else the ones the file had
        const guitar::EffectInfo& knobs = guitar::ampKnobsInfo();
        for (int i = 0; i < knobs.paramCount; ++i) {
            if (i < s.amp.count || (s.amp.fromPreset >> i & 1u)) j["model"]["knobs"][knobs.params[i].key] = shortNumber(s.amp.values[static_cast<size_t>(i)]);
        }
    }
    if (!doc.impulsePath.empty()) {
        j["cabinet"]["path"] = doc.impulsePath;
        j["cabinet"]["normalize"] = doc.impulseNormalize;
    }
    if (!doc.sequencePath.empty()) j["sequence"] = {{"path", doc.sequencePath}, {"autoplay", doc.sequenceAutoplay}};
    j["input_trim_db"] = shortNumber(s.inputTrimDb);
    j["output_gain_db"] = shortNumber(s.outputGainDb);
    j["noise"] = {{"reduction", shortNumber(s.noise.reduction)}, {"mains_hz", shortNumber(s.noise.mainsHz)}};
    j["gate"] = {{"threshold_db", shortNumber(s.gate.thresholdDb)}, {"hysteresis_db", shortNumber(s.gate.hysteresisDb)},
                 {"attack_ms", shortNumber(s.gate.attackMs)},       {"hold_ms", shortNumber(s.gate.holdMs)},
                 {"release_ms", shortNumber(s.gate.releaseMs)},     {"floor_db", shortNumber(s.gate.floorDb)}};
    const std::pair<const char*, const guitar::StageList*> zones[] = {{"pre", &s.pre}, {"post", &s.post}};
    for (const auto& [zoneName, zoneList] : zones) {
        const guitar::StageList& list = *zoneList;
        ordered stages = ordered::array();
        for (int i = 0; i < list.count; ++i) {
            const guitar::StageSettings& stage = list.items[static_cast<size_t>(i)];
            const guitar::EffectInfo& info = guitar::stageTypeInfo(stage.type);
            ordered params = ordered::object();
            for (int k = 0; k < info.paramCount; ++k) params[info.params[k].key] = shortNumber(stage.params[static_cast<size_t>(k)]);
            stages.push_back({{"type", info.id}, {"enabled", stage.enabled}, {"params", params}});
        }
        j["stages"][zoneName] = stages;
    }
    ordered bands = ordered::array();
    for (const auto& b : s.eq) {
        bands.push_back({{"freq_hz", shortNumber(b.freqHz)}, {"gain_db", shortNumber(b.gainDb)}, {"q", shortNumber(b.q)}});
    }
    j["eq"]["bands"] = bands;
    j["processors"] = {{"noise", s.noiseEnabled}, {"gate", s.gateEnabled}, {"amp", s.ampEnabled}, {"cabinet", s.cabEnabled}, {"eq", s.eqEnabled}};
    return j.dump(2) + "\n";
}

std::string makePresetId(std::string_view name, const LoadedPackage& package, IFileSource& source, const std::string& folder) {
    std::string base;
    for (const char c : name) {
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (alnum) base += c;
        else if (c >= 'A' && c <= 'Z') base += static_cast<char>(c - 'A' + 'a');
        else if (!base.empty() && base.back() != '-') base += '-';
    }
    while (!base.empty() && base.back() == '-') base.pop_back();
    if (base.empty()) base = "preset";
    if (base.size() > 56) base.resize(56);
    while (!base.empty() && base.back() == '-') base.pop_back();

    auto taken = [&](const std::string& id) {
        if (package.config.presetIndex(id) >= 0) return true;
        uint64_t size = 0;
        return source.fileSize("presets/" + id + ".json", size) || (!folder.empty() && source.fileSize("presets/" + folder + "/" + id + ".json", size));
    };
    std::string id = base;
    for (int n = 2; taken(id); ++n) id = base + "-" + std::to_string(n);
    return id;
}

bool addPresetToConfig(std::string_view configText, const PresetRef& ref, std::string& out, std::string* error) {
    ordered root = ordered::parse(configText.begin(), configText.end(), nullptr, false);
    if (!root.is_object()) {
        if (error) *error = "config.json is not an object";
        return false;
    }
    if (!root.contains("presets")) {
        root["presets"] = ordered::array();
        // The active preset joins the list first so that it keeps its position
        if (root.contains("preset") && root["preset"].is_object()) root["presets"].push_back(root["preset"]);
    }
    if (!root["presets"].is_array()) {
        if (error) *error = "config.json: presets is not a list";
        return false;
    }
    root["presets"].push_back({{"id", ref.id}, {"path", ref.path}});
    out = root.dump(2) + "\n";
    return true;
}

size_t keepEditedFactoryPresets(IFileSource& factory, IFileSource& user, const PackageLimits& limits) {
    if (!user.writable()) return 0;
    size_t moved = 0;
    for (const LibraryFile& f : listLibrary(factory, kPresetsFolder, {".json"}, limits.maxPresets)) {
        uint64_t size = 0;
        std::vector<uint8_t> original, edited;
        if (!user.fileSize(f.path, size) || !readPackageFile(factory, limits, f.path, limits.maxJsonBytes, original, nullptr) ||
            !readPackageFile(user, limits, f.path, limits.maxJsonBytes, edited, nullptr) || original == edited) {
            continue;
        }
        ordered j = ordered::parse(edited.begin(), edited.end(), nullptr, false);
        if (!j.is_object() || !j.contains("name") || !j["name"].is_string()) continue;
        std::string name;
        if (!domain::normalizePresetName(j["name"].get<std::string>() + " (mine)", name)) continue;
        j["name"] = name;
        const std::string stem = f.path.substr(0, f.path.size() - 5) + " (mine";  // without ".json"
        std::string path = stem + ").json";
        for (int n = 2; user.fileSize(path, size) || factory.fileSize(path, size); ++n) path = stem + " " + std::to_string(n) + ").json";
        // Written before the old one goes: an interruption leaves both
        if (!validatePackagePath(path, limits.maxPathLength, nullptr) || !user.write(path, toBytes(j.dump(2) + "\n"), nullptr)) continue;
        if (user.remove(f.path, nullptr)) ++moved;
    }
    return moved;
}

bool savePresetOver(IFileSource& source, LoadedPackage& package, size_t index, const PresetDoc& edited, std::string* error) {
    if (index >= package.config.presets.size() || index >= package.presets.size()) {
        if (error) *error = "no such preset";
        return false;
    }
    if (package.config.presets[index].factory) {
        if (error) *error = "a factory preset stays as it is: save a copy";
        return false;
    }
    PresetDoc doc = edited;
    doc.id = package.config.presets[index].id;
    if (!source.write(package.config.presets[index].path, toBytes(serializePreset(doc)), error)) return false;
    package.presets[index] = std::move(doc);
    return true;
}

bool savePresetAsNew(IFileSource& source, LoadedPackage& package, const PresetDoc& base, std::string_view name, size_t& newIndex,
                     std::string* error, const std::string& folder) {
    std::string clean;
    if (!domain::normalizePresetName(name, clean)) {
        if (error) *error = "the name must be 1 to 64 printable characters";
        return false;
    }
    if (package.config.presets.size() >= package.limits.maxPresets) {
        if (error) *error = "too many presets";
        return false;
    }
    PresetDoc doc = base;
    doc.id = makePresetId(clean, package, source, folder);
    doc.name = clean;
    PresetRef ref{doc.id, "presets/" + (folder.empty() ? std::string() : folder + "/") + doc.id + ".json", folder, false};
    std::string why;
    if (!validatePackagePath(ref.path, package.limits.maxPathLength, &why)) {
        if (error) *error = ref.path + ": " + why;
        return false;
    }

    std::vector<uint8_t> configBytes;
    if (!readPackageFile(source, package.limits, "config.json", package.limits.maxJsonBytes, configBytes, error)) return false;
    std::string configText;
    try {
        if (!addPresetToConfig(std::string_view(reinterpret_cast<const char*>(configBytes.data()), configBytes.size()), ref, configText, error)) return false;
    } catch (const std::exception& e) {
        if (error) *error = std::string("config.json: ") + e.what();
        return false;
    }
    if (!source.write(ref.path, toBytes(serializePreset(doc)), error)) return false;
    if (!source.write("config.json", toBytes(configText), error)) return false;

    package.config.presets.push_back(ref);
    package.presets.push_back(std::move(doc));
    newIndex = package.presets.size() - 1;
    return true;
}

}  // namespace jamzero::config
