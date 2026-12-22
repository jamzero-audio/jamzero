#pragma once

#include <string_view>
#include <vector>

#include "jamzero/guitar/guitar_chain.hpp"

namespace jamzero::guitar {

// One adjustable value of an effect, as a control surface shows it
struct EffectParamInfo {
    const char* name;
    const char* unit;
    float min;
    float max;
    float step;
    const char* key = "";  // stable name: the preset file's for stages and amp knobs, the control protocol's for every parameter
    float def = 0.0f;      // value of a new stage
    const char* const* labels = nullptr;  // names of the values min, min + step, ... (a choice such as a note division); null = a number
};

// What an effect needs from the preset to be switched on
enum class EffectNeeds : uint8_t { Nothing, Model, Cabinet };

constexpr int kMaxEffectParams = dsp::kMaxStageParams;

struct EffectInfo {
    const char* id;
    const char* name;
    bool toggleable;
    EffectNeeds needs;
    int paramCount;
    EffectParamInfo params[kMaxEffectParams];
    int mainParams = 0;  // a control surface shows this many first and the rest on request (0 = no such split)
};

// What an effect does and what it takes after, in words (effect_notes.cpp); empty for an unknown id
struct EffectNotes {
    const char* description = "";
    const char* inspiredBy = "";  // the pedal or sound it is modelled on or takes after; empty = our own design
};
EffectNotes effectNotes(const char* effectId) noexcept;
// What a parameter does; empty when nothing is written about it
const char* paramNote(const char* effectId, const char* key) noexcept;

// The fixed stages of the chain; the stages around the amp are free (see StageType)
enum class CoreEffect : int { Trim, Gate, Amp, Cab, Eq, Output, Count };

const EffectInfo& coreInfo(CoreEffect effect) noexcept;
// The amp row of a preset whose model has knobs: the knobs with their keys in the preset file (`def` is not used: a knob
// the preset does not set takes the value of the model file)
const EffectInfo& ampKnobsInfo() noexcept;
// -1 when the id is not a core effect
int coreEffectFromId(std::string_view id) noexcept;
bool coreEnabled(const GuitarPreset& preset, CoreEffect effect) noexcept;
void setCoreEnabled(GuitarPreset& preset, CoreEffect effect, bool enabled) noexcept;
float coreParam(const GuitarPreset& preset, CoreEffect effect, int param) noexcept;
void setCoreParam(GuitarPreset& preset, CoreEffect effect, int param, float value) noexcept;

// Stage types: the selectable effects with their parameters (None is the empty stage)
const EffectInfo& stageTypeInfo(dsp::StageType type) noexcept;
// None for an unknown id or ""
dsp::StageType stageTypeFromId(std::string_view id) noexcept;
// A stage of `type` with the default values of its parameters
StageSettings defaultStage(dsp::StageType type) noexcept;
// The family a stage type belongs to, as a control surface groups them (and colours them): Drive, Delay, Pitch
struct StageCategory {
    const char* id;    // "drive", "delay", "pitch"
    const char* name;  // "Drive"
};
// The categories in the order a control surface lists them
const std::vector<StageCategory>& stageCategories() noexcept;
const StageCategory& stageCategory(dsp::StageType type) noexcept;
// The name of a type inside its category: "Dual" for the Dual delay, "Fuzz Maker"
const char* stageModelName(dsp::StageType type) noexcept;
// How many parameters a control surface shows first (the rest on request); 0 = all of them
int stageMainParams(dsp::StageType type) noexcept;
// A type whose last parameters are a list of steps sets how many are used with one of its parameters (the sequencer's Steps):
// true with that parameter and the first step; a control surface shows only the used steps
bool stageSteps(dsp::StageType type, int& countParam, int& firstStep) noexcept;

// A preset has one tempo: the parameter "tempo" of every stage that has one (the node keeps them equal); -1 for a type without
int stageTempoParam(dsp::StageType type) noexcept;

// Adds a stage at the end of a zone; false when the zone is full or the type is None
bool appendStage(StageList& list, const StageSettings& stage) noexcept;
void removeStage(StageList& list, int index) noexcept;

// What one row of the effects list is
enum class EntryKind : uint8_t { Core, PreStage, PostStage, AddPre, AddPost };
struct EffectEntry {
    EntryKind kind = EntryKind::Core;
    int index = 0;  // CoreEffect for Core, position in the zone for stages
};

// The rows of a preset in signal order: trim, gate, pre stages, [add], amp, cab, EQ, post stages, [add], output.
// The "add" rows exist while their zone has room.
std::vector<EffectEntry> effectLayout(const GuitarPreset& preset);

// Row accessors; `effect` indexes effectLayout(). Rows that do not exist read as empty.
bool effectIsSlot(const GuitarPreset& preset, int effect);
const EffectInfo& effectInfo(const GuitarPreset& preset, int effect);
dsp::StageType effectType(const GuitarPreset& preset, int effect);
bool effectEnabled(const GuitarPreset& preset, int effect);
void setEffectEnabled(GuitarPreset& preset, int effect, bool enabled);
float effectParam(const GuitarPreset& preset, int effect, int param);
void setEffectParam(GuitarPreset& preset, int effect, int param, float value);
// Puts a stage of `type` on a stage row (None removes it) or on an "add" row (None does nothing); false for any other row
bool setEffectType(GuitarPreset& preset, int effect, dsp::StageType type);
// Gives the stage of row `effect` the tempo the other stages of the preset already have, if any
void shareTempo(GuitarPreset& preset, int effect);
// Moves the stage of row `effect` one place towards the input (delta -1) or the output (+1). The first stage after the amp moves
// to the end of the zone before it and the last one before the amp to the start of the zone after it, when that zone has room.
// Returns the row the stage is on afterwards, or -1 when it cannot move (not a stage, already at an end, the other zone full).
int moveStage(GuitarPreset& preset, int effect, int delta);

}  // namespace jamzero::guitar
