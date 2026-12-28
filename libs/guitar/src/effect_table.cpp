#include "jamzero/guitar/effect_table.hpp"

#include <algorithm>
#include <cstring>

#include "fir_amp.hpp"

namespace jamzero::guitar {

namespace {

const char* const kOffOn[] = {"Off", "On"};
const char* const kMainsLabels[] = {"50 Hz", "60 Hz"};
const char* const kWaveLabels[] = {"Sine", "Square"};
// Order of dsp::DelayEffect::kNotes
const char* const kNoteLabels[] = {"Off", "1/2", "1/4 dotted", "1/4", "1/4 triplet", "1/8 dotted", "1/8", "1/8 triplet", "1/16 dotted", "1/16", "1/16 triplet"};
const char* const kTransistorLabels[] = {"Germanium", "Silicon"};
const char* const kPhaserLabels[] = {"Script", "Block"};  // the two versions of the pedal, by their logo

const EffectInfo kCore[static_cast<int>(CoreEffect::Count)] = {
    {"trim", "Input trim", false, EffectNeeds::Nothing, 1, {{"Level", "dB", -24.0f, 24.0f, 1.0f, "level"}}},
    // The noise block: the noise reduction (on by default), then the hard gate when it is on
    {"gate", "Noise reduction", true, EffectNeeds::Nothing, 5,
     {{"Reduction", "", 0.0f, 10.0f, 0.5f, "reduction", 6.0f},
      {"Hard gate", "", 0.0f, 1.0f, 1.0f, "hard_gate", 0.0f, kOffOn},
      {"Threshold", "dB", -100.0f, 0.0f, 1.0f, "threshold", -60.0f},
      {"Release", "ms", 10.0f, 1000.0f, 10.0f, "release", 60.0f},
      {"Mains", "", 0.0f, 1.0f, 1.0f, "mains", 0.0f, kMainsLabels}},
     3},
    {"amp", "Amp", true, EffectNeeds::Model, 0, {}},
    {"cab", "Cabinet", true, EffectNeeds::Cabinet, 0, {}},
    {"eq", "EQ", true, EffectNeeds::Nothing, 3,
     {{"Low", "dB", -18.0f, 18.0f, 1.0f, "low"}, {"Mid", "dB", -18.0f, 18.0f, 1.0f, "mid"}, {"High", "dB", -18.0f, 18.0f, 1.0f, "high"}}},
    {"output", "Output level", false, EffectNeeds::Nothing, 1, {{"Level", "dB", -60.0f, 12.0f, 1.0f, "level"}}},
};

// Parameter order must match the effect classes (PitchEffect::Param, DelayEffect specific parameters then DelayEffect::Common)
// Note divisions of a sequencer step, in the order of dsp::PitchSequencerEffect::kDivisions
const char* const kDivisionLabels[] = {"1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"};

const EffectInfo kStages[static_cast<int>(dsp::StageType::Count)] = {
    {"", "Add effect", false, EffectNeeds::Nothing, 0, {}},
    {"pitch", "Pitch", true, EffectNeeds::Nothing, 5,
     {{"Interval 1", "st", -24.0f, 24.0f, 1.0f, "interval_1", 12.0f},
      {"Level 1", "%", 0.0f, 100.0f, 5.0f, "level_1", 50.0f},
      {"Interval 2", "st", -24.0f, 24.0f, 1.0f, "interval_2", -12.0f},
      {"Level 2", "%", 0.0f, 100.0f, 5.0f, "level_2", 0.0f},
      {"Dry", "%", 0.0f, 100.0f, 5.0f, "dry", 100.0f}}},
    {"delay_single", "Single delay", true, EffectNeeds::Nothing, 17,
     {{"Note", "", 0.0f, 10.0f, 1.0f, "note", 0.0f, kNoteLabels},
      {"Tempo", "BPM", 40.0f, 300.0f, 1.0f, "tempo", 120.0f},
      {"Time", "ms", 20.0f, 1000.0f, 10.0f, "time_ms", 380.0f},
      {"Feedback", "%", 0.0f, 95.0f, 5.0f, "feedback", 35.0f},
      {"Mix", "%", 0.0f, 100.0f, 5.0f, "mix", 35.0f},
      {"Width", "%", 0.0f, 100.0f, 5.0f, "width", 0.0f},
      {"Low cut", "Hz", 20.0f, 2000.0f, 10.0f, "low_cut", 80.0f},
      {"High cut", "Hz", 1000.0f, 20000.0f, 250.0f, "high_cut", 7000.0f},
      {"Modulation", "%", 0.0f, 100.0f, 5.0f, "modulation", 0.0f},
      {"Flutter", "%", 0.0f, 100.0f, 5.0f, "flutter", 0.0f},
      {"Flutter rate", "%", 0.0f, 100.0f, 5.0f, "flutter_rate", 50.0f},
      {"Grit", "%", 0.0f, 100.0f, 5.0f, "grit", 0.0f},
      {"Ducking", "%", 0.0f, 100.0f, 5.0f, "ducking", 0.0f},
      {"Swell", "%", 0.0f, 100.0f, 5.0f, "swell", 0.0f},
      {"Reverse", "%", 0.0f, 100.0f, 5.0f, "reverse", 0.0f},
      {"Infinity", "", 0.0f, 1.0f, 1.0f, "infinity", 0.0f},
      {"Freeze", "", 0.0f, 1.0f, 1.0f, "freeze", 0.0f}}},
    {"delay_dual", "Dual delay", true, EffectNeeds::Nothing, 22,
     {{"Note 1", "", 0.0f, 10.0f, 1.0f, "note_1", 0.0f, kNoteLabels},
      {"Note 2", "", 0.0f, 10.0f, 1.0f, "note_2", 0.0f, kNoteLabels},
      {"Tempo", "BPM", 40.0f, 300.0f, 1.0f, "tempo", 120.0f},
      {"Time 1", "ms", 20.0f, 1000.0f, 10.0f, "time_1_ms", 380.0f},
      {"Time 2", "ms", 20.0f, 1000.0f, 10.0f, "time_2_ms", 570.0f},
      {"Feedback 1", "%", 0.0f, 95.0f, 5.0f, "feedback_1", 35.0f},
      {"Feedback 2", "%", 0.0f, 95.0f, 5.0f, "feedback_2", 35.0f},
      {"Cross feedback", "%", 0.0f, 95.0f, 5.0f, "cross_feedback", 20.0f},
      {"Balance", "%", 0.0f, 100.0f, 5.0f, "balance", 50.0f},
      {"Mix", "%", 0.0f, 100.0f, 5.0f, "mix", 35.0f},
      {"Width", "%", 0.0f, 100.0f, 5.0f, "width", 0.0f},
      {"Low cut", "Hz", 20.0f, 2000.0f, 10.0f, "low_cut", 80.0f},
      {"High cut", "Hz", 1000.0f, 20000.0f, 250.0f, "high_cut", 7000.0f},
      {"Modulation", "%", 0.0f, 100.0f, 5.0f, "modulation", 0.0f},
      {"Flutter", "%", 0.0f, 100.0f, 5.0f, "flutter", 0.0f},
      {"Flutter rate", "%", 0.0f, 100.0f, 5.0f, "flutter_rate", 50.0f},
      {"Grit", "%", 0.0f, 100.0f, 5.0f, "grit", 0.0f},
      {"Ducking", "%", 0.0f, 100.0f, 5.0f, "ducking", 0.0f},
      {"Swell", "%", 0.0f, 100.0f, 5.0f, "swell", 0.0f},
      {"Reverse", "%", 0.0f, 100.0f, 5.0f, "reverse", 0.0f},
      {"Infinity", "", 0.0f, 1.0f, 1.0f, "infinity", 0.0f},
      {"Freeze", "", 0.0f, 1.0f, 1.0f, "freeze", 0.0f}}},
    {"delay_twotap", "TwoTap delay", true, EffectNeeds::Nothing, 18,
     {{"Note", "", 0.0f, 10.0f, 1.0f, "note", 0.0f, kNoteLabels},
      {"Tempo", "BPM", 40.0f, 300.0f, 1.0f, "tempo", 120.0f},
      {"Time", "ms", 20.0f, 1000.0f, 10.0f, "time_ms", 480.0f},
      {"Tap 2", "%", 25.0f, 100.0f, 1.0f, "tap_2", 75.0f},
      {"Feedback", "%", 0.0f, 95.0f, 5.0f, "feedback", 35.0f},
      {"Mix", "%", 0.0f, 100.0f, 5.0f, "mix", 35.0f},
      {"Width", "%", 0.0f, 100.0f, 5.0f, "width", 0.0f},
      {"Low cut", "Hz", 20.0f, 2000.0f, 10.0f, "low_cut", 80.0f},
      {"High cut", "Hz", 1000.0f, 20000.0f, 250.0f, "high_cut", 7000.0f},
      {"Modulation", "%", 0.0f, 100.0f, 5.0f, "modulation", 0.0f},
      {"Flutter", "%", 0.0f, 100.0f, 5.0f, "flutter", 0.0f},
      {"Flutter rate", "%", 0.0f, 100.0f, 5.0f, "flutter_rate", 50.0f},
      {"Grit", "%", 0.0f, 100.0f, 5.0f, "grit", 0.0f},
      {"Ducking", "%", 0.0f, 100.0f, 5.0f, "ducking", 0.0f},
      {"Swell", "%", 0.0f, 100.0f, 5.0f, "swell", 0.0f},
      {"Reverse", "%", 0.0f, 100.0f, 5.0f, "reverse", 0.0f},
      {"Infinity", "", 0.0f, 1.0f, 1.0f, "infinity", 0.0f},
      {"Freeze", "", 0.0f, 1.0f, 1.0f, "freeze", 0.0f}}},
    {"delay_serial", "Serial TwoTap delay", true, EffectNeeds::Nothing, 21,
     {{"Note", "", 0.0f, 10.0f, 1.0f, "note", 0.0f, kNoteLabels},
      {"Tempo", "BPM", 40.0f, 300.0f, 1.0f, "tempo", 120.0f},
      {"Time", "ms", 20.0f, 1000.0f, 10.0f, "time_ms", 400.0f},
      {"Tap 2", "%", 25.0f, 100.0f, 1.0f, "tap_2", 75.0f},
      {"Serial time", "%", 25.0f, 100.0f, 1.0f, "serial_time", 50.0f},
      {"Feedback", "%", 0.0f, 95.0f, 5.0f, "feedback", 30.0f},
      {"Serial feedback", "%", 0.0f, 95.0f, 5.0f, "serial_feedback", 30.0f},
      {"Mix", "%", 0.0f, 100.0f, 5.0f, "mix", 35.0f},
      {"Serial mix", "%", 0.0f, 100.0f, 5.0f, "serial_mix", 30.0f},
      {"Width", "%", 0.0f, 100.0f, 5.0f, "width", 0.0f},
      {"Low cut", "Hz", 20.0f, 2000.0f, 10.0f, "low_cut", 80.0f},
      {"High cut", "Hz", 1000.0f, 20000.0f, 250.0f, "high_cut", 7000.0f},
      {"Modulation", "%", 0.0f, 100.0f, 5.0f, "modulation", 0.0f},
      {"Flutter", "%", 0.0f, 100.0f, 5.0f, "flutter", 0.0f},
      {"Flutter rate", "%", 0.0f, 100.0f, 5.0f, "flutter_rate", 50.0f},
      {"Grit", "%", 0.0f, 100.0f, 5.0f, "grit", 0.0f},
      {"Ducking", "%", 0.0f, 100.0f, 5.0f, "ducking", 0.0f},
      {"Swell", "%", 0.0f, 100.0f, 5.0f, "swell", 0.0f},
      {"Reverse", "%", 0.0f, 100.0f, 5.0f, "reverse", 0.0f},
      {"Infinity", "", 0.0f, 1.0f, 1.0f, "infinity", 0.0f},
      {"Freeze", "", 0.0f, 1.0f, 1.0f, "freeze", 0.0f}}},
    {"delay_rhythm", "Rhythm delay", true, EffectNeeds::Nothing, 24,
     {{"Note", "", 0.0f, 10.0f, 1.0f, "note", 0.0f, kNoteLabels},
      {"Tempo", "BPM", 40.0f, 300.0f, 1.0f, "tempo", 120.0f},
      {"Time", "ms", 20.0f, 1000.0f, 10.0f, "time_ms", 500.0f},
      {"Tap 2", "%", 25.0f, 100.0f, 1.0f, "tap_2", 75.0f},
      {"Tap 3", "%", 25.0f, 100.0f, 1.0f, "tap_3", 50.0f},
      {"Tap 4", "%", 25.0f, 100.0f, 1.0f, "tap_4", 25.0f},
      {"Volume 1", "%", 0.0f, 100.0f, 5.0f, "volume_1", 100.0f},
      {"Volume 2", "%", 0.0f, 100.0f, 5.0f, "volume_2", 70.0f},
      {"Volume 3", "%", 0.0f, 100.0f, 5.0f, "volume_3", 50.0f},
      {"Volume 4", "%", 0.0f, 100.0f, 5.0f, "volume_4", 35.0f},
      {"Feedback", "%", 0.0f, 95.0f, 5.0f, "feedback", 30.0f},
      {"Mix", "%", 0.0f, 100.0f, 5.0f, "mix", 35.0f},
      {"Width", "%", 0.0f, 100.0f, 5.0f, "width", 0.0f},
      {"Low cut", "Hz", 20.0f, 2000.0f, 10.0f, "low_cut", 80.0f},
      {"High cut", "Hz", 1000.0f, 20000.0f, 250.0f, "high_cut", 7000.0f},
      {"Modulation", "%", 0.0f, 100.0f, 5.0f, "modulation", 0.0f},
      {"Flutter", "%", 0.0f, 100.0f, 5.0f, "flutter", 0.0f},
      {"Flutter rate", "%", 0.0f, 100.0f, 5.0f, "flutter_rate", 50.0f},
      {"Grit", "%", 0.0f, 100.0f, 5.0f, "grit", 0.0f},
      {"Ducking", "%", 0.0f, 100.0f, 5.0f, "ducking", 0.0f},
      {"Swell", "%", 0.0f, 100.0f, 5.0f, "swell", 0.0f},
      {"Reverse", "%", 0.0f, 100.0f, 5.0f, "reverse", 0.0f},
      {"Infinity", "", 0.0f, 1.0f, 1.0f, "infinity", 0.0f},
      {"Freeze", "", 0.0f, 1.0f, 1.0f, "freeze", 0.0f}}},
    {"fuzz_maker", "Fuzz Maker", true, EffectNeeds::Nothing, 7,
     {{"Volume", "", 0.0f, 10.0f, 0.1f, "volume", 6.0f},
      {"Gate", "", 0.0f, 10.0f, 0.1f, "gate", 0.0f},
      {"Comp", "", 0.0f, 10.0f, 0.1f, "comp", 5.0f},
      {"Drive", "", 0.0f, 10.0f, 0.1f, "drive", 5.0f},
      {"Stab", "", 0.0f, 10.0f, 0.1f, "stab", 3.7f},
      {"Input", "dB", -24.0f, 24.0f, 1.0f, "input_db", 0.0f},
      {"Output", "dB", -36.0f, 12.0f, 1.0f, "output_db", -12.0f}}},
    // The motp sequencer; its default pattern is the octave riff of Map of the Problematique (16ths, restarting every bar)
    {"pitch_sequencer", "Pitch sequencer", true, EffectNeeds::Nothing, 21,
     {{"Tempo", "BPM", 40.0f, 300.0f, 1.0f, "tempo", 120.0f},
      {"Division", "", 0.0f, 5.0f, 1.0f, "division", 3.0f, kDivisionLabels},
      {"Steps", "", 1.0f, 16.0f, 1.0f, "steps", 16.0f},
      {"Glide", "ms", 1.0f, 200.0f, 1.0f, "glide_ms", 1.0f},
      {"Mix", "%", 0.0f, 100.0f, 5.0f, "mix", 55.0f},
      {"Step 1", "st", -24.0f, 24.0f, 1.0f, "step_1", -12.0f},
      {"Step 2", "st", -24.0f, 24.0f, 1.0f, "step_2", 0.0f},
      {"Step 3", "st", -24.0f, 24.0f, 1.0f, "step_3", 12.0f},
      {"Step 4", "st", -24.0f, 24.0f, 1.0f, "step_4", 0.0f},
      {"Step 5", "st", -24.0f, 24.0f, 1.0f, "step_5", 12.0f},
      {"Step 6", "st", -24.0f, 24.0f, 1.0f, "step_6", 0.0f},
      {"Step 7", "st", -24.0f, 24.0f, 1.0f, "step_7", -12.0f},
      {"Step 8", "st", -24.0f, 24.0f, 1.0f, "step_8", 0.0f},
      {"Step 9", "st", -24.0f, 24.0f, 1.0f, "step_9", 12.0f},
      {"Step 10", "st", -24.0f, 24.0f, 1.0f, "step_10", 0.0f},
      {"Step 11", "st", -24.0f, 24.0f, 1.0f, "step_11", 12.0f},
      {"Step 12", "st", -24.0f, 24.0f, 1.0f, "step_12", 0.0f},
      {"Step 13", "st", -24.0f, 24.0f, 1.0f, "step_13", -12.0f},
      {"Step 14", "st", -24.0f, 24.0f, 1.0f, "step_14", 0.0f},
      {"Step 15", "st", -24.0f, 24.0f, 1.0f, "step_15", 12.0f},
      {"Step 16", "st", -24.0f, 24.0f, 1.0f, "step_16", 0.0f}}},
    // Order of dsp::ReverbEffect::ReverbParam and AmbienceParam
    {"reverb", "Reverb", true, EffectNeeds::Nothing, 8,
     {{"Mix", "%", 0.0f, 100.0f, 5.0f, "mix", 30.0f},
      {"Decay", "s", 0.2f, 20.0f, 0.1f, "decay_s", 2.2f},
      {"Size", "%", 0.0f, 100.0f, 5.0f, "size", 60.0f},
      {"Pre-delay", "ms", 0.0f, 200.0f, 1.0f, "pre_delay_ms", 20.0f},
      {"Width", "%", 0.0f, 100.0f, 5.0f, "width", 100.0f},
      {"High cut", "Hz", 1000.0f, 20000.0f, 250.0f, "high_cut", 6000.0f},
      {"Low cut", "Hz", 20.0f, 1000.0f, 10.0f, "low_cut", 100.0f},
      {"Modulation", "%", 0.0f, 100.0f, 5.0f, "modulation", 30.0f}}},
    {"ambience", "Ambience", true, EffectNeeds::Nothing, 6,
     {{"Mix", "%", 0.0f, 100.0f, 5.0f, "mix", 30.0f},
      {"Size", "%", 0.0f, 100.0f, 5.0f, "size", 40.0f},
      {"Pre-delay", "ms", 0.0f, 200.0f, 1.0f, "pre_delay_ms", 0.0f},
      {"Width", "%", 0.0f, 100.0f, 5.0f, "width", 100.0f},
      {"High cut", "Hz", 1000.0f, 20000.0f, 250.0f, "high_cut", 8000.0f},
      {"Low cut", "Hz", 20.0f, 1000.0f, 10.0f, "low_cut", 100.0f}}},
    // Order of dsp::SpringReverbEffect::Param
    {"spring", "Spring reverb", true, EffectNeeds::Nothing, 7,
     {{"Mix", "%", 0.0f, 100.0f, 5.0f, "mix", 30.0f},
      {"Decay", "s", 0.5f, 6.0f, 0.1f, "decay_s", 2.5f},
      {"Dwell", "", 0.0f, 10.0f, 0.1f, "dwell", 5.0f},
      {"Size", "%", 0.0f, 100.0f, 5.0f, "size", 50.0f},
      {"Dispersion", "%", 0.0f, 100.0f, 5.0f, "dispersion", 50.0f},
      {"Width", "%", 0.0f, 100.0f, 5.0f, "width", 100.0f},
      {"Low cut", "Hz", 20.0f, 1000.0f, 10.0f, "low_cut", 150.0f}}},
    // Order of dsp::CompressorEffect::Param
    {"compressor", "Compressor", true, EffectNeeds::Nothing, 4,
     {{"Intensity", "", 0.0f, 10.0f, 0.1f, "intensity", 5.0f},
      {"Attack", "", 0.0f, 10.0f, 0.1f, "attack", 5.0f},
      {"Volume", "dB", -24.0f, 12.0f, 1.0f, "volume_db", 0.0f},
      {"Mix", "%", 0.0f, 100.0f, 5.0f, "mix", 100.0f}}},
    // Order of dsp::TrebleBoosterEffect::Param
    {"treble_booster", "Treble booster", true, EffectNeeds::Nothing, 5,
     {{"Boost", "", 0.0f, 10.0f, 0.1f, "boost", 6.0f},
      {"Tone", "", 0.0f, 10.0f, 0.1f, "tone", 5.0f},
      {"Volume", "dB", -24.0f, 12.0f, 1.0f, "volume_db", 0.0f},
      {"Transistors", "", 0.0f, 1.0f, 1.0f, "transistors", 0.0f, kTransistorLabels},
      {"Bias", "", 0.0f, 10.0f, 0.1f, "bias", 5.0f}}},
    // Order of dsp::PhaserEffect::Param
    {"phaser_90", "Phaser 90", true, EffectNeeds::Nothing, 3,
     {{"Speed", "", 0.0f, 10.0f, 0.1f, "speed", 4.0f}, {"Version", "", 0.0f, 1.0f, 1.0f, "version", 1.0f, kPhaserLabels},
      {"Bias", "", 0.0f, 10.0f, 0.1f, "bias", 7.0f}}},
    // Order of dsp::ChorusEffect::Param
    {"chorus", "Chorus", true, EffectNeeds::Nothing, 3,
     {{"Speed", "", 0.0f, 10.0f, 0.1f, "speed", 4.0f},
      {"Depth", "", 0.0f, 10.0f, 0.1f, "depth", 5.0f},
      {"Mix", "%", 0.0f, 100.0f, 5.0f, "mix", 50.0f}}},
    // Order of dsp::TremoloEffect::Param
    {"tremolo", "Tremolo", true, EffectNeeds::Nothing, 3,
     {{"Speed", "", 0.0f, 10.0f, 0.1f, "speed", 6.0f},
      {"Depth", "", 0.0f, 10.0f, 0.1f, "depth", 6.0f},
      {"Wave", "", 0.0f, 1.0f, 1.0f, "wave", 0.0f, kWaveLabels}}},
    // Order of dsp::CentaurEffect::Param
    {"centaur", "Centaur", true, EffectNeeds::Nothing, 3,
     {{"Gain", "", 0.0f, 10.0f, 0.1f, "gain", 4.0f},
      {"Treble", "", 0.0f, 10.0f, 0.1f, "treble", 5.0f},
      {"Output", "", 0.0f, 10.0f, 0.1f, "output", 2.5f}}},
    // Order of dsp::EqualizerEffect::Param; the cuts are off at their ends
    {"equalizer", "Equalizer", true, EffectNeeds::Nothing, 7,
     {{"Low", "dB", -15.0f, 15.0f, 0.5f, "low_db", 0.0f},
      {"Mid", "dB", -15.0f, 15.0f, 0.5f, "mid_db", 0.0f},
      {"High", "dB", -15.0f, 15.0f, 0.5f, "high_db", 0.0f},
      {"Volume", "dB", -24.0f, 12.0f, 1.0f, "volume_db", 0.0f},
      {"Mid frequency", "Hz", 200.0f, 5000.0f, 50.0f, "mid_hz", 800.0f},
      {"Low cut", "Hz", 20.0f, 500.0f, 10.0f, "low_cut", 20.0f},
      {"High cut", "Hz", 1000.0f, 20000.0f, 250.0f, "high_cut", 20000.0f}}},
    // Order of dsp::ScreamerEffect::Param, for both
    {"screamer", "Screamer", true, EffectNeeds::Nothing, 3,
     {{"Drive", "", 0.0f, 10.0f, 0.1f, "drive", 4.0f}, {"Tone", "", 0.0f, 10.0f, 0.1f, "tone", 5.0f}, {"Level", "", 0.0f, 10.0f, 0.1f, "level", 6.0f}}},
    {"super_drive", "Super drive", true, EffectNeeds::Nothing, 3,
     {{"Drive", "", 0.0f, 10.0f, 0.1f, "drive", 4.0f}, {"Tone", "", 0.0f, 10.0f, 0.1f, "tone", 5.0f}, {"Level", "", 0.0f, 10.0f, 0.1f, "level", 4.0f}}},
    // Order of dsp::BigFuzzEffect::Param
    {"big_fuzz", "Big fuzz", true, EffectNeeds::Nothing, 3,
     {{"Sustain", "", 0.0f, 10.0f, 0.1f, "sustain", 6.0f}, {"Tone", "", 0.0f, 10.0f, 0.1f, "tone", 5.0f}, {"Volume", "", 0.0f, 10.0f, 0.1f, "volume", 3.0f}}},
    // Order of dsp::RoundFuzzEffect::Param
    {"round_fuzz", "Round fuzz", true, EffectNeeds::Nothing, 4,
     {{"Fuzz", "", 0.0f, 10.0f, 0.1f, "fuzz", 8.0f},
      {"Volume", "", 0.0f, 10.0f, 0.1f, "volume", 5.0f},
      {"Transistors", "", 0.0f, 1.0f, 1.0f, "transistors", 0.0f, kTransistorLabels},
      {"Bias", "", 0.0f, 10.0f, 0.1f, "bias", 5.0f}}},
    // Order of dsp::DelayEffect::CrystalParam; its reverse is the share of the crystal in the echoes
    {"delay_crystal", "Crystal delay", true, EffectNeeds::Nothing, 20,
     {{"Note", "", 0.0f, 10.0f, 1.0f, "note", 0.0f, kNoteLabels},
      {"Tempo", "BPM", 40.0f, 300.0f, 1.0f, "tempo", 120.0f},
      {"Time", "ms", 20.0f, 1000.0f, 10.0f, "time_ms", 500.0f},
      {"Tap 2", "%", 25.0f, 100.0f, 1.0f, "tap_2", 75.0f},
      {"Pitch 1", "st", -24.0f, 24.0f, 1.0f, "pitch_1", 12.0f},
      {"Pitch 2", "st", -24.0f, 24.0f, 1.0f, "pitch_2", 12.0f},
      {"Feedback", "%", 0.0f, 95.0f, 5.0f, "feedback", 50.0f},
      {"Mix", "%", 0.0f, 100.0f, 5.0f, "mix", 35.0f},
      {"Width", "%", 0.0f, 100.0f, 5.0f, "width", 0.0f},
      {"Low cut", "Hz", 20.0f, 2000.0f, 10.0f, "low_cut", 80.0f},
      {"High cut", "Hz", 1000.0f, 20000.0f, 250.0f, "high_cut", 7000.0f},
      {"Modulation", "%", 0.0f, 100.0f, 5.0f, "modulation", 0.0f},
      {"Flutter", "%", 0.0f, 100.0f, 5.0f, "flutter", 0.0f},
      {"Flutter rate", "%", 0.0f, 100.0f, 5.0f, "flutter_rate", 50.0f},
      {"Grit", "%", 0.0f, 100.0f, 5.0f, "grit", 0.0f},
      {"Ducking", "%", 0.0f, 100.0f, 5.0f, "ducking", 0.0f},
      {"Swell", "%", 0.0f, 100.0f, 5.0f, "swell", 0.0f},
      {"Reverse", "%", 0.0f, 100.0f, 5.0f, "reverse", 100.0f},
      {"Infinity", "", 0.0f, 1.0f, 1.0f, "infinity", 0.0f},
      {"Freeze", "", 0.0f, 1.0f, 1.0f, "freeze", 0.0f}}},
    // Order of dsp::RemyDriveEffect::Param
    {"remy_drive", "Remy drive", true, EffectNeeds::Nothing, 3,
     {{"Distortion", "", 0.0f, 10.0f, 0.1f, "distortion", 5.0f}, {"Filter", "", 0.0f, 10.0f, 0.1f, "filter", 3.0f}, {"Volume", "", 0.0f, 10.0f, 0.1f, "volume", 4.5f}}},
    // Order of dsp::SynthSequencerEffect::Param; the same default pattern as the pitch sequencer
    {"synth_sequencer", "Synth sequencer", true, EffectNeeds::Nothing, 27,
     {{"Tempo", "BPM", 40.0f, 300.0f, 1.0f, "tempo", 125.0f},
      {"Division", "", 0.0f, 5.0f, 1.0f, "division", 3.0f, kDivisionLabels},
      {"Steps", "", 1.0f, 16.0f, 1.0f, "steps", 16.0f},
      {"Synth", "%", 0.0f, 100.0f, 5.0f, "synth", 100.0f},
      {"Snap", "", 0.0f, 10.0f, 0.5f, "snap", 2.2f},
      {"Resonance", "", 0.0f, 10.0f, 0.5f, "resonance", 4.0f},
      {"Cutoff", "Hz", 100.0f, 12000.0f, 50.0f, "cutoff", 8350.0f},
      {"Decay", "ms", 5.0f, 2000.0f, 5.0f, "decay_ms", 80.0f},
      {"Fat", "", 0.0f, 10.0f, 0.5f, "fat", 0.0f},
      {"Punch", "", 0.0f, 10.0f, 0.5f, "punch", 0.0f},
      {"Octaves", "dB", -12.0f, 12.0f, 0.5f, "octaves_db", 6.0f},
      {"Step 1", "st", -24.0f, 24.0f, 1.0f, "step_1", -12.0f},
      {"Step 2", "st", -24.0f, 24.0f, 1.0f, "step_2", 0.0f},
      {"Step 3", "st", -24.0f, 24.0f, 1.0f, "step_3", 12.0f},
      {"Step 4", "st", -24.0f, 24.0f, 1.0f, "step_4", 0.0f},
      {"Step 5", "st", -24.0f, 24.0f, 1.0f, "step_5", 12.0f},
      {"Step 6", "st", -24.0f, 24.0f, 1.0f, "step_6", 0.0f},
      {"Step 7", "st", -24.0f, 24.0f, 1.0f, "step_7", -12.0f},
      {"Step 8", "st", -24.0f, 24.0f, 1.0f, "step_8", 0.0f},
      {"Step 9", "st", -24.0f, 24.0f, 1.0f, "step_9", 12.0f},
      {"Step 10", "st", -24.0f, 24.0f, 1.0f, "step_10", 0.0f},
      {"Step 11", "st", -24.0f, 24.0f, 1.0f, "step_11", 12.0f},
      {"Step 12", "st", -24.0f, 24.0f, 1.0f, "step_12", 0.0f},
      {"Step 13", "st", -24.0f, 24.0f, 1.0f, "step_13", -12.0f},
      {"Step 14", "st", -24.0f, 24.0f, 1.0f, "step_14", 0.0f},
      {"Step 15", "st", -24.0f, 24.0f, 1.0f, "step_15", 12.0f},
      {"Step 16", "st", -24.0f, 24.0f, 1.0f, "step_16", 0.0f}}},
    // Order of dsp::Metal2Effect::Param
    {"metal_2", "Metal 2", true, EffectNeeds::Nothing, 6,
     {{"Distortion", "", 0.0f, 10.0f, 0.1f, "distortion", 5.0f}, {"Low", "", 0.0f, 10.0f, 0.1f, "low", 5.0f}, {"Mid", "", 0.0f, 10.0f, 0.1f, "mid", 5.0f},
      {"Mid freq", "", 0.0f, 10.0f, 0.1f, "mid_freq", 5.0f}, {"High", "", 0.0f, 10.0f, 0.1f, "high", 5.0f}, {"Level", "", 0.0f, 10.0f, 0.1f, "level", 5.0f}}},
    // Order of dsp::MorningDriveEffect::Param
    {"morning_drive", "Morning Drive", true, EffectNeeds::Nothing, 5,
     {{"Drive", "", 0.0f, 10.0f, 0.1f, "drive", 4.0f}, {"Tone", "", 0.0f, 10.0f, 0.1f, "tone", 5.0f}, {"Volume", "", 0.0f, 10.0f, 0.1f, "volume", 3.3f},
      {"High gain", "", 0.0f, 1.0f, 1.0f, "high_gain", 0.0f, kOffOn}, {"High cut", "", 0.0f, 1.0f, 1.0f, "high_cut", 0.0f, kOffOn}}},
    // Order of dsp::SpreadEffect::Param
    {"spread", "Stereo spread", true, EffectNeeds::Nothing, 3,
     {{"Width", "%", 0.0f, 100.0f, 5.0f, "width", 60.0f},
      {"Tilt", "%", -100.0f, 100.0f, 5.0f, "tilt", 50.0f},
      {"Low cut", "Hz", 50.0f, 2000.0f, 50.0f, "low_cut", 1200.0f}}},
};

// The amp row with the knobs of the one kind of model that has some
EffectInfo makeAmpKnobs() {
    EffectInfo info = kCore[static_cast<int>(CoreEffect::Amp)];
    info.paramCount = std::min(firAmpKnobCount(), kMaxEffectParams);
    for (int i = 0; i < info.paramCount; ++i) {
        const ModelParamInfo& k = firAmpKnobInfo(i);
        info.params[i] = {k.name, k.unit, k.min, k.max, k.step, k.key, 0.0f};
    }
    info.mainParams = kFirAmpMainKnobs;
    return info;
}

// Parameter count of a fixed stage for this preset (the amp has the knobs of its model)
int coreParamCount(const GuitarPreset& p, CoreEffect e) noexcept {
    if (e == CoreEffect::Amp) return std::clamp(p.amp.count, 0, ampKnobsInfo().paramCount);
    return kCore[static_cast<int>(e)].paramCount;
}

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

const EffectInfo& ampKnobsInfo() noexcept {
    static const EffectInfo info = makeAmpKnobs();
    return info;
}

int coreEffectFromId(std::string_view id) noexcept {
    for (int i = 0; i < static_cast<int>(CoreEffect::Count); ++i) {
        if (id == kCore[i].id) return i;
    }
    return -1;
}

bool coreEnabled(const GuitarPreset& p, CoreEffect effect) noexcept {
    switch (effect) {
        case CoreEffect::Gate: return p.noiseEnabled;
        case CoreEffect::Amp: return p.ampEnabled;
        case CoreEffect::Cab: return p.cabEnabled;
        case CoreEffect::Eq: return p.eqEnabled;
        default: return true;  // trim and output are always in the chain
    }
}

void setCoreEnabled(GuitarPreset& p, CoreEffect effect, bool enabled) noexcept {
    switch (effect) {
        case CoreEffect::Gate: p.noiseEnabled = enabled; break;
        case CoreEffect::Amp: p.ampEnabled = enabled; break;
        case CoreEffect::Cab: p.cabEnabled = enabled; break;
        case CoreEffect::Eq: p.eqEnabled = enabled; break;
        default: break;
    }
}

float coreParam(const GuitarPreset& p, CoreEffect effect, int param) noexcept {
    if (!validCore(effect) || param < 0 || param >= coreParamCount(p, effect)) return 0.0f;
    switch (effect) {
        case CoreEffect::Trim: return p.inputTrimDb;
        case CoreEffect::Amp: return p.amp.values[static_cast<size_t>(param)];
        case CoreEffect::Gate:
            switch (param) {
                case 0: return p.noise.reduction;
                case 1: return p.gateEnabled ? 1.0f : 0.0f;
                case 2: return p.gate.thresholdDb;
                case 3: return p.gate.releaseMs;
                default: return p.noise.mainsHz >= 55.0f ? 1.0f : 0.0f;
            }
        case CoreEffect::Eq: return p.eq[static_cast<size_t>(param)].gainDb;
        case CoreEffect::Output: return p.outputGainDb;
        default: return 0.0f;
    }
}

void setCoreParam(GuitarPreset& p, CoreEffect effect, int param, float value) noexcept {
    if (!validCore(effect) || param < 0 || param >= coreParamCount(p, effect)) return;
    switch (effect) {
        case CoreEffect::Trim: p.inputTrimDb = value; break;
        case CoreEffect::Amp: p.amp.values[static_cast<size_t>(param)] = value; break;
        case CoreEffect::Gate:
            switch (param) {
                case 0: p.noise.reduction = value; break;
                case 1: p.gateEnabled = value >= 0.5f; break;
                case 2: p.gate.thresholdDb = value; break;
                case 3: p.gate.releaseMs = value; break;
                default: p.noise.mainsHz = value >= 0.5f ? 60.0f : 50.0f; break;
            }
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
        if (id == kStages[i].id) return dsp::stageTypeBuilt(static_cast<dsp::StageType>(i)) ? static_cast<dsp::StageType>(i) : dsp::StageType::None;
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
    if (e.kind == EntryKind::Core) {
        const auto core = static_cast<CoreEffect>(e.index);
        return core == CoreEffect::Amp && p.amp.count > 0 ? ampKnobsInfo() : coreInfo(core);
    }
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

namespace {

constexpr int kDelayCommonParams = 11;  // the character block every delay kind ends with

const std::vector<StageCategory> kCategories = {{"drive", "Drive"}, {"delay", "Delay"}, {"pitch", "Pitch"}, {"reverb", "Reverb"}, {"modulation", "Mod"}, {"dynamics", "Dyn"}, {"eq", "EQ"}};

// Row of the stage at `index` of a zone, in effectLayout()
int rowOf(const GuitarPreset& p, EntryKind kind, int index) {
    const std::vector<EffectEntry> layout = effectLayout(p);
    for (size_t r = 0; r < layout.size(); ++r) {
        if (layout[r].kind == kind && layout[r].index == index) return static_cast<int>(r);
    }
    return -1;
}

}  // namespace

const std::vector<StageCategory>& stageCategories() noexcept { return kCategories; }

const StageCategory& stageCategory(dsp::StageType type) noexcept {
    switch (type) {
        case dsp::StageType::FuzzMaker:
        case dsp::StageType::TrebleBooster:
        case dsp::StageType::Screamer:
        case dsp::StageType::SuperDrive:
        case dsp::StageType::BigFuzz:
        case dsp::StageType::RoundFuzz:
        case dsp::StageType::RemyDrive:
        case dsp::StageType::Metal2:
        case dsp::StageType::MorningDrive:
        case dsp::StageType::Centaur: return kCategories[0];
        case dsp::StageType::DelaySingle:
        case dsp::StageType::DelayDual:
        case dsp::StageType::DelayTwoTap:
        case dsp::StageType::DelaySerial:
        case dsp::StageType::DelayRhythm:
        case dsp::StageType::DelayCrystal: return kCategories[1];
        case dsp::StageType::Reverb:
        case dsp::StageType::Ambience:
        case dsp::StageType::Spring: return kCategories[3];
        case dsp::StageType::Compressor: return kCategories[5];
        case dsp::StageType::Equalizer: return kCategories[6];
        case dsp::StageType::Phaser90:
        case dsp::StageType::Chorus:
        case dsp::StageType::Tremolo:
        case dsp::StageType::Spread: return kCategories[4];
        default: return kCategories[2];
    }
}

const char* stageModelName(dsp::StageType type) noexcept {
    switch (type) {
        case dsp::StageType::Pitch: return "Pitch shifter";
        case dsp::StageType::DelaySingle: return "Single";
        case dsp::StageType::DelayDual: return "Dual";
        case dsp::StageType::DelayTwoTap: return "TwoTap";
        case dsp::StageType::DelaySerial: return "Serial TwoTap";
        case dsp::StageType::DelayRhythm: return "Rhythm";
        case dsp::StageType::DelayCrystal: return "Crystal";
        case dsp::StageType::FuzzMaker: return "Fuzz Maker";
        case dsp::StageType::PitchSequencer: return "Sequencer";
        case dsp::StageType::Reverb: return "Reverb";
        case dsp::StageType::Ambience: return "Ambience";
        case dsp::StageType::Spring: return "Spring";
        case dsp::StageType::Compressor: return "Compressor";
        case dsp::StageType::TrebleBooster: return "Treble Booster";
        case dsp::StageType::Phaser90: return "Phaser 90";
        case dsp::StageType::Chorus: return "Chorus";
        case dsp::StageType::Tremolo: return "Tremolo";
        case dsp::StageType::Spread: return "Stereo Spread";
        case dsp::StageType::Centaur: return "Centaur";
        case dsp::StageType::Equalizer: return "Equalizer";
        case dsp::StageType::Screamer: return "Screamer";
        case dsp::StageType::SuperDrive: return "Super Drive";
        case dsp::StageType::BigFuzz: return "Big Fuzz";
        case dsp::StageType::RoundFuzz: return "Round Fuzz";
        case dsp::StageType::RemyDrive: return "Remy Drive";
        case dsp::StageType::Metal2: return "Metal 2";
        case dsp::StageType::MorningDrive: return "Morning Drive";
        case dsp::StageType::SynthSequencer: return "Synth Sequencer";
        default: return "";
    }
}

int stageMainParams(dsp::StageType type) noexcept {
    switch (type) {
        case dsp::StageType::DelaySingle:
        case dsp::StageType::DelayDual:
        case dsp::StageType::DelayTwoTap:
        case dsp::StageType::DelaySerial:
        case dsp::StageType::DelayRhythm:
        case dsp::StageType::DelayCrystal: return stageTypeInfo(type).paramCount - kDelayCommonParams;  // the kind's own; the character block on request
        case dsp::StageType::FuzzMaker: return 5;  // the five knobs; the levels on request
        case dsp::StageType::Reverb: return 5;       // mix, decay, size, pre-delay, width; the cuts and modulation on request
        case dsp::StageType::Ambience: return 4;     // mix, size, pre-delay, width; the cuts on request
        case dsp::StageType::Spring: return 5;       // mix, decay, dwell, size, dispersion; width and low cut on request
        case dsp::StageType::Compressor: return 3;   // intensity, attack, volume; the mix on request
        case dsp::StageType::Equalizer: return 4;    // three bands and the volume; the middle's frequency and the cuts on request
        case dsp::StageType::Chorus:                 // speed and depth; the mix on request
        case dsp::StageType::Tremolo: return 2;      // speed and depth; the wave on request
        case dsp::StageType::TrebleBooster: return 3;  // boost, tone, volume; the transistor and its bias on request
        case dsp::StageType::MorningDrive: return 3;   // drive, tone, volume; the two switches on request
        case dsp::StageType::RoundFuzz: return 2;    // fuzz and volume; the transistors on request
        case dsp::StageType::Phaser90: return 1;     // the speed, as on the pedal; the version on request
        default: return 0;
    }
}

bool stageSteps(dsp::StageType type, int& countParam, int& firstStep) noexcept {
    if (type != dsp::StageType::PitchSequencer && type != dsp::StageType::SynthSequencer) return false;
    countParam = 2;                                             // kSteps of both sequencers
    firstStep = type == dsp::StageType::PitchSequencer ? 5 : 11;  // their kFirstStep
    return true;
}

int stageTempoParam(dsp::StageType type) noexcept {
    const EffectInfo& info = stageTypeInfo(type);
    for (int i = 0; i < info.paramCount; ++i) {
        if (std::string_view(info.params[i].key) == "tempo") return i;
    }
    return -1;
}

void shareTempo(GuitarPreset& p, int effect) {
    const int own = stageTempoParam(effectType(p, effect));
    if (own < 0) return;
    const int rows = static_cast<int>(effectLayout(p).size());
    for (int e = 0; e < rows; ++e) {
        const int other = e == effect ? -1 : stageTempoParam(effectType(p, e));
        if (other < 0) continue;
        setEffectParam(p, effect, own, effectParam(p, e, other));
        return;
    }
}

int moveStage(GuitarPreset& p, int effect, int delta) {
    const EffectEntry e = entryAt(p, effect);
    if ((delta != 1 && delta != -1) || (e.kind != EntryKind::PreStage && e.kind != EntryKind::PostStage)) return -1;
    StageList& own = zone(p, e.kind);
    const int target = e.index + delta;
    if (target >= 0 && target < own.count) {
        std::swap(own.items[static_cast<size_t>(e.index)], own.items[static_cast<size_t>(target)]);
        return rowOf(p, e.kind, target);
    }
    // Across the amp: the last stage before it becomes the first after it, and the other way round
    const bool toPost = e.kind == EntryKind::PreStage && delta == 1;
    const bool toPre = e.kind == EntryKind::PostStage && delta == -1;
    if (!toPost && !toPre) return -1;
    StageList& other = toPost ? p.post : p.pre;
    if (other.count >= kMaxStagesPerZone) return -1;
    const StageSettings moved = own.items[static_cast<size_t>(e.index)];
    removeStage(own, e.index);
    if (toPost) {
        for (int i = other.count; i > 0; --i) other.items[static_cast<size_t>(i)] = other.items[static_cast<size_t>(i - 1)];
        other.items[0] = moved;
        ++other.count;
        return rowOf(p, EntryKind::PostStage, 0);
    }
    appendStage(other, moved);
    return rowOf(p, EntryKind::PreStage, other.count - 1);
}

}  // namespace jamzero::guitar
