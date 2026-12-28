#include <cstring>

#include "jamzero/guitar/effect_table.hpp"

// What every effect and parameter does, in words: for a person or a program that picks and sets effects without hearing them.
// The names of real products only say what an effect was modelled on or takes after; they are their owners' trademarks.

namespace jamzero::guitar {

namespace {

struct Note {
    const char* id;
    EffectNotes notes;
};

const Note kNotes[] = {
    // The fixed stages, in the order of the chain
    {"trim", {"Level of the guitar before everything else. Lower it when a hot pickup overdrives what follows.", ""}},
    {"gate", {"Noise reduction at the start of the chain: takes away mains hum and hiss while the guitar is quiet, without turning the level down. "
              "An optional hard gate mutes what is under a threshold, for high gain.", ""}},
    {"amp", {"The guitar amplifier: a neural capture (NAM) or an amp profile, chosen among the model files. Only an amp profile has knobs.", ""}},
    {"cab", {"The loudspeaker cabinet and its microphone, as an impulse response file. Leave it out when the amp's file already holds a cabinet.", ""}},
    {"eq", {"Three-band equalizer after the amp and the cabinet, for the final tone.", ""}},
    {"output", {"Level of the preset at the end of the chain. Use it to make presets equally loud; it does not change the distortion.", ""}},

    // Drive
    {"fuzz_maker", {"Wild fuzz with one silicon and two germanium transistors, from thick fuzz to gated, sputtering and self-oscillating sounds. "
                    "It can whistle with no input. Its knobs depend on each other: move them in small steps. Best first in the chain.", "Z.Vex Fuzz Factory"}},
    {"treble_booster", {"One-transistor booster of the sixties that pushes the highs and mids into an amp already breaking up, for a cutting lead sound. "
                        "Best first in the chain, before a crunchy amp.", "Dallas Rangemaster"}},
    {"centaur", {"Transparent overdrive that mixes the clean sound with a soft clipped one. At low gain it is a clean boost with a slight mid push; "
                 "good before an amp already breaking up.", "Klon Centaur"}},
    {"screamer", {"Smooth overdrive with a mid hump and less bass. Low drive and high level tighten a high-gain amp; more drive gives a singing "
                  "blues lead.", "Ibanez TS808 Tube Screamer"}},
    {"super_drive", {"Overdrive with a mid hump and asymmetrical clipping: a little rougher and more open than the Screamer, with more gain.",
                     "Boss SD-1 Super OverDrive"}},
    {"big_fuzz", {"Thick fuzz with very long sustain and scooped mids, for walls of sound and singing leads. It brings up noise: keep the noise "
                  "reduction on.", "Electro-Harmonix Big Muff Pi"}},
    {"round_fuzz", {"Two-transistor fuzz of the sixties, warm and woolly in germanium, brighter and harder in silicon. Follows the picking. "
                    "Best first in the chain.", "Dallas Arbiter Fuzz Face"}},
    {"remy_drive", {"Hard-clipping distortion, from gritty overdrive to a thick, almost fuzzy sound, with a filter that darkens it.", "ProCo RAT"}},
    {"metal_2", {"High-gain distortion with tight lows and its own low, high and sweepable mid controls, for metal. It can be the whole preamp: try it "
                 "without an amp model, into a cabinet.", "Boss MT-2 Metal Zone"}},
    {"morning_drive", {"Open, low-gain overdrive that keeps the character of the guitar and the amp, from a clean boost to light crunch; its High gain switch "
                       "goes further. Good always on, or before an amp that already breaks up.", "JHS Morning Glory"}},

    // Delay
    {"delay_single", {"One echo that repeats. The plain delay, for slapback, lead echo or, with width, ping-pong.", ""}},
    {"delay_dual", {"Two delay lines with their own times and feedbacks that can feed each other, for wide or interlocking echoes.", ""}},
    {"delay_twotap", {"Two echoes read from one line, the second at a fraction of the time, for a dotted or galloping rhythm.", ""}},
    {"delay_serial", {"Two echoes, the first feeding a second delay line, for dense repeats that thicken into an ambience.", ""}},
    {"delay_rhythm", {"Four echoes with their own places and volumes, to build a rhythmic pattern.", ""}},
    {"delay_crystal", {"Echoes played backwards and transposed inside the loop, so each repeat climbs (or falls) by the interval again: shimmering, "
                       "crystalline pads.", "Kemper Profiler Crystal Delay"}},

    // Pitch
    {"pitch", {"Two transposed voices beside the dry sound, up to two octaves each way, for octaves, harmonies or a whole guitar tuned down. "
               "Best before the drive and the amp; single notes and power chords track best.", "DigiTech Whammy"}},
    {"pitch_sequencer", {"Transposes the guitar by a pattern of up to 16 steps in time with a tempo: hold a note and it plays a riff. "
                         "The default pattern jumps between octaves.", "The octave riff of Muse's Map of the Problematique"}},
    {"synth_sequencer", {"The pitch sequencer played through synth voices with a resonant filter and an envelope, for pulsing synth arpeggios from "
                         "held notes or chords.", "The intro of Muse's Map of the Problematique"}},

    // Reverb
    {"reverb", {"General reverb, from a room to a very long hall. Best last, after the amp.", ""}},
    {"ambience", {"Short room with early reflections: gives space and depth without an audible tail. Best last, after the amp.", ""}},
    {"spring", {"Spring reverb with its dripping, metallic chirps, as in vintage amps: surf, country, blues.", "The spring tanks of vintage guitar amps"}},

    // Modulation, dynamics, EQ
    {"phaser_90", {"Four-stage phaser with one knob: slow for a gentle swirl on leads, fast for a rotating speaker feel.", "MXR Phase 90"}},
    {"chorus", {"Chorus: a slightly detuned copy that thickens clean sounds, wide in stereo. With the mix at 100% it is a vibrato.", ""}},
    {"tremolo", {"Tremolo: the level goes up and down regularly, smoothly or in chops. Not tied to the tempo.", ""}},
    {"spread", {"Stereo spread: a different tone on each side, as two amps or two microphones would give. No echo, no movement, nothing lost in mono. "
                "After the amp: before it the two sides become one again.", ""}},
    {"compressor", {"Evens out the level: longer sustain and steadier picking, for clean funk, country or leads. Before a drive it raises the noise.", ""}},
    {"equalizer", {"Three-band equalizer to place anywhere: before the amp it shapes how it distorts, after it the final tone. "
                   "With only the volume raised it is a clean boost.", ""}},
};

struct ParamNote {
    const char* effect;  // "" = every effect that has the key and no line of its own
    const char* key;
    const char* text;
};

// Lines of an effect win over the shared ones
const ParamNote kParamNotes[] = {
    {"trim", "level", "Gain applied to the guitar input"},
    {"output", "level", "Level of the whole preset"},
    {"gate", "reduction", "How much hum and hiss are taken away between notes; 0 = off"},
    {"gate", "hard_gate", "Also mutes the guitar under the threshold"},
    {"gate", "threshold", "Hard gate: the level under which it closes"},
    {"gate", "release", "Hard gate: how long it takes to close"},
    {"gate", "mains", "Frequency of the mains whose hum is cancelled: 50 Hz in Europe, 60 Hz in North America"},
    {"eq", "low", "Bass"},
    {"eq", "mid", "Middle"},
    {"eq", "high", "Treble"},

    {"amp", "gain", "Amount of distortion"},
    {"amp", "bass", "Bass, 0 = as profiled"},
    {"amp", "middle", "Middle, 0 = as profiled"},
    {"amp", "treble", "Treble, 0 = as profiled"},
    {"amp", "presence", "Highest treble, 0 = as profiled"},
    {"amp", "volume", "Level of the amp, without a change of the distortion"},
    {"amp", "definition", "Less bass and more treble into the distortion: up for a tight, precise sound, down for a thick, vintage one"},
    {"amp", "clarity", "Distorts lows and highs apart, so chords stay readable; 0 = off"},
    {"amp", "power_sagging", "A softer, more dynamic power stage: notes must be played louder to reach full drive"},
    {"amp", "pick", "Strength of the pick attack: up is sharper, down is softer, 0 = as profiled"},
    {"amp", "compressor", "Compression of the amp; 0 = off"},
    {"amp", "tube_shape", "Knee of the saturation: low is soft and gradual, high is hard clipping"},
    {"amp", "tube_bias", "Asymmetry of the saturation: adds even harmonics"},
    {"amp", "direct_mix", "Undistorted signal mixed into the distorted one, for more attack and definition"},
    {"amp", "clean_sense", "Input sensitivity for clean sounds: evens their level with the distorted ones"},
    {"amp", "distorted_sense", "Input sensitivity for distorted sounds"},
    {"amp", "noise_gate", "The amp profile's own noise reduction; from 1 it replaces the one at the start of the chain"},
    {"amp", "cab_high_shift", "Moves the highs of the cabinet up or down in frequency: brighter or darker, like a smaller or larger speaker"},
    {"amp", "cab_low_shift", "Moves the lows of the cabinet up or down in frequency"},
    {"amp", "cab_character", "Exaggerates (up) or smooths out (down) the peaks of the cabinet"},

    {"fuzz_maker", "volume", "Output level of the pedal"},
    {"fuzz_maker", "gate", "Up silences noise and squeal after a note and shortens its decay"},
    {"fuzz_maker", "comp", "Attack and squash of the note; depends strongly on Stab and Drive"},
    {"fuzz_maker", "drive", "Amount of distortion"},
    {"fuzz_maker", "stab", "Supply voltage of the circuit: high is stable, low is starved and unstable, down to squeals"},
    {"fuzz_maker", "input_db", "Level into the circuit"},
    {"fuzz_maker", "output_db", "Level after the circuit, beside its own Volume"},

    {"treble_booster", "boost", "Level sent to what follows: how hard it pushes the amp"},
    {"treble_booster", "tone", "Size of the input capacitor: 0 is nearly full range, 5 the original, 10 only the highs"},
    {"treble_booster", "volume_db", "Level after the circuit"},
    {"treble_booster", "bias", "Operating point of the transistor: 5 is the original; moves how it clips"},
    {"", "transistors", "Germanium is warmer and softer, silicon brighter and harder"},

    {"centaur", "gain", "Distortion, and how much of it is mixed with the clean sound"},
    {"centaur", "treble", "Treble cut or boost; 5 is the middle"},
    {"centaur", "output", "Level; 10 is a very strong boost"},

    {"", "drive", "Amount of distortion"},
    {"", "tone", "Brightness: up is brighter"},
    {"", "level", "Output level: up to push the amp"},

    {"big_fuzz", "sustain", "Amount of fuzz and length of the notes"},
    {"big_fuzz", "tone", "From dark (0) to thin and bright (10); the mids are scooped in the middle"},
    {"", "volume", "Output level"},
    {"round_fuzz", "fuzz", "Amount of fuzz; the pedal is mostly used near the top"},
    {"round_fuzz", "bias", "Operating point of the second transistor: 5 is the original, lower is louder, higher is thinner"},
    {"remy_drive", "distortion", "Amount of distortion"},
    {"remy_drive", "filter", "Takes the treble away as it goes up, the reverse of a tone knob"},
    {"metal_2", "distortion", "Amount of distortion; there is some even at 0"},
    {"metal_2", "low", "Bass, around 100 Hz; 5 is flat"},
    {"metal_2", "mid", "Cut or boost at the mid frequency; 5 is flat"},
    {"metal_2", "mid_freq", "Frequency the Mid knob acts on, from about 240 Hz (0) to 5 kHz (10)"},
    {"metal_2", "high", "Treble; 5 is flat"},
    {"morning_drive", "drive", "Amount of overdrive; it also gets louder and brighter"},
    {"morning_drive", "tone", "Treble: darker at 0, brighter at 10"},
    {"morning_drive", "high_gain", "More gain and a harder clipping, with less bass"},
    {"morning_drive", "high_cut", "Takes some treble away, for a bright amp or guitar"},

    {"", "note", "Length of the delay as a note at the tempo; Off = the time in milliseconds counts"},
    {"", "note_1", "Length of the first line as a note at the tempo; Off = its time in milliseconds counts"},
    {"", "note_2", "Length of the second line as a note at the tempo; Off = its time in milliseconds counts"},
    {"", "tempo", "Tempo in beats per minute, the same for every effect of the preset that has one"},
    {"", "time_ms", "Time of the echo, used while the note is Off"},
    {"", "time_1_ms", "Time of the first line, used while its note is Off"},
    {"", "time_2_ms", "Time of the second line, used while its note is Off"},
    {"", "tap_2", "Place of the second echo, as a share of the time (75% is a dotted feel)"},
    {"", "tap_3", "Place of the third echo, as a share of the time"},
    {"", "tap_4", "Place of the fourth echo, as a share of the time"},
    {"", "volume_1", "Level of the first echo"},
    {"", "volume_2", "Level of the second echo"},
    {"", "volume_3", "Level of the third echo"},
    {"", "volume_4", "Level of the fourth echo"},
    {"", "serial_time", "Time of the second line, as a share of the first"},
    {"", "feedback", "How long the echoes repeat"},
    {"", "feedback_1", "How long the echoes of the first line repeat"},
    {"", "feedback_2", "How long the echoes of the second line repeat"},
    {"", "cross_feedback", "How much each line feeds the other"},
    {"", "serial_feedback", "How long the echoes of the second line repeat"},
    {"", "serial_mix", "Level of the second line"},
    {"", "balance", "Level of the two lines against each other; 50% = equal"},
    {"", "mix", "Level of the effect added to the dry sound, which keeps its level"},
    {"", "width", "Stereo width of the effect; 0 = in the middle"},
    {"", "low_cut", "Removes the lows of the effect under this frequency, to keep it clear"},
    {"", "high_cut", "Removes the highs of the effect above this frequency: lower is darker and further away"},
    {"", "modulation", "Slow wobble of the pitch of the effect, like a chorus on it"},
    {"", "flutter", "Fast wobble of the pitch of the echoes, like a worn tape"},
    {"", "flutter_rate", "Speed of the flutter"},
    {"", "grit", "Saturation of the echoes, like an overloaded tape"},
    {"", "ducking", "Lowers the echoes while you play and lets them up in the pauses"},
    {"", "swell", "Fades each note in after a pause, for violin-like pads"},
    {"", "reverse", "Share of the echoes played backwards"},
    {"", "infinity", "1 = the echoes repeat for ever while new notes are still added"},
    {"", "freeze", "1 = holds what is in the loop and lets nothing new in"},
    {"delay_crystal", "pitch_1", "Transposition of the first echo at each repeat; 12 = an octave up"},
    {"delay_crystal", "pitch_2", "Transposition of the second echo at each repeat; 7 = a fifth up"},
    {"delay_crystal", "reverse", "Share of the transposed, backwards echoes against the plain ones"},

    {"pitch", "interval_1", "Transposition of the first voice; 12 = an octave up, -12 = an octave down"},
    {"pitch", "level_1", "Level of the first voice; 0 = not played"},
    {"pitch", "interval_2", "Transposition of the second voice"},
    {"pitch", "level_2", "Level of the second voice; 0 = not played"},
    {"pitch", "dry", "Level of the guitar as played; 0 = only the voices"},

    {"", "division", "Length of a step as a note at the tempo"},
    {"", "steps", "How many steps the pattern has before it starts over"},
    {"", "glide_ms", "Time the pitch takes to slide to the next step"},
    {"pitch_sequencer", "mix", "From the guitar as played (0%) to only the sequenced sound (100%)"},
    {"synth_sequencer", "synth", "Share of the synth voices against the plain sequenced sound"},
    {"synth_sequencer", "snap", "Extra level and filter sweep at the start of each step"},
    {"synth_sequencer", "resonance", "Resonance of the filter: up whistles and quacks"},
    {"synth_sequencer", "cutoff", "Frequency of the low-pass filter: lower is darker"},
    {"synth_sequencer", "decay_ms", "How fast the filter and the level fall after each step: short is plucky"},
    {"synth_sequencer", "fat", "Saturates the voices and keeps the lows of the guitar under them"},
    {"synth_sequencer", "punch", "A short gap before each step and an accent after it"},
    {"synth_sequencer", "octaves_db", "Level of the transposed voices against the direct one"},

    {"", "decay_s", "Length of the reverb: the time it takes to fade out"},
    {"", "size", "Size of the room or of the springs"},
    {"", "pre_delay_ms", "Silence before the reverb starts: keeps the attack of the notes clear"},
    {"spring", "dwell", "How hard the springs are driven: up is louder and grittier"},
    {"spring", "dispersion", "How much the springs smear the highs: up gives longer, more marked chirps"},

    {"compressor", "intensity", "Amount of compression; the level is made up. 0 = none"},
    {"compressor", "attack", "How long the pick goes through before the compression: up keeps more snap"},
    {"compressor", "mix", "Compressed sound against the dry one, for parallel compression"},
    {"", "volume_db", "Output level"},

    {"phaser_90", "version", "Script is the smoother early version, Block adds feedback for a stronger, more vocal sweep"},
    {"phaser_90", "bias", "Internal trimmer: 7 gives the widest sweep"},
    {"", "speed", "Speed of the movement: up is faster"},
    {"", "depth", "Amount of the movement"},
    {"chorus", "mix", "Detuned copy against the dry sound: 50% = as much of each, 100% = a vibrato"},
    {"tremolo", "wave", "Sine is smooth, square chops the sound"},
    {"spread", "width", "How different the two sides are: 0 = the same, unless there is some tilt"},
    {"spread", "tilt", "Above 0 the right side is brighter and the left one fuller, below 0 the other way round"},
    {"spread", "low_cut", "What is lower stays in the middle, little by little"},

    {"equalizer", "low_db", "Bass, under about 150 Hz"},
    {"equalizer", "mid_db", "Middle, around the mid frequency"},
    {"equalizer", "high_db", "Treble, above about 3 kHz"},
    {"equalizer", "volume_db", "Output level: raise it alone for a clean boost"},
    {"equalizer", "mid_hz", "Frequency the Mid knob acts on"},
    {"equalizer", "low_cut", "Removes everything under this frequency; off at 20 Hz"},
    {"equalizer", "high_cut", "Removes everything above this frequency; off at 20000 Hz"},
};

bool isStep(const char* key) noexcept { return std::strncmp(key, "step_", 5) == 0; }

}  // namespace

EffectNotes effectNotes(const char* effectId) noexcept {
    for (const Note& n : kNotes) {
        if (std::strcmp(n.id, effectId) == 0) return n.notes;
    }
    return {};
}

const char* paramNote(const char* effectId, const char* key) noexcept {
    const char* shared = "";
    for (const ParamNote& n : kParamNotes) {
        if (std::strcmp(n.key, key) != 0) continue;
        if (std::strcmp(n.effect, effectId) == 0) return n.text;
        if (n.effect[0] == '\0') shared = n.text;
    }
    return shared[0] == '\0' && isStep(key) ? "Transposition of this step; 0 = the note as played" : shared;
}

}  // namespace jamzero::guitar
