#pragma once

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "jamzero/dsp/song_map.hpp"

namespace jamzero::config {

constexpr uint64_t kMaxSequenceBytes = 64 * 1024;
constexpr size_t kMaxSequenceSteps = 16384;

// A sequence file: the audio file it goes with, when its bars fall in it, and the interval of every step
struct Sequence {
    struct Time {
        uint32_t bar = 1;  // from 1
        double atS = 0.0;  // when it starts in the audio file
    };
    std::string file;         // .mp3 or .wav in the media folders
    double tempo = 120.0;     // BPM, a step being a sixteenth; between two times the bars are spread evenly instead
    double offsetMs = 0.0;    // moves the sequence against the file (positive: later)
    double levelDb = 0.0;     // level of the audio file, on top of the track's fader
    uint32_t stepsPerBar = 16;
    std::vector<Time> times;  // one is enough for a constant tempo
    std::vector<float> steps; // semitones from the first bar on; dsp::SongMap::kOwnStep = the step of the effect itself
};

// Reads the text of a sequence, one statement per line, '#' starting a comment:
//   file tracks/song.mp3       tempo 125.02       bar 1 at 1.14 (several allowed)       offset 0       level -6       steps 16
//   A = down dry up dry        a pattern: steps (a number of semitones, down, dry, up, or - for the effect's own), patterns, (groups), each repeated by *N
//   play A*4 (A B)*8           what is played from bar 1 on; several lines follow each other
// On failure `error` starts with the line number.
bool parseSequence(std::string_view text, Sequence& out, std::string* error);

// The sequence in frames of the device rate
std::unique_ptr<dsp::SongMap> makeSongMap(const Sequence& sequence, uint32_t sampleRate);

}  // namespace jamzero::config
