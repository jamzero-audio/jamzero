#include "audionode/guitar/effect_table.hpp"

#include <algorithm>
#include <cstring>

namespace audionode::guitar {

namespace {

const EffectInfo kCore[static_cast<int>(CoreEffect::Count)] = {
    {"trim", "Input trim", false, EffectNeeds::Nothing, 1, {{"Level", "dB", -24.0f, 24.0f, 1.0f}}},
    {"gate", "Noise gate", true, EffectNeeds::Nothing, 2, {{"Threshold", "dB", -100.0f, 0.0f, 1.0f}, {"Release", "ms", 10.0f, 1000.0f, 10.0f}}},
    {"amp", "Amp", true, EffectNeeds::Model, 0, {}},
    {"cab", "Cabinet", true, EffectNeeds::Cabinet, 0, {}},
    {"eq", "EQ", true, EffectNeeds::Nothing, 3, {{"Low", "dB", -18.0f, 18.0f, 1.0f}, {"Mid", "dB", -18.0f, 18.0f, 1.0f}, {"High", "dB", -18.0f, 18.0f, 1.0f}}},
    {"output", "Output level", false, EffectNeeds::Nothing, 1, {{"Level", "dB", -60.0f, 12.0f, 1.0f}}},
};

// Parameter order must match the effect classes (PitchEffect::Param, DelayEffect::Param)
const EffectInfo kStages[static_cast<int>(dsp::StageType::Count)] = {
    {"", "Add effect", false, EffectNeeds::Nothing, 0, {}},
    {"pitch", "Pitch", true, EffectNeeds::Nothing, 5,
     {{"Interval 1", "st", -24.0f, 24.0f, 1.0f, "interval_1", 12.0f},
      {"Level 1", "%", 0.0f, 100.0f, 5.0f, "level_1", 50.0f},
      {"Interval 2", "st", -24.0f, 24.0f, 1.0f, "interval_2", -12.0f},
      {"Level 2", "%", 0.0f, 100.0f, 5.0f, "level_2", 0.0f},
      {"Dry", "%", 0.0f, 100.0f, 5.0f, "dry", 100.0f}}},
    {"delay_digital", "Digital delay", true, EffectNeeds::Nothing, 4,
     {{"Time", "ms", 20.0f, 1000.0f, 10.0f, "time_ms", 380.0f},
      {"Repeats", "%", 0.0f, 95.0f, 5.0f, "repeats", 35.0f},
      {"Level", "%", 0.0f, 100.0f, 5.0f, "level", 35.0f},
      {"Tone", "%", 0.0f, 100.0f, 5.0f, "tone", 70.0f}}},
    {"delay_analog", "Analog delay", true, EffectNeeds::Nothing, 5,
     {{"Time", "ms", 20.0f, 600.0f, 10.0f, "time_ms", 320.0f},
      {"Repeats", "%", 0.0f, 95.0f, 5.0f, "repeats", 40.0f},
      {"Level", "%", 0.0f, 100.0f, 5.0f, "level", 35.0f},
      {"Tone", "%", 0.0f, 100.0f, 5.0f, "tone", 40.0f},
      {"Wobble", "%", 0.0f, 100.0f, 5.0f, "wobble", 30.0f}}},
    {"delay_tape", "Tape delay", true, EffectNeeds::Nothing, 5,
     {{"Time", "ms", 20.0f, 800.0f, 10.0f, "time_ms", 400.0f},
      {"Repeats", "%", 0.0f, 95.0f, 5.0f, "repeats", 45.0f},
      {"Level", "%", 0.0f, 100.0f, 5.0f, "level", 35.0f},
      {"Tone", "%", 0.0f, 100.0f, 5.0f, "tone", 50.0f},
      {"Wow/flutter", "%", 0.0f, 100.0f, 5.0f, "wow_flutter", 30.0f}}},
};

bool validCore(CoreEffect e) noexcept { return e >= CoreEffect::Trim && e < CoreEffect::Count; }

StageList& zone(GuitarPreset& p, EntryKind kind) noexcept { return kind == EntryKind::PreStage || kind == EntryKind::AddPre ? p.pre : p.post; }

// The row `effect` of the layout, or a Core/Trim row when it does not exist
EffectEntry entryAt(const GuitarPreset& p, int effect, bool* exists = nullptr) {
    const std::vector<EffectEntry> layout = effectLayout(p);
    if (exists) *exists = effect >= 0 && effect < static_cast<int>(layout.size());
    return effect >= 0 && effect < static_cast<int>(layout.size()) ? layout[static_cast<size_t>(effect)] : EffectEntry{EntryKind::Core, -1};  // -1 = no such row
}

bool isStage(EntryKind k) noexcept { return k == EntryKind::PreStage || k == EntryKind::PostStage; }

StageSettings* stageOf(GuitarPreset& p, const EffectEntry& e) noexcept {
    if (!isStage(e.kind)) return nullptr;
    StageList& list = zone(p, e.kind);
    return e.index >= 0 && e.index < list.count ? &list.items[static_cast<size_t>(e.index)] : nullptr;
}

const StageSettings* stageOf(const GuitarPreset& p, const EffectEntry& e) noexcept {
    if (!isStage(e.kind)) return nullptr;
    const StageList& list = e.kind == EntryKind::PreStage ? p.pre : p.post;
    return e.index >= 0 && e.index < list.count ? &list.items[static_cast<size_t>(e.index)] : nullptr;
}

}  // namespace

const EffectInfo& coreInfo(CoreEffect effect) noexcept { return kCore[validCore(effect) ? static_cast<int>(effect) : 0]; }

int coreEffectFromId(std::string_view id) noexcept {
    for (int i = 0; i < static_cast<int>(CoreEffect::Count); ++i) {
        if (id == kCore[i].id) return i;
    }
    return -1;
}

bool coreEnabled(const GuitarPreset& p, CoreEffect effect) noexcept {
    switch (effect) {
        case CoreEffect::Gate: return p.gateEnabled;
        case CoreEffect::Amp: return p.ampEnabled;
        case CoreEffect::Cab: return p.cabEnabled;
        case CoreEffect::Eq: return p.eqEnabled;
        default: return true;  // trim and output are always in the chain
    }
}

void setCoreEnabled(GuitarPreset& p, CoreEffect effect, bool enabled) noexcept {
    switch (effect) {
        case CoreEffect::Gate: p.gateEnabled = enabled; break;
        case CoreEffect::Amp: p.ampEnabled = enabled; break;
        case CoreEffect::Cab: p.cabEnabled = enabled; break;
        case CoreEffect::Eq: p.eqEnabled = enabled; break;
        default: break;
    }
}

float coreParam(const GuitarPreset& p, CoreEffect effect, int param) noexcept {
    if (!validCore(effect) || param < 0 || param >= kCore[static_cast<int>(effect)].paramCount) return 0.0f;
    switch (effect) {
        case CoreEffect::Trim: return p.inputTrimDb;
        case CoreEffect::Gate: return param == 0 ? p.gate.thresholdDb : p.gate.releaseMs;
        case CoreEffect::Eq: return p.eq[static_cast<size_t>(param)].gainDb;
        case CoreEffect::Output: return p.outputGainDb;
        default: return 0.0f;
    }
}

void setCoreParam(GuitarPreset& p, CoreEffect effect, int param, float value) noexcept {
    if (!validCore(effect) || param < 0 || param >= kCore[static_cast<int>(effect)].paramCount) return;
    switch (effect) {
        case CoreEffect::Trim: p.inputTrimDb = value; break;
        case CoreEffect::Gate:
            if (param == 0) p.gate.thresholdDb = value;
            else p.gate.releaseMs = value;
            break;
        case CoreEffect::Eq: p.eq[static_cast<size_t>(param)].gainDb = value; break;
        case CoreEffect::Output: p.outputGainDb = value; break;
        default: break;
    }
}

const EffectInfo& stageTypeInfo(dsp::StageType type) noexcept {
    return kStages[type < dsp::StageType::Count ? static_cast<int>(type) : 0];
}

dsp::StageType stageTypeFromId(std::string_view id) noexcept {
    for (int i = 1; i < static_cast<int>(dsp::StageType::Count); ++i) {
        if (id == kStages[i].id) return static_cast<dsp::StageType>(i);
    }
    return dsp::StageType::None;
}

StageSettings defaultStage(dsp::StageType type) noexcept {
    StageSettings s;
    s.type = type;
    const EffectInfo& info = stageTypeInfo(type);
    for (int i = 0; i < info.paramCount; ++i) s.params[static_cast<size_t>(i)] = info.params[i].def;
    return s;
}

bool appendStage(StageList& list, const StageSettings& stage) noexcept {
    if (stage.type == dsp::StageType::None || list.count >= kMaxStagesPerZone) return false;
    list.items[static_cast<size_t>(list.count++)] = stage;
    return true;
}

void removeStage(StageList& list, int index) noexcept {
    if (index < 0 || index >= list.count) return;
    for (int i = index; i + 1 < list.count; ++i) list.items[static_cast<size_t>(i)] = list.items[static_cast<size_t>(i) + 1];
    list.items[static_cast<size_t>(--list.count)] = StageSettings{};
}

std::vector<EffectEntry> effectLayout(const GuitarPreset& p) {
    std::vector<EffectEntry> out;
    auto core = [&](CoreEffect e) { out.push_back({EntryKind::Core, static_cast<int>(e)}); };
    core(CoreEffect::Trim);
    core(CoreEffect::Gate);
    for (int i = 0; i < p.pre.count; ++i) out.push_back({EntryKind::PreStage, i});
    if (p.pre.count < kMaxStagesPerZone) out.push_back({EntryKind::AddPre, 0});
    core(CoreEffect::Amp);
    core(CoreEffect::Cab);
    core(CoreEffect::Eq);
    for (int i = 0; i < p.post.count; ++i) out.push_back({EntryKind::PostStage, i});
    if (p.post.count < kMaxStagesPerZone) out.push_back({EntryKind::AddPost, 0});
    core(CoreEffect::Output);
    return out;
}

bool effectIsSlot(const GuitarPreset& p, int effect) {
    const EffectEntry e = entryAt(p, effect);
    return e.kind != EntryKind::Core;
}

const EffectInfo& effectInfo(const GuitarPreset& p, int effect) {
    bool exists = false;
    const EffectEntry e = entryAt(p, effect, &exists);
    if (!exists) return kStages[0];
    if (e.kind == EntryKind::Core) return coreInfo(static_cast<CoreEffect>(e.index));
    return stageTypeInfo(effectType(p, effect));
}

dsp::StageType effectType(const GuitarPreset& p, int effect) {
    const EffectEntry e = entryAt(p, effect);
    const StageSettings* s = stageOf(p, e);
    return s ? s->type : dsp::StageType::None;
}

bool effectEnabled(const GuitarPreset& p, int effect) {
    const EffectEntry e = entryAt(p, effect);
    if (e.kind == EntryKind::Core) return e.index >= 0 && coreEnabled(p, static_cast<CoreEffect>(e.index));
    const StageSettings* s = stageOf(p, e);
    return s && s->enabled;
}

void setEffectEnabled(GuitarPreset& p, int effect, bool enabled) {
    const EffectEntry e = entryAt(p, effect);
    if (e.kind == EntryKind::Core) {
        if (e.index >= 0) setCoreEnabled(p, static_cast<CoreEffect>(e.index), enabled);
    } else if (StageSettings* s = stageOf(p, e)) {
        s->enabled = enabled;
    }
}

float effectParam(const GuitarPreset& p, int effect, int param) {
    const EffectEntry e = entryAt(p, effect);
    if (e.kind == EntryKind::Core) return e.index >= 0 ? coreParam(p, static_cast<CoreEffect>(e.index), param) : 0.0f;
    const StageSettings* s = stageOf(p, e);
    if (!s || param < 0 || param >= stageTypeInfo(s->type).paramCount) return 0.0f;
    return s->params[static_cast<size_t>(param)];
}

void setEffectParam(GuitarPreset& p, int effect, int param, float value) {
    const EffectEntry e = entryAt(p, effect);
    if (e.kind == EntryKind::Core) {
        if (e.index >= 0) setCoreParam(p, static_cast<CoreEffect>(e.index), param, value);
        return;
    }
    StageSettings* s = stageOf(p, e);
    if (s && param >= 0 && param < stageTypeInfo(s->type).paramCount) s->params[static_cast<size_t>(param)] = value;
}

bool setEffectType(GuitarPreset& p, int effect, dsp::StageType type) {
    if (type >= dsp::StageType::Count) return false;
    const EffectEntry e = entryAt(p, effect);
    if (e.kind == EntryKind::AddPre || e.kind == EntryKind::AddPost) {
        if (type == dsp::StageType::None) return true;
        return appendStage(zone(p, e.kind), defaultStage(type));
    }
    StageSettings* s = stageOf(p, e);
    if (!s) return false;
    if (type == dsp::StageType::None) {
        removeStage(zone(p, e.kind), e.index);
    } else if (s->type != type) {
        *s = defaultStage(type);
    }
    return true;
}

}  // namespace audionode::guitar
