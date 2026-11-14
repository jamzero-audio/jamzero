#pragma once

#include "audionode/guitar/guitar_chain.hpp"

namespace audionode::guitar {

// One adjustable value of an effect, as a control surface shows it
struct EffectParamInfo {
    const char* name;
    const char* unit;
    float min;
    float max;
    float step;
};

// What an effect needs from the preset to be switched on
enum class EffectNeeds : uint8_t { Nothing, Model, Cabinet };

constexpr int kMaxEffectParams = 4;

struct EffectInfo {
    const char* id;
    const char* name;
    bool toggleable;
    EffectNeeds needs;
    int paramCount;
    EffectParamInfo params[kMaxEffectParams];
};

// The effects of the guitar chain in signal order. New effects (delay and reverb types) are added here with their parameters;
// the commands, the device state and the screens are driven by this table.
int effectCount() noexcept;
const EffectInfo& effectInfo(int effect) noexcept;

bool effectEnabled(const GuitarPreset& preset, int effect) noexcept;
void setEffectEnabled(GuitarPreset& preset, int effect, bool enabled) noexcept;
float effectParam(const GuitarPreset& preset, int effect, int param) noexcept;
void setEffectParam(GuitarPreset& preset, int effect, int param, float value) noexcept;

}  // namespace audionode::guitar
