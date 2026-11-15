#include "audionode/guitar/effect_table.hpp"

namespace audionode::guitar {

namespace {

enum Effect { kTrim, kGate, kWhammy, kAmp, kCab, kEq, kOutput, kEffectCount };

const EffectInfo kEffects[kEffectCount] = {
    {"trim", "Input trim", false, EffectNeeds::Nothing, 1, {{"Level", "dB", -24.0f, 24.0f, 1.0f}}},
    {"gate", "Noise gate", true, EffectNeeds::Nothing, 2, {{"Threshold", "dB", -100.0f, 0.0f, 1.0f}, {"Release", "ms", 10.0f, 1000.0f, 10.0f}}},
    {"whammy", "Whammy", true, EffectNeeds::Nothing, 2, {{"Interval", "st", -24.0f, 24.0f, 1.0f}, {"Mix", "%", 0.0f, 100.0f, 5.0f}}},
    {"amp", "Amp", true, EffectNeeds::Model, 0, {}},
    {"cab", "Cabinet", true, EffectNeeds::Cabinet, 0, {}},
    {"eq", "EQ", true, EffectNeeds::Nothing, 3, {{"Low", "dB", -18.0f, 18.0f, 1.0f}, {"Mid", "dB", -18.0f, 18.0f, 1.0f}, {"High", "dB", -18.0f, 18.0f, 1.0f}}},
    {"output", "Output level", false, EffectNeeds::Nothing, 1, {{"Level", "dB", -60.0f, 12.0f, 1.0f}}},
};

bool valid(int effect) noexcept { return effect >= 0 && effect < kEffectCount; }
bool validParam(int effect, int param) noexcept { return valid(effect) && param >= 0 && param < kEffects[effect].paramCount; }

}  // namespace

int effectCount() noexcept { return kEffectCount; }

const EffectInfo& effectInfo(int effect) noexcept { return kEffects[valid(effect) ? effect : 0]; }

bool effectEnabled(const GuitarPreset& p, int effect) noexcept {
    switch (effect) {
        case kGate: return p.gateEnabled;
        case kWhammy: return p.whammyEnabled;
        case kAmp: return p.ampEnabled;
        case kCab: return p.cabEnabled;
        case kEq: return p.eqEnabled;
        default: return true;  // trim and output are always in the chain
    }
}

void setEffectEnabled(GuitarPreset& p, int effect, bool enabled) noexcept {
    switch (effect) {
        case kGate: p.gateEnabled = enabled; break;
        case kWhammy: p.whammyEnabled = enabled; break;
        case kAmp: p.ampEnabled = enabled; break;
        case kCab: p.cabEnabled = enabled; break;
        case kEq: p.eqEnabled = enabled; break;
        default: break;
    }
}

float effectParam(const GuitarPreset& p, int effect, int param) noexcept {
    if (!validParam(effect, param)) return 0.0f;
    switch (effect) {
        case kTrim: return p.inputTrimDb;
        case kGate: return param == 0 ? p.gate.thresholdDb : p.gate.releaseMs;
        case kWhammy:
            if (param == 0) return p.whammy.semitones;
            return p.whammy.mix * 100.0f;
        case kEq: return p.eq[static_cast<size_t>(param)].gainDb;
        case kOutput: return p.outputGainDb;
        default: return 0.0f;
    }
}

void setEffectParam(GuitarPreset& p, int effect, int param, float value) noexcept {
    if (!validParam(effect, param)) return;
    switch (effect) {
        case kTrim: p.inputTrimDb = value; break;
        case kGate:
            if (param == 0) p.gate.thresholdDb = value;
            else p.gate.releaseMs = value;
            break;
        case kWhammy:
            if (param == 0) p.whammy.semitones = value;
            else p.whammy.mix = value * 0.01f;
            break;
        case kEq: p.eq[static_cast<size_t>(param)].gainDb = value; break;
        case kOutput: p.outputGainDb = value; break;
        default: break;
    }
}

}  // namespace audionode::guitar
